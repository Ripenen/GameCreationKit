#pragma once

#include "Export.hpp"
#include "core/ResourceHandle.hpp"
#include "low/GpuContext.hpp"
#include "mid/Camera3D.hpp"
#include "mid/GraphicsSettings.hpp"
#include "mid/HdrRenderPass3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/Object3D.hpp"
#include "mid/Particles.hpp"
#include "mid/PresentPass3D.hpp"
#include "mid/TextureLoader.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gck {

class Physics;

struct TextureCreateRequest3D {
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::span<const std::uint8_t> rgba;
    bool srgb = true;
};

struct MeshUploadRequest3D {
    const Mesh3DData* baseMesh = nullptr;
    std::span<const SkinVertexWeights> weights{};
    std::span<const MeshLodLevel> extraLods{};
    float baseMinScreenSize = 0.0f;
};

struct ViewmodelRenderSettings {
    float fovYRadians = 0.90f;
    float nearPlane = 0.02f;
    float farPlane = 6.0f;
};

enum class TextureFilter3D : std::uint8_t {
    Linear = 0,
    Nearest = 1,
};

enum class RenderMode3D : std::uint8_t { Raster, RayTracing, PathTracing };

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
    std::uint32_t accumulatedSamples = 0; // 0 on raster frames, including fallback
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

struct SceneRenderer3DConfig {
    std::uint32_t initialObjectCapacity = 64;
    std::uint32_t maxMaterialTextures = 1024; // Clamped to [MinMaterialTextures, MaxMaterialTexturesLimit]
};

class SceneRenderer3D final {
public:
    static constexpr std::uint32_t ShadowMapSize = 2048;
    static constexpr std::uint32_t CascadeCount = 3;
    static constexpr std::uint32_t ShadowMapCount = CascadeCount + 1;
    static constexpr std::uint8_t MsaaSamples = 4;
    static constexpr nri::Format HdrFormat = nri::Format::RGBA16_SFLOAT;
    static constexpr std::uint32_t BloomMipCount = 5;
    static constexpr std::uint32_t MinMaterialTextures = 16;
    static constexpr std::uint32_t DefaultMaxMaterialTextures = 1024;
    static constexpr std::uint32_t MaxMaterialTexturesLimit = 4096;
    static constexpr std::uint32_t MaxMaterialTextures = DefaultMaxMaterialTextures;
    static constexpr std::uint32_t MaxLocalLights = 256;
    static constexpr std::uint32_t MaxLocalShadowSlices = 24;

    GCK_ENGINE_API static std::unique_ptr<SceneRenderer3D> Create(GpuContext& gpu,
        const SceneRenderer3DConfig& config);
    GCK_ENGINE_API static std::unique_ptr<SceneRenderer3D> Create(GpuContext& gpu, std::uint32_t initialObjectCapacity = 64);
    GCK_ENGINE_API ~SceneRenderer3D();

    GCK_ENGINE_API std::uint32_t MaterialTextureCapacity() const noexcept;
    GCK_ENGINE_API bool SupportsRayTracing() const noexcept;
    GCK_ENGINE_API bool SetRenderMode(RenderMode3D mode);
    GCK_ENGINE_API void SetPathTracingDenoising(bool enabled) noexcept;
    GCK_ENGINE_API RenderMode3D GetRenderMode() const noexcept;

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

    GCK_ENGINE_API void SetAtmosphere(const AtmosphereSettings& atmosphere) noexcept;
    GCK_ENGINE_API const AtmosphereSettings& Atmosphere() const noexcept;

    // Pre-bakes IBL and pre-creates offscreen render targets, temporal shadow buffers, and presentation PSOs
    // before the main render loop starts to eliminate first-frame stalls.
    GCK_ENGINE_API void Warmup(WindowSize renderViewport, nri::Format swapChainFormat);

    GCK_ENGINE_API void SetSsao(const SsaoSettings& ssao) noexcept;
    GCK_ENGINE_API const SsaoSettings& Ssao() const noexcept;

    GCK_ENGINE_API void SetPostProcess(const PostProcessSettings& settings) noexcept;
    GCK_ENGINE_API const PostProcessSettings& PostProcess() const noexcept;

    GCK_ENGINE_API void SetMsaaMode(MsaaMode mode);
    GCK_ENGINE_API MsaaMode GetMsaaMode() const noexcept;
    GCK_ENGINE_API std::uint8_t ActiveMsaaSamples() const noexcept;
    GCK_ENGINE_API MsaaMode MaxSupportedMsaaMode() const noexcept;
    GCK_ENGINE_API GpuContext& Gpu() const noexcept;

    GCK_ENGINE_API void AddHdrPass(IHdrRenderPass3D* pass);
    GCK_ENGINE_API void RemoveHdrPass(IHdrRenderPass3D* pass) noexcept;

    // Optional custom swapchain presentation / post-process pass receiving the offscreen LDR texture.
    GCK_ENGINE_API void SetPresentPass(IPresentPass3D* pass) noexcept;
    GCK_ENGINE_API IPresentPass3D* PresentPass() const noexcept;

    // Optional clip-space NDC vertex quantization grid (0 = disabled).
    GCK_ENGINE_API void SetVertexSnapGrid(float gridX, float gridY) noexcept;
    GCK_ENGINE_API float VertexSnapGridX() const noexcept;
    GCK_ENGINE_API float VertexSnapGridY() const noexcept;

    GCK_ENGINE_API void SetTextureFilter(TextureFilter3D filter) noexcept;
    GCK_ENGINE_API TextureFilter3D TextureFilter() const noexcept;

    GCK_ENGINE_API void SetShadowQuality(ShadowQuality quality);
    GCK_ENGINE_API ShadowQuality GetShadowQuality() const noexcept;

    GCK_ENGINE_API void SetLodBias(float bias) noexcept;
    GCK_ENGINE_API float LodBias() const noexcept;

    // Registers immutable/static world geometry into an internal BVH for fast camera and shadow culling.
    // Replaces any previously registered static objects; pass empty span or call ClearStaticObjects() to clear.
    GCK_ENGINE_API void SetStaticObjects(std::span<const Object3D> objects);
    GCK_ENGINE_API void ClearStaticObjects() noexcept;
    GCK_ENGINE_API std::uint32_t StaticObjectCount() const noexcept;

    GCK_ENGINE_API RenderStats3D LastFrameStats() const noexcept;

#ifndef NDEBUG
    GCK_ENGINE_API void SetDebugWireframe(bool enabled) noexcept;
    GCK_ENGINE_API bool DebugWireframe() const noexcept;
    GCK_ENGINE_API void SetDebugView(DebugViewMode mode) noexcept;
    GCK_ENGINE_API DebugViewMode DebugView() const noexcept;
    // Optional physics world binding for DebugViewMode::Collision (falls back to Physics::ActiveDebugInstance()).
    GCK_ENGINE_API void SetDebugPhysics(const Physics* physics) noexcept;
    GCK_ENGINE_API const Physics* DebugPhysics() const noexcept;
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
    struct Impl;
    explicit SceneRenderer3D(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace gck
