#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "mid/Camera3D.hpp"
#include "mid/HdrRenderPass3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/Object3D.hpp"
#include "mid/Particles.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"
#include "mid/renderer3d/ShadowSystem3D.hpp"

#include <NRI.h>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace gck {
struct Shadow;
#ifdef GCK_ENABLE_MCP
class McpSceneInspector;
#endif
} // namespace gck

namespace gck::detail3d {

class ParticleRenderer3D;
class ResourceStore3D;
class SceneDebugOverlay3D;
class SkinningPass3D;
class StaticSceneBvh3D;

const Illumination* ResolveIllumination(const Object3D&, const Material*) noexcept;
GpuObjectData PackObjectData(const ResourceStore3D&, const Object3D&, const Mat4&, const Mat4&,
    const Material*, const Shadow*) noexcept;

struct InstanceBatch {
    std::uint32_t baseVertex = 0;
    std::uint32_t baseIndex = 0;
    std::uint32_t indexCount = 0;
    std::uint32_t baseInstance = 0;
    std::uint32_t instanceCount = 0;
    float minDistSq = std::numeric_limits<float>::max();
    bool isSkinned = false;
};

struct SceneFrameBuildInput {
    std::uint32_t frameSlot = 0;
    WindowSize viewport{};
    const Camera3D* camera = nullptr;
    const GlobalLight* light = nullptr;
    const AtmosphereSettings* atmosphere = nullptr;
    const SsaoSettings* ssao = nullptr;
    const ShadowFrameState* shadowState = nullptr;
    std::array<std::uint32_t, ShadowMapCount> shadowSizes{};
    bool shadowsEnabled = false;
    float lodBias = 1.0f;
    float vertexSnapGridX = 0.0f;
    float vertexSnapGridY = 0.0f;
    TextureFilter3D textureFilter = TextureFilter3D::Linear;
    const StaticSceneBvh3D* staticBvh = nullptr;
    std::span<const Object3D> objects;
    std::span<const LocalLight> localLights;
    std::span<const ParticleRenderData> particles;
    std::span<const Object3D> viewmodelObjects;
    const ViewmodelRenderSettings* viewmodelSettings = nullptr;
    std::span<const ParticleRenderData> viewmodelParticles;
    const ResourceStore3D* resources = nullptr;
    std::unique_ptr<SkinningPass3D>* skinningPass = nullptr;
    nri::DescriptorPool* sharedPool = nullptr;
    ParticleRenderer3D* particlePass = nullptr;
    ParticleRenderer3D* viewmodelParticlePass = nullptr;
    std::span<IHdrRenderPass3D* const> customHdrPasses;
    SceneDebugOverlay3D* debugOverlay = nullptr;
#ifdef GCK_ENABLE_MCP
    McpSceneInspector* mcpInspector = nullptr;
#endif
};

struct PreparedSceneFrame {
    std::uint32_t frameSlot = 0;
    WindowSize viewport{};
    Mat4 view{};
    Mat4 invView{};
    Mat4 proj{};
    Mat4 viewProj{};
    Mat4 vmProj{};
    Mat4 vmViewProj{};
    bool shadowsEnabled = false;
    const ShadowFrameState* shadowState = nullptr;
    std::array<std::uint32_t, ShadowMapCount> shadowSizes{};
    std::uint32_t activeLocalShadowSlices = 0;
    std::uint32_t tileCountX = 0;
    std::uint32_t tileCountY = 0;
    bool hasViewmodelRender = false;
    bool buffersReallocated = false;
    HdrPassContext hdrCtx{};
    RenderStats3D stats{};

    std::span<const InstanceBatch> cameraBatches;
    std::span<const InstanceBatch> translucentBatches;
    std::span<const InstanceBatch> viewmodelBatches;
    std::array<std::span<const InstanceBatch>, ShadowMapCount> cascadeBatches{};
    std::array<std::span<const InstanceBatch>, MaxLocalShadowSlices> localShadowBatches{};
};

// Performs all CPU-side per-frame scene preparation (light culling, object/shadow/viewmodel culling,
// LOD selection, GPU buffer packing, instanced batching, and SceneConstants upload) without recording GPU commands.
class SceneFrameBuilder3D final {
public:
    SceneFrameBuilder3D(GpuContext& gpu, std::uint32_t initialObjectCapacity);
    ~SceneFrameBuilder3D() = default;

    SceneFrameBuilder3D(const SceneFrameBuilder3D&) = delete;
    SceneFrameBuilder3D& operator=(const SceneFrameBuilder3D&) = delete;

    [[nodiscard]] PreparedSceneFrame BuildFrame(const SceneFrameBuildInput& in);

    [[nodiscard]] const nri::Descriptor* WorldSceneCbView(std::uint32_t slot) const noexcept {
        return sceneConstants_.View(slot, 0);
    }
    [[nodiscard]] const nri::Descriptor* ViewmodelSceneCbView(std::uint32_t slot) const noexcept {
        return sceneConstants_.View(slot, 1);
    }
    [[nodiscard]] const nri::Descriptor* ObjectsSrv(std::uint32_t slot) const noexcept {
        return objects_.View(slot);
    }
    [[nodiscard]] const nri::Descriptor* LocalLightsSrv(std::uint32_t slot) const noexcept {
        return localLights_.View(slot);
    }
    [[nodiscard]] const nri::Descriptor* InstanceIndicesSrv(std::uint32_t slot) const noexcept {
        return instanceIndices_.View(slot);
    }
    [[nodiscard]] const nri::Descriptor* LocalShadowMatricesSrv(std::uint32_t slot) const noexcept {
        return localShadowMatrices_.View(slot);
    }

private:
    struct InstanceRef {
        std::uint32_t baseVertex = 0;
        std::uint32_t baseIndex = 0;
        std::uint32_t indexCount = 0;
        std::uint32_t objectIndex = 0;
        float distSq = 0.0f;
        bool isSkinned = false;
    };

    struct LocalShadowSliceInfo {
        Vec3 lightPos{};
        float range = 0.0f;
        FrustumPlanes frustum{};
    };

    struct ScoredLocalLight {
        std::uint32_t index = 0;
        float score = 0.0f;
        Vec3 linearColor{};
        Vec3 direction{};
        float cosInner = 0.0f;
        float cosOuter = 0.0f;
        float outerRad = 0.0f;
    };

    struct TouchedStaticEntry {
        std::uint32_t itemIndex = 0;
        bool visible = false;
        std::uint8_t cascadeMask = 0;
        std::uint32_t localShadowMask = 0;
    };

    void ClearFrameScratch() noexcept;
    void CullAndUploadLocalLights(const SceneFrameBuildInput& in, const FrustumPlanes& cameraFrustum,
        std::array<LocalShadowSliceInfo, MaxLocalShadowSlices>& outSlices,
        std::uint32_t& outActiveSlices, std::uint32_t& outLightCount);
    void BuildBatchGroup(std::vector<InstanceRef>& refs, std::vector<InstanceBatch>& outBatches,
        std::uint32_t* mappedIndices, std::uint32_t& writeCursor, bool sortFrontToBack) const;
    void BuildTranslucentBatches(std::vector<InstanceRef>& refs, std::vector<InstanceBatch>& outBatches,
        std::uint32_t* mappedIndices, std::uint32_t& writeCursor) const;
    [[nodiscard]] GpuSceneConstants BuildWorldSceneConstants(const SceneFrameBuildInput& in, const Mat4& view,
        const Mat4& viewProj, const Mat4& invViewProj, std::uint32_t lightCount, std::uint32_t tileCountX,
        std::uint32_t tileCountY, float debugViewIndex) const noexcept;

    GpuContext& gpu_;

    // Persistently mapped per-frame GPU ring buffers.
    ConstantRingBuffer<GpuSceneConstants, 2> sceneConstants_;
    MappedStructuredRingBuffer<GpuLocalLight> localLights_;
    MappedStructuredRingBuffer<Mat4> localShadowMatrices_;
    MappedStructuredRingBuffer<GpuObjectData> objects_;
    MappedStructuredRingBuffer<std::uint32_t> instanceIndices_;

    // Per-frame reusable CPU scratch buffers (zero heap allocations in steady state).
    std::vector<ScoredLocalLight> lightCandidates_;
    std::vector<TouchedStaticEntry> touchedStatics_;
    std::vector<std::uint32_t> staticTouchStamp_;
    std::vector<std::uint32_t> staticTouchedSlot_;
    std::uint32_t staticFrameStamp_ = 0;
#ifdef GCK_ENABLE_MCP
    std::vector<std::uint32_t> mcpEditedStatics_;
#endif
    std::vector<InstanceRef> cameraRefs_;
    std::vector<InstanceRef> translucentRefs_;
    std::vector<InstanceRef> viewmodelRefs_;
    std::array<std::vector<InstanceRef>, ShadowMapCount> cascadeRefs_{};
    std::array<std::vector<InstanceRef>, MaxLocalShadowSlices> localShadowRefs_{};
    std::vector<InstanceBatch> cameraBatches_;
    std::vector<InstanceBatch> translucentBatches_;
    std::vector<InstanceBatch> viewmodelBatches_;
    std::array<std::vector<InstanceBatch>, ShadowMapCount> cascadeBatches_{};
    std::array<std::vector<InstanceBatch>, MaxLocalShadowSlices> localShadowBatches_{};
};

} // namespace gck::detail3d
