#pragma once

#include "Export.hpp"
#include "core/ResourceHandle.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Camera3D.hpp"
#include "mid/GraphicsSettings.hpp"
#include "mid/HdrRenderPass3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/Object3D.hpp"
#include "mid/Particles.hpp"
#include "mid/PresentPass3D.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gck {
class Physics;
struct DebugBoneSegment;
struct DebugColliderShape;
namespace detail3d {
class DebugDraw3D;
class IblBaker;
class LocalShadowMap3D;
class ParticleRenderer3D;
class PostProcess3D;
class ShadowMap3D;
class ShadowSystem3D;
class SkinningPass3D;
class TemporalShadowPass;
} // namespace detail3d

using TextureCreateRequest3D = detail3d::TextureCreateRequest;
using MeshUploadRequest3D = detail3d::MeshUploadRequest;

struct ViewmodelRenderSettings {
    float fovYRadians = 0.90f;
    float nearPlane = 0.02f;
    float farPlane = 6.0f;
};

enum class TextureFilter3D : std::uint8_t {
    Linear = 0,
    Nearest = 1,
};

struct RenderStats3D {
    std::uint32_t totalObjects = 0;
    std::uint32_t visibleObjects = 0;
    std::uint32_t instancedDrawCalls = 0;
    std::uint32_t shadowDrawCalls = 0;
    std::uint32_t renderedTriangles = 0;
    std::uint32_t shadowTriangles = 0;
    std::uint32_t localLightCount = 0;
    std::uint32_t particleCount = 0;
    std::uint32_t skinnedDispatches = 0;
    std::uint32_t skinnedVertices = 0;
};

#ifndef NDEBUG
enum class DebugViewMode : std::uint8_t {
    Final = 0,
    ShadowMask = 1,
    Ssao = 2,
    Normals = 3,
    Depth = 4,
    Albedo = 5,
    Roughness = 6,
    LightingOnly = 7,
    ShadowCascades = 8,
    Overdraw = 9,
    Lod = 10,
    Collision = 11,
    BoundingBoxes = 12,
    Skeleton = 13,
    ObjectId = 14,
};
#endif

class SceneRenderer3D final {
public:
    static constexpr std::uint32_t ShadowMapSize = detail3d::ShadowMapSize;
    static constexpr std::uint32_t CascadeCount = detail3d::CascadeCount;
    static constexpr std::uint32_t ShadowMapCount = detail3d::ShadowMapCount;
    static constexpr std::uint8_t MsaaSamples = detail3d::MsaaSamples;
    static constexpr nri::Format HdrFormat = detail3d::HdrFormat;
    static constexpr std::uint32_t BloomMipCount = detail3d::BloomMipCount;
    static constexpr std::uint32_t MaxMaterialTextures = detail3d::MaxMaterialTextures;
    static constexpr std::uint32_t MaxLocalLights = detail3d::MaxLocalLights;
    static constexpr std::uint32_t MaxLocalShadowSlices = detail3d::MaxLocalShadowSlices;

    GCK_ENGINE_API static std::unique_ptr<SceneRenderer3D> Create(GpuContext& gpu, std::uint32_t initialObjectCapacity = 64);
    GCK_ENGINE_API ~SceneRenderer3D();

    SceneRenderer3D(const SceneRenderer3D&) = delete;
    SceneRenderer3D& operator=(const SceneRenderer3D&) = delete;

    GCK_ENGINE_API MeshHandle RegisterMesh(const Mesh3DData& data, bool generateLods = false);
    GCK_ENGINE_API MeshHandle RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
        float baseMinScreenSize = 0.0f);
    GCK_ENGINE_API MeshHandle RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
        bool generateLods = false);
    GCK_ENGINE_API MeshHandle RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
        std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods,
        float baseMinScreenSize = 0.0f);
    GCK_ENGINE_API std::vector<MeshHandle> RegisterMeshesWithLods(std::span<const MeshUploadRequest3D> requests);
    GCK_ENGINE_API bool UnregisterMesh(MeshHandle handle);
    GCK_ENGINE_API std::uint32_t UnregisterMeshes(std::span<const MeshHandle> handles);

    GCK_ENGINE_API TextureHandle LoadTexture(std::string_view assetPath, bool srgb = true);
    GCK_ENGINE_API std::vector<TextureHandle> LoadTextures(std::span<const std::string_view> assetPaths);
    GCK_ENGINE_API std::vector<TextureHandle> UploadPreparedTextures(std::span<const PreparedTextureUpload> items);
    GCK_ENGINE_API TextureHandle CreateTexture(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba,
        bool srgb = true);
    GCK_ENGINE_API std::vector<TextureHandle> CreateTextures(std::span<const TextureCreateRequest3D> requests);
    GCK_ENGINE_API bool UnloadTexture(TextureHandle handle);
    GCK_ENGINE_API std::uint32_t UnloadTextures(std::span<const TextureHandle> handles);

    void SetAtmosphere(const AtmosphereSettings& atmosphere) noexcept {
        // IBL cubemaps depend only on zenith/horizon/ground sky colors (not clouds, sun disc, or fog).
        const bool iblColorsChanged =
            !(atmosphere_.skyZenithColor == atmosphere.skyZenithColor) ||
            !(atmosphere_.skyHorizonColor == atmosphere.skyHorizonColor) ||
            !(atmosphere_.groundHorizonColor == atmosphere.groundHorizonColor);
        atmosphere_ = atmosphere;
        if (iblColorsChanged) {
            iblDirty_ = true;
        }
    }
    const AtmosphereSettings& Atmosphere() const noexcept { return atmosphere_; }

    // Pre-bakes IBL and pre-creates offscreen render targets, temporal shadow buffers, and presentation PSOs
    // before the main render loop starts to eliminate first-frame stalls.
    GCK_ENGINE_API void Warmup(WindowSize renderViewport, nri::Format swapChainFormat);

    void SetSsao(const SsaoSettings& ssao) noexcept { ssao_ = ssao; }
    const SsaoSettings& Ssao() const noexcept { return ssao_; }

    void SetPostProcess(const PostProcessSettings& settings) noexcept { postProcess_ = settings; }
    const PostProcessSettings& PostProcess() const noexcept { return postProcess_; }

    GCK_ENGINE_API void SetMsaaMode(MsaaMode mode);
    MsaaMode GetMsaaMode() const noexcept { return MsaaModeFromSamples(msaaSamples_); }
    std::uint8_t ActiveMsaaSamples() const noexcept { return msaaSamples_; }
    MsaaMode MaxSupportedMsaaMode() const noexcept { return MsaaModeFromSamples(maxMsaaSamples_); }
    GpuContext& Gpu() const noexcept { return gpu_; }

    GCK_ENGINE_API void AddHdrPass(IHdrRenderPass3D* pass);
    GCK_ENGINE_API void RemoveHdrPass(IHdrRenderPass3D* pass) noexcept;

    // Optional custom swapchain presentation / post-process pass receiving the offscreen LDR texture.
    void SetPresentPass(IPresentPass3D* pass) noexcept { presentPass_ = pass; }
    IPresentPass3D* PresentPass() const noexcept { return presentPass_; }

    // Optional clip-space NDC vertex quantization grid (0 = disabled).
    void SetVertexSnapGrid(float gridX, float gridY) noexcept {
        vertexSnapGridX_ = gridX > 0.0f ? gridX : 0.0f;
        vertexSnapGridY_ = gridY > 0.0f ? gridY : 0.0f;
    }
    float VertexSnapGridX() const noexcept { return vertexSnapGridX_; }
    float VertexSnapGridY() const noexcept { return vertexSnapGridY_; }

    void SetTextureFilter(TextureFilter3D filter) noexcept { textureFilter_ = filter; }
    TextureFilter3D TextureFilter() const noexcept { return textureFilter_; }

    GCK_ENGINE_API void SetShadowQuality(ShadowQuality quality);
    ShadowQuality GetShadowQuality() const noexcept { return shadowQuality_; }

    void SetLodBias(float bias) noexcept { lodBias_ = std::clamp(bias, 0.25f, 4.0f); }
    float LodBias() const noexcept { return lodBias_; }

    RenderStats3D LastFrameStats() const noexcept { return lastStats_; }

#ifndef NDEBUG
    void SetDebugWireframe(bool enabled) noexcept { debugWireframe_ = enabled; }
    bool DebugWireframe() const noexcept { return debugWireframe_; }
    void SetDebugView(DebugViewMode mode) noexcept { debugView_ = mode; }
    DebugViewMode DebugView() const noexcept { return debugView_; }
    // Optional physics world binding for DebugViewMode::Collision (falls back to Physics::ActiveDebugInstance()).
    void SetDebugPhysics(const Physics* physics) noexcept { debugPhysics_ = physics; }
    const Physics* DebugPhysics() const noexcept { return debugPhysics_; }
#endif

    // Executes all offscreen 3D rendering passes before the swap chain render pass:
    // 1. Re-bakes IBL cubemaps inline if AtmosphereSettings changed
    // 2. Camera + staggered per-cascade CSM frustum culling & GPU instancing batching
    // 3. 3-Cascade + Far single-sample D16_UNORM CSM depth pass (with cascade time-slicing)
    // 4. MSAA Depth Pre-pass (Early-Z)
    // 5. Half-res SSAO + separable depth-aware Bilateral Blur (skipped when disabled)
    // 6. MSAA HDR PBR + LocalLights + Temporal Shadow + IBL + Skybox + Fog
    // 7. MSAA Resolve + 5-level Bloom Downsample/Upsample (Bloom skipped when intensity <= 0)
    GCK_ENGINE_API void RenderOffscreenPasses(nri::CommandBuffer& commands, const Camera3D& camera, WindowSize viewport,
        const GlobalLight& light, std::span<const Object3D> objects,
        std::span<const LocalLight> localLights = {},
        std::span<const ParticleRenderData> particles = {},
        std::span<const Object3D> viewmodelObjects = {},
        const ViewmodelRenderSettings& viewmodelSettings = {},
        std::span<const ParticleRenderData> viewmodelParticles = {});

    // Composites resolved HDR + Bloom with Tone Mapping and sRGB output inside swap chain pass.
    GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, nri::Format colorFormat);

private:
    struct InstanceRef {
        std::uint32_t baseVertex = 0;
        std::uint32_t baseIndex = 0;
        std::uint32_t indexCount = 0;
        std::uint32_t objectIndex = 0;
        float distSq = 0.0f;
        bool isSkinned = false;
    };

    struct InstanceBatch {
        std::uint32_t baseVertex = 0;
        std::uint32_t baseIndex = 0;
        std::uint32_t indexCount = 0;
        std::uint32_t baseInstance = 0;
        std::uint32_t instanceCount = 0;
        float minDistSq = std::numeric_limits<float>::max();
        bool isSkinned = false;
    };

    SceneRenderer3D(GpuContext& gpu, std::uint32_t initialObjectCapacity);

    void Initialize();
    void SyncFrameDescriptorSet(std::uint32_t frameSlot);
    void CreateShadowPipeline();
    void CreateMsaaPipelines();

    GpuContext& gpu_;
    std::uint32_t initialObjectCapacity_;
    std::uint8_t maxMsaaSamples_ = MsaaSamples;
    std::uint8_t msaaSamples_ = MsaaSamples;
    ShadowQuality shadowQuality_ = ShadowQuality::Medium;
    float lodBias_ = 1.0f;
    float vertexSnapGridX_ = 0.0f;
    float vertexSnapGridY_ = 0.0f;
    TextureFilter3D textureFilter_ = TextureFilter3D::Linear;
    AtmosphereSettings atmosphere_{};
    SsaoSettings ssao_{};
    PostProcessSettings postProcess_{};
    RenderStats3D lastStats_{};
    bool iblDirty_ = false;
    bool frameRendered_ = false;
    std::uint32_t preparedFrameSlot_ = 0;
    std::array<bool, GpuContext::FramesInFlight> frameSetsDirty_{{true, true}};

    // Destruction order: submodules/pipelines/resources destroyed before pool/layouts.
    NriPipelineLayout shadowLayout_;
    NriPipelineLayout mainLayout_;
    NriDescriptorPool pool_;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> shadowSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> mainSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> viewmodelShadowSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> viewmodelMainSets_{};
    nri::DescriptorSet* materialTextureSet_ = nullptr;

    NriPipeline shadowPipeline_;
    NriPipeline localShadowPipeline_;
    NriPipeline depthPrepassPipeline_;
    NriPipeline mainPipeline_;
    NriPipeline skyboxPipeline_;
#ifndef NDEBUG
    NriPipeline wireframePipeline_;
    NriPipeline overdrawPipeline_;
    std::unique_ptr<detail3d::DebugDraw3D> debugDraw_;
    std::unique_ptr<detail3d::DebugDraw3D> viewmodelDebugDraw_;
    const Physics* debugPhysics_ = nullptr;
    bool debugWireframe_ = false;
    DebugViewMode debugView_ = DebugViewMode::Final;
    std::vector<DebugColliderShape> debugColliders_;
    std::vector<DebugBoneSegment> debugBones_;
    std::vector<const void*> seenDebugAnimators_;
#endif

    // Persistently mapped frame buffers
    detail3d::ConstantRingBuffer<detail3d::GpuSceneConstants, 2> sceneConstants_;
    detail3d::MappedStructuredRingBuffer<detail3d::GpuLocalLight> localLights_;
    detail3d::MappedStructuredRingBuffer<Mat4> localShadowMatrices_;
    detail3d::MappedStructuredRingBuffer<detail3d::GpuObjectData> objects_;
    detail3d::MappedStructuredRingBuffer<std::uint32_t> instanceIndices_;

    // Internal subsystems
    std::unique_ptr<detail3d::ShadowMap3D> shadowMap_;
    std::unique_ptr<detail3d::LocalShadowMap3D> localShadowMap_;
    std::unique_ptr<detail3d::ShadowSystem3D> shadowSystem_;
    std::unique_ptr<detail3d::TemporalShadowPass> temporalShadowPass_;
    std::unique_ptr<detail3d::IblBaker> ibl_;
    std::unique_ptr<detail3d::ResourceStore3D> resources_;
    std::unique_ptr<detail3d::PostProcess3D> postProcessPass_;
    std::unique_ptr<detail3d::ParticleRenderer3D> particlePass_;
    std::unique_ptr<detail3d::ParticleRenderer3D> viewmodelParticlePass_;
    std::unique_ptr<detail3d::SkinningPass3D> skinningPass_;
    std::vector<IHdrRenderPass3D*> customHdrPasses_;
    IPresentPass3D* presentPass_ = nullptr;
    Mat4 lastView_{};
    Mat4 lastInvView_{};
    Mat4 lastProj_{};
    Mat4 lastVmProj_{};
    GlobalLight lastLight_{};

    // Per-frame reusable scratch buffers (zero heap allocations on hot path)
    std::vector<InstanceRef> cameraRefs_;
    std::vector<InstanceRef> viewmodelRefs_;
    std::array<std::vector<InstanceRef>, ShadowMapCount> cascadeRefs_{};
    std::array<std::vector<InstanceRef>, MaxLocalShadowSlices> localShadowRefs_{};
    std::vector<InstanceBatch> cameraBatches_;
    std::vector<InstanceBatch> viewmodelBatches_;
    std::array<std::vector<InstanceBatch>, ShadowMapCount> cascadeBatches_{};
    std::array<std::vector<InstanceBatch>, MaxLocalShadowSlices> localShadowBatches_{};
};

} // namespace gck
