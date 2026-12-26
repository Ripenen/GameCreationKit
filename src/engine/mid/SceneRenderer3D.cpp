#include "mid/SceneRenderer3D.hpp"

#include "mid/mcp/McpProfiler.hpp"
#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpSceneInspector.hpp"
#endif
#include "mid/renderer3d/IblBaker.hpp"
#include "mid/renderer3d/LightCullingPass3D.hpp"
#include "mid/renderer3d/LocalShadowMap3D.hpp"
#include "mid/renderer3d/ParticleRenderer3D.hpp"
#include "mid/renderer3d/PostProcess3D.hpp"
#include "mid/renderer3d/RayTracingPass3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneDebugOverlay3D.hpp"
#include "mid/renderer3d/SceneFrameBuilder3D.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"
#include "mid/renderer3d/ScenePassExecutor3D.hpp"
#include "mid/renderer3d/ScenePipelines3D.hpp"
#include "mid/renderer3d/ShadowMap3D.hpp"
#include "mid/renderer3d/ShadowSystem3D.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"
#include "mid/renderer3d/StaticSceneBvh3D.hpp"
#include "mid/renderer3d/TemporalShadowPass.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace gck {
using namespace detail3d;

static_assert(SceneRenderer3D::ShadowMapSize == detail3d::ShadowMapSize);
static_assert(SceneRenderer3D::CascadeCount == detail3d::CascadeCount);
static_assert(SceneRenderer3D::ShadowMapCount == detail3d::ShadowMapCount);
static_assert(SceneRenderer3D::MsaaSamples == detail3d::MsaaSamples);
static_assert(SceneRenderer3D::HdrFormat == detail3d::HdrFormat);
static_assert(SceneRenderer3D::BloomMipCount == detail3d::BloomMipCount);
static_assert(SceneRenderer3D::MinMaterialTextures == detail3d::MinMaterialTextures);
static_assert(SceneRenderer3D::DefaultMaxMaterialTextures == detail3d::DefaultMaxMaterialTextures);
static_assert(SceneRenderer3D::MaxMaterialTexturesLimit == detail3d::MaxMaterialTexturesLimit);
static_assert(SceneRenderer3D::MaxMaterialTextures == detail3d::MaxMaterialTextures);
static_assert(SceneRenderer3D::MaxLocalLights == detail3d::MaxLocalLights);
static_assert(SceneRenderer3D::MaxLocalShadowSlices == detail3d::MaxLocalShadowSlices);

namespace {

std::uint8_t DetectMaxMsaaSamples(GpuContext& gpu) noexcept {
    const auto& core = gpu.Core();
    const std::uint32_t commonSupport =
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu.Device(), SceneRenderer3D::HdrFormat)) &
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu.Device(), GpuContext::DepthFormat));
    if ((commonSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_8X)) != 0u) {
        return 8;
    }
    if ((commonSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_4X)) != 0u) {
        return 4;
    }
    if ((commonSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_2X)) != 0u) {
        return 2;
    }
    return 1;
}

} // namespace

struct SceneRenderer3D::Impl final {
    Impl(GpuContext& gpuRef, const SceneRenderer3DConfig& config)
        : gpu(gpuRef),
          maxMsaaSamples(DetectMaxMsaaSamples(gpuRef)),
          msaaSamples(std::min(SceneRenderer3D::MsaaSamples, maxMsaaSamples)),
          maxMaterialTextures(std::clamp(config.maxMaterialTextures, SceneRenderer3D::MinMaterialTextures,
              SceneRenderer3D::MaxMaterialTexturesLimit)),
          pipelines(gpuRef, msaaSamples, maxMaterialTextures),
          frameBuilder(gpuRef, config.initialObjectCapacity),
          debugOverlay(gpuRef, msaaSamples),
          shadowMap(std::make_unique<ShadowMap3D>(gpuRef)),
          localShadowMap(std::make_unique<LocalShadowMap3D>(gpuRef, 512u)),
          shadowSystem(std::make_unique<ShadowSystem3D>()),
          temporalShadowPass(std::make_unique<TemporalShadowPass>(gpuRef, pipelines.DescriptorPool())),
          lightCullingPass(std::make_unique<LightCullingPass3D>(gpuRef, pipelines.DescriptorPool())),
          ibl(std::make_unique<IblBaker>(gpuRef, pipelines.DescriptorPool())),
          resources(std::make_unique<ResourceStore3D>(gpuRef, pipelines.MaterialTextureSet(), maxMaterialTextures)),
          postProcessPass(std::make_unique<PostProcess3D>(gpuRef, pipelines.DescriptorPool())),
          particlePass(std::make_unique<ParticleRenderer3D>(gpuRef, pipelines.DescriptorPool(),
              pipelines.MaterialTextureSet())),
          viewmodelParticlePass(std::make_unique<ParticleRenderer3D>(gpuRef, pipelines.DescriptorPool(),
              pipelines.MaterialTextureSet())) {
        if (msaaSamples != SceneRenderer3D::MsaaSamples) {
            postProcessPass->SetMsaaSamples(msaaSamples);
            particlePass->SetMsaaSamples(msaaSamples);
            viewmodelParticlePass->SetMsaaSamples(msaaSamples);
        }
        pipelines.MarkDescriptorsDirty();
    }

    std::array<nri::Descriptor*, ShadowMapCount> ShadowCascadeSrvs() const noexcept {
        return {
            shadowMap->CascadeSrv(0),
            shadowMap->CascadeSrv(1),
            shadowMap->CascadeSrv(2),
            shadowMap->CascadeSrv(FarShadowSlot),
        };
    }

    void EnsureOffscreenTargets(WindowSize viewport, bool warmup, nri::Format swapChainFormat = nri::Format::UNKNOWN) {
        const bool postTargetsRecreated = warmup
            ? postProcessPass->Warmup(viewport, resources->DefaultWhiteLinearSrv(), swapChainFormat, postProcess)
            : postProcessPass->EnsureTargets(viewport, resources->DefaultWhiteLinearSrv());
        const auto shadowSrvs = ShadowCascadeSrvs();
        const bool temporalTargetsRecreated =
            temporalShadowPass->EnsureTargets(viewport, postProcessPass->HdrDepthMsaaSrv(), shadowSrvs);
        const bool lightCullRecreated = lightCullingPass->EnsureTargets(viewport);
        if (postTargetsRecreated && !temporalTargetsRecreated) {
            temporalShadowPass->UpdateExternalDescriptors(postProcessPass->HdrDepthMsaaSrv(), shadowSrvs);
        }
        if (postTargetsRecreated && !lightCullRecreated) {
            lightCullingPass->InvalidateDescriptors();
        }
        if (postTargetsRecreated || temporalTargetsRecreated || lightCullRecreated) {
            pipelines.MarkDescriptorsDirty();
        }
    }

    void SyncFrameDescriptors(std::uint32_t frameSlot) {
        const nri::Descriptor* ssaoDescriptor = postProcessPass->SsaoSrv()
            ? postProcessPass->SsaoSrv()
            : resources->DefaultWhiteLinearSrv();
        const nri::Descriptor* temporalSrv = (temporalShadowPass && temporalShadowPass->HistorySrv(frameSlot))
            ? temporalShadowPass->HistorySrv(frameSlot)
            : resources->DefaultWhiteLinearSrv();

        const FrameDescriptorBindings bindings{
            .worldSceneCb = frameBuilder.WorldSceneCbView(frameSlot),
            .viewmodelSceneCb = frameBuilder.ViewmodelSceneCbView(frameSlot),
            .objectsSrv = frameBuilder.ObjectsSrv(frameSlot),
            .localLightsSrv = frameBuilder.LocalLightsSrv(frameSlot),
            .instanceIndicesSrv = frameBuilder.InstanceIndicesSrv(frameSlot),
            .localShadowMatricesSrv = frameBuilder.LocalShadowMatricesSrv(frameSlot),
            .shadowCascadeSrvs = {
                shadowMap->CascadeSrv(0),
                shadowMap->CascadeSrv(1),
                shadowMap->CascadeSrv(2),
                shadowMap->CascadeSrv(FarShadowSlot),
            },
            .irradianceSrv = ibl->IrradianceSrv(),
            .prefilteredSrv = ibl->PrefilteredSrv(),
            .brdfLutSrv = ibl->BrdfLutSrv(),
            .ssaoSrv = ssaoDescriptor,
            .temporalShadowSrv = temporalSrv,
            .localShadowArraySrv = localShadowMap->ArraySrv(),
            .tileLightMasksSrv = lightCullingPass->TileLightMasksSrv(frameSlot),
        };
        pipelines.SyncFrameDescriptors(frameSlot, bindings);
    }

    GpuContext& gpu;
    std::uint8_t maxMsaaSamples = SceneRenderer3D::MsaaSamples;
    std::uint8_t msaaSamples = SceneRenderer3D::MsaaSamples;
    std::uint32_t maxMaterialTextures = SceneRenderer3D::DefaultMaxMaterialTextures;
    ShadowQuality shadowQuality = ShadowQuality::Medium;
    float lodBias = 1.0f;
    float vertexSnapGridX = 0.0f;
    float vertexSnapGridY = 0.0f;
    TextureFilter3D textureFilter = TextureFilter3D::Linear;
    AtmosphereSettings atmosphere{};
    SsaoSettings ssao{};
    PostProcessSettings postProcess{};
    RenderStats3D lastStats{};
    bool iblDirty = true;
    bool frameRendered = false;
    std::uint32_t preparedFrameSlot = 0;

    // Destruction order: subsystems/passes/debug/frame buffers destroyed before pipelines (pool + layouts).
    ScenePipelines3D pipelines;
    SceneFrameBuilder3D frameBuilder;
    SceneDebugOverlay3D debugOverlay;

    std::unique_ptr<ShadowMap3D> shadowMap;
    std::unique_ptr<LocalShadowMap3D> localShadowMap;
    std::unique_ptr<ShadowSystem3D> shadowSystem;
    std::unique_ptr<TemporalShadowPass> temporalShadowPass;
    std::unique_ptr<LightCullingPass3D> lightCullingPass;
    std::unique_ptr<IblBaker> ibl;
    std::unique_ptr<ResourceStore3D> resources;
    std::unique_ptr<PostProcess3D> postProcessPass;
    std::unique_ptr<ParticleRenderer3D> particlePass;
    std::unique_ptr<ParticleRenderer3D> viewmodelParticlePass;
    std::unique_ptr<SkinningPass3D> skinningPass;
    StaticSceneBvh3D staticBvh;
    RenderMode3D mode = RenderMode3D::Raster;
    std::unique_ptr<RayTracingPass3D> rays;
    bool denoisePaths = true;

    std::vector<IHdrRenderPass3D*> customHdrPasses;
    IPresentPass3D* presentPass = nullptr;
    Mat4 lastView{};
    Mat4 lastInvView{};
    Mat4 lastProj{};
    Mat4 lastVmProj{};
    GlobalLight lastLight{};
};

SceneRenderer3D::SceneRenderer3D(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<SceneRenderer3D> SceneRenderer3D::Create(GpuContext& gpu,
    const SceneRenderer3DConfig& config) {
    return std::unique_ptr<SceneRenderer3D>(new SceneRenderer3D(std::make_unique<Impl>(gpu, config)));
}

std::unique_ptr<SceneRenderer3D> SceneRenderer3D::Create(GpuContext& gpu, std::uint32_t initialObjectCapacity) {
    return Create(gpu, SceneRenderer3DConfig{.initialObjectCapacity = initialObjectCapacity});
}

std::uint32_t SceneRenderer3D::MaterialTextureCapacity() const noexcept {
    return impl_->resources->MaxMaterialTextures();
}

bool SceneRenderer3D::SupportsRayTracing() const noexcept {
    const auto& desc = impl_->gpu.Core().GetDeviceDesc(impl_->gpu.Device());
    return desc.tiers.rayTracing >= 2 && desc.shaderModel >= NriShaderModel(6,5);
}

RenderMode3D SceneRenderer3D::GetRenderMode() const noexcept { return impl_->mode; }

void SceneRenderer3D::SetPathTracingDenoising(bool enabled) noexcept {
    impl_->denoisePaths = enabled;
}

bool SceneRenderer3D::SetRenderMode(RenderMode3D mode) {
    if (mode == impl_->mode) return true;
    if (mode != RenderMode3D::Raster) {
        if ((mode != RenderMode3D::RayTracing && mode != RenderMode3D::PathTracing) || !SupportsRayTracing())
            return false;
        if (!impl_->rays) impl_->rays = std::make_unique<RayTracingPass3D>(impl_->gpu);
        impl_->rays->ResetHistory();
    }
    impl_->mode = mode;
    return true;
}

SceneRenderer3D::~SceneRenderer3D() {
#ifdef GCK_ENABLE_MCP
    if (auto* inspector = McpSceneInspector::current) {
        inspector->Detach(*this);
    }
#endif
    if (impl_) {
        impl_->gpu.WaitIdle();
    }
}

MeshHandle SceneRenderer3D::RegisterMesh(const Mesh3DData& data, bool generateLods) {
    return impl_->resources->RegisterMesh(data, generateLods);
}

MeshHandle SceneRenderer3D::RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
    float baseMinScreenSize) {
    return impl_->resources->RegisterMeshWithLods(baseMesh, extraLods, baseMinScreenSize);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    bool generateLods) {
    return impl_->resources->RegisterSkinnedMesh(data, weights, generateLods);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
    std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize) {
    return impl_->resources->RegisterSkinnedMeshWithLods(baseMesh, weights, extraLods, baseMinScreenSize);
}

std::vector<MeshHandle> SceneRenderer3D::RegisterMeshesWithLods(std::span<const MeshUploadRequest3D> requests) {
    return impl_->resources->RegisterMeshesWithLods(requests);
}

bool SceneRenderer3D::UnregisterMesh(MeshHandle handle) {
    return UnregisterMeshes({&handle, 1}) != 0;
}

std::uint32_t SceneRenderer3D::UnregisterMeshes(std::span<const MeshHandle> handles) {
    const auto removed = impl_->resources->UnregisterMeshes(handles);
    if (removed && impl_->rays) impl_->rays->InvalidateMeshes();
    return removed;
}

TextureHandle SceneRenderer3D::LoadTexture(std::string_view assetPath, bool srgb) {
    return impl_->resources->LoadTexture(assetPath, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::LoadTextures(std::span<const std::string_view> assetPaths) {
    return impl_->resources->LoadTextures(assetPaths);
}

std::vector<TextureHandle> SceneRenderer3D::UploadPreparedTextures(std::span<const PreparedTextureUpload> items) {
    return impl_->resources->UploadPreparedTextures(items);
}

TextureHandle SceneRenderer3D::CreateTexture(std::uint16_t width, std::uint16_t height,
    std::span<const std::uint8_t> rgba, bool srgb) {
    return impl_->resources->CreateTexture(width, height, rgba, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::CreateTextures(std::span<const TextureCreateRequest3D> requests) {
    return impl_->resources->CreateTextures(requests);
}

bool SceneRenderer3D::UnloadTexture(TextureHandle handle) {
    return UnloadTextures({&handle, 1}) != 0;
}

std::uint32_t SceneRenderer3D::UnloadTextures(std::span<const TextureHandle> handles) {
    if (impl_->rays) impl_->rays->ResetHistory();
    return impl_->resources->UnloadTextures(handles);
}

void SceneRenderer3D::SetAtmosphere(const AtmosphereSettings& atmosphere) noexcept {
    // IBL cubemaps depend only on zenith/horizon/ground sky colors (not clouds, sun disc, or fog).
    const bool iblColorsChanged =
        !(impl_->atmosphere.skyZenithColor == atmosphere.skyZenithColor) ||
        !(impl_->atmosphere.skyHorizonColor == atmosphere.skyHorizonColor) ||
        !(impl_->atmosphere.groundHorizonColor == atmosphere.groundHorizonColor);
    impl_->atmosphere = atmosphere;
    if (iblColorsChanged) {
        impl_->iblDirty = true;
    }
}

const AtmosphereSettings& SceneRenderer3D::Atmosphere() const noexcept {
    return impl_->atmosphere;
}

void SceneRenderer3D::Warmup(WindowSize renderViewport, nri::Format swapChainFormat) {
    if (impl_->iblDirty || !impl_->ibl->IsInitialized()) {
        const bool alreadyInitialized = impl_->ibl->IsInitialized();
        if (alreadyInitialized) {
            impl_->gpu.WaitIdle();
        }
        impl_->ibl->Bake(impl_->atmosphere, !alreadyInitialized);
        impl_->iblDirty = false;
    }

    if (renderViewport.width == 0 || renderViewport.height == 0) {
        return;
    }

    impl_->EnsureOffscreenTargets(renderViewport, true, swapChainFormat);
    impl_->SyncFrameDescriptors(impl_->gpu.FrameSlot());
}

void SceneRenderer3D::SetSsao(const SsaoSettings& ssao) noexcept {
    impl_->ssao = ssao;
}

const SsaoSettings& SceneRenderer3D::Ssao() const noexcept {
    return impl_->ssao;
}

void SceneRenderer3D::SetPostProcess(const PostProcessSettings& settings) noexcept {
    impl_->postProcess = settings;
}

const PostProcessSettings& SceneRenderer3D::PostProcess() const noexcept {
    return impl_->postProcess;
}

void SceneRenderer3D::SetMsaaMode(MsaaMode mode) {
    const std::uint8_t samples = std::min(MsaaSampleCount(mode), impl_->maxMsaaSamples);
    if (samples == impl_->msaaSamples) {
        return;
    }
    impl_->msaaSamples = samples;
    impl_->pipelines.RecreateMsaaPipelines(samples);
    impl_->postProcessPass->SetMsaaSamples(samples);
    impl_->particlePass->SetMsaaSamples(samples);
    impl_->viewmodelParticlePass->SetMsaaSamples(samples);
    impl_->debugOverlay.SetMsaaSamples(samples);
    for (IHdrRenderPass3D* pass : impl_->customHdrPasses) {
        pass->OnMsaaChanged(samples);
    }
    impl_->temporalShadowPass->InvalidateHistory();
    impl_->pipelines.MarkDescriptorsDirty();
    impl_->frameRendered = false;
}

MsaaMode SceneRenderer3D::GetMsaaMode() const noexcept {
    return MsaaModeFromSamples(impl_->msaaSamples);
}

std::uint8_t SceneRenderer3D::ActiveMsaaSamples() const noexcept {
    return impl_->msaaSamples;
}

MsaaMode SceneRenderer3D::MaxSupportedMsaaMode() const noexcept {
    return MsaaModeFromSamples(impl_->maxMsaaSamples);
}

GpuContext& SceneRenderer3D::Gpu() const noexcept {
    return impl_->gpu;
}

void SceneRenderer3D::AddHdrPass(IHdrRenderPass3D* pass) {
    if (!pass) {
        return;
    }
    auto& passes = impl_->customHdrPasses;
    if (std::find(passes.begin(), passes.end(), pass) != passes.end()) {
        return;
    }
    passes.push_back(pass);
    pass->OnMsaaChanged(impl_->msaaSamples);
}

void SceneRenderer3D::RemoveHdrPass(IHdrRenderPass3D* pass) noexcept {
    std::erase(impl_->customHdrPasses, pass);
}

void SceneRenderer3D::SetPresentPass(IPresentPass3D* pass) noexcept {
    impl_->presentPass = pass;
}

IPresentPass3D* SceneRenderer3D::PresentPass() const noexcept {
    return impl_->presentPass;
}

void SceneRenderer3D::SetVertexSnapGrid(float gridX, float gridY) noexcept {
    impl_->vertexSnapGridX = gridX > 0.0f ? gridX : 0.0f;
    impl_->vertexSnapGridY = gridY > 0.0f ? gridY : 0.0f;
}

float SceneRenderer3D::VertexSnapGridX() const noexcept {
    return impl_->vertexSnapGridX;
}

float SceneRenderer3D::VertexSnapGridY() const noexcept {
    return impl_->vertexSnapGridY;
}

void SceneRenderer3D::SetTextureFilter(TextureFilter3D filter) noexcept {
    impl_->textureFilter = filter;
}

TextureFilter3D SceneRenderer3D::TextureFilter() const noexcept {
    return impl_->textureFilter;
}

void SceneRenderer3D::SetShadowQuality(ShadowQuality quality) {
    if (quality == impl_->shadowQuality) {
        return;
    }
    impl_->shadowQuality = quality;
    impl_->shadowSystem->InvalidateAll();
    impl_->temporalShadowPass->InvalidateHistory();
    if (quality != ShadowQuality::Off) {
        bool anyResized = false;
        if (impl_->shadowMap->Resize(ShadowCascadeResolutions(quality))) {
            impl_->temporalShadowPass->UpdateExternalDescriptors(
                impl_->postProcessPass->HdrDepthMsaaSrv(), impl_->ShadowCascadeSrvs());
            anyResized = true;
        }
        const std::uint32_t localRes = (quality == ShadowQuality::Low) ? 256u : 512u;
        if (impl_->localShadowMap && impl_->localShadowMap->Resize(localRes)) {
            anyResized = true;
        }
        if (anyResized) {
            impl_->pipelines.MarkDescriptorsDirty();
        }
    }
}

ShadowQuality SceneRenderer3D::GetShadowQuality() const noexcept {
    return impl_->shadowQuality;
}

void SceneRenderer3D::SetLodBias(float bias) noexcept {
    impl_->lodBias = std::clamp(bias, 0.25f, 4.0f);
}

float SceneRenderer3D::LodBias() const noexcept {
    return impl_->lodBias;
}

void SceneRenderer3D::SetStaticObjects(std::span<const Object3D> objects) {
    impl_->staticBvh.Rebuild(objects, *impl_->resources);
}

void SceneRenderer3D::ClearStaticObjects() noexcept {
    impl_->staticBvh.Clear();
}

std::uint32_t SceneRenderer3D::StaticObjectCount() const noexcept {
    return impl_->staticBvh.ItemCount();
}

RenderStats3D SceneRenderer3D::LastFrameStats() const noexcept {
    return impl_->lastStats;
}

#ifndef NDEBUG
void SceneRenderer3D::SetDebugWireframe(bool enabled) noexcept {
    impl_->debugOverlay.SetWireframe(enabled);
}

bool SceneRenderer3D::DebugWireframe() const noexcept {
    return impl_->debugOverlay.Wireframe();
}

void SceneRenderer3D::SetDebugView(DebugViewMode mode) noexcept {
    impl_->debugOverlay.SetViewMode(mode);
}

DebugViewMode SceneRenderer3D::DebugView() const noexcept {
    return impl_->debugOverlay.ViewMode();
}

void SceneRenderer3D::SetDebugPhysics(const Physics* physics) noexcept {
    impl_->debugOverlay.SetPhysics(physics);
}

const Physics* SceneRenderer3D::DebugPhysics() const noexcept {
    return impl_->debugOverlay.PhysicsWorld();
}
#endif

void SceneRenderer3D::RenderOffscreenPasses(nri::CommandBuffer& commands, const Camera3D& inputCamera,
    WindowSize viewport, const GlobalLight& inputLight, std::span<const Object3D> objects,
    std::span<const LocalLight> localLights, std::span<const ParticleRenderData> particles,
    std::span<const Object3D> viewmodelObjects, const ViewmodelRenderSettings& viewmodelSettings,
    std::span<const ParticleRenderData> viewmodelParticles) {
#ifdef GCK_ENABLE_MCP
    auto* inspector = McpSceneInspector::current;
    if (inspector && !inspector->Begin(*this, *impl_->resources, inputCamera, inputLight, viewport, objects,
            localLights, impl_->staticBvh.Items())) {
        inspector = nullptr;
    }
    const auto& camera = inspector ? inspector->camera : inputCamera;
    const auto& light = inspector ? inspector->light : inputLight;
#else
    const auto& camera = inputCamera;
    const auto& light = inputLight;
#endif

    if (impl_->skinningPass) {
        impl_->skinningPass->ResetFrame();
    }
    impl_->debugOverlay.BeginFrame();
    impl_->frameRendered = false;
    impl_->lastStats = {};
    impl_->preparedFrameSlot = impl_->gpu.FrameSlot();
    if (viewport.width == 0 || viewport.height == 0) {
        return;
    }

    impl_->gpu.Core().CmdSetDescriptorPool(commands, *impl_->pipelines.DescriptorPool());

    if (impl_->mode != RenderMode3D::Raster) {
        if (particles.empty() && viewmodelObjects.empty() &&
#ifndef NDEBUG
            DebugView() == DebugViewMode::Final && !DebugWireframe() &&
#endif
            viewmodelParticles.empty() && impl_->customHdrPasses.empty()) {
            const ScopedGpuProfileScope scope(impl_->gpu, commands,
                impl_->mode == RenderMode3D::PathTracing ? "Path tracing" : "Ray tracing");
            impl_->EnsureOffscreenTargets(viewport, false);
            auto& post = *impl_->postProcessPass;
            if (impl_->rays->Record(commands, impl_->mode, camera, light, localLights, impl_->atmosphere, objects,
                    impl_->staticBvh.Items(), *impl_->resources, *impl_->pipelines.MaterialTextureSet(),
                    impl_->skinningPass, impl_->pipelines.DescriptorPool(), impl_->denoisePaths, post, impl_->lastStats)) {
                impl_->lastView = camera.ViewMatrix();
                impl_->lastInvView = Mat4Inverse(impl_->lastView);
                impl_->lastProj = camera.ProjectionMatrix(static_cast<float>(viewport.width)/viewport.height);
                impl_->lastVmProj = impl_->lastProj;
                impl_->lastLight = light;
                post.EnsureDepthInShaderRead(commands);
                if (impl_->presentPass) {
                    post.CapturePresentDepth(commands, impl_->preparedFrameSlot, impl_->lastProj, false);
                }
                post.ExecuteResolveAndBloom(commands, impl_->preparedFrameSlot, impl_->postProcess,
                    impl_->presentPass != nullptr);
                impl_->frameRendered = true;
                return;
            }
        }
        impl_->rays->ResetHistory();
        if (impl_->skinningPass) impl_->skinningPass->ResetFrame();
    }

    if (impl_->iblDirty || !impl_->ibl->IsInitialized()) {
        const ScopedGpuProfileScope gpuScope(impl_->gpu, commands, "IBL Bake");
        const bool alreadyInitialized = impl_->ibl->IsInitialized();
        impl_->ibl->RecordBake(commands, impl_->atmosphere, !alreadyInitialized);
        impl_->iblDirty = false;
    }

    impl_->EnsureOffscreenTargets(viewport, false);

    const float aspect = static_cast<float>(viewport.width) / static_cast<float>(viewport.height);
    const bool shadowsEnabled = (impl_->shadowQuality != ShadowQuality::Off);
    const std::array<std::uint32_t, ShadowMapCount> shadowSizes = impl_->shadowMap->Sizes();
    const ShadowFrameState shadowState =
        impl_->shadowSystem->UpdateFrame(camera, aspect, light, shadowsEnabled, shadowSizes);

    const SceneFrameBuildInput buildInput{
        .frameSlot = impl_->preparedFrameSlot,
        .viewport = viewport,
        .camera = &camera,
        .light = &light,
        .atmosphere = &impl_->atmosphere,
        .ssao = &impl_->ssao,
        .shadowState = &shadowState,
        .shadowSizes = shadowSizes,
        .shadowsEnabled = shadowsEnabled,
        .lodBias = impl_->lodBias,
        .vertexSnapGridX = impl_->vertexSnapGridX,
        .vertexSnapGridY = impl_->vertexSnapGridY,
        .textureFilter = impl_->textureFilter,
        .staticBvh = &impl_->staticBvh,
        .objects = objects,
        .localLights = localLights,
        .particles = particles,
        .viewmodelObjects = viewmodelObjects,
        .viewmodelSettings = &viewmodelSettings,
        .viewmodelParticles = viewmodelParticles,
        .resources = impl_->resources.get(),
        .skinningPass = &impl_->skinningPass,
        .sharedPool = impl_->pipelines.DescriptorPool(),
        .particlePass = impl_->particlePass.get(),
        .viewmodelParticlePass = impl_->viewmodelParticlePass.get(),
        .customHdrPasses = impl_->customHdrPasses,
        .debugOverlay = &impl_->debugOverlay,
#ifdef GCK_ENABLE_MCP
        .mcpInspector = inspector,
#endif
    };
    const PreparedSceneFrame frame = impl_->frameBuilder.BuildFrame(buildInput);

    if (frame.buffersReallocated) {
        impl_->pipelines.MarkDescriptorsDirty();
    }
    impl_->SyncFrameDescriptors(impl_->preparedFrameSlot);

    impl_->lastView = frame.view;
    impl_->lastInvView = frame.invView;
    impl_->lastProj = frame.proj;
    impl_->lastVmProj = frame.vmProj;
    impl_->lastLight = light;
    impl_->lastStats = frame.stats;

    const ScenePassContext passCtx{
        .gpu = &impl_->gpu,
        .pipelines = &impl_->pipelines,
        .resources = impl_->resources.get(),
        .frame = &frame,
        .msaaSamples = impl_->msaaSamples,
        .ssao = &impl_->ssao,
        .postProcess = &impl_->postProcess,
        .skinningPass = impl_->skinningPass.get(),
        .shadowMap = impl_->shadowMap.get(),
        .localShadowMap = impl_->localShadowMap.get(),
        .temporalShadowPass = impl_->temporalShadowPass.get(),
        .lightCullingPass = impl_->lightCullingPass.get(),
        .localLightsSrv = impl_->frameBuilder.LocalLightsSrv(impl_->preparedFrameSlot),
        .postProcessPass = impl_->postProcessPass.get(),
        .particlePass = impl_->particlePass.get(),
        .viewmodelParticlePass = impl_->viewmodelParticlePass.get(),
        .customHdrPasses = impl_->customHdrPasses,
        .hasPresentPass = impl_->presentPass != nullptr,
        .debugOverlay = &impl_->debugOverlay,
    };
    ExecuteSceneOffscreenPasses(commands, passCtx);

    impl_->frameRendered = true;
}

void SceneRenderer3D::Draw(nri::CommandBuffer& commands, nri::Format colorFormat) {
    if (!impl_->frameRendered) {
        return;
    }
    if (impl_->presentPass) {
        const ScopedGpuProfileScope presentScope(impl_->gpu, commands, impl_->presentPass->DebugName());
        const PresentPassContext presentCtx{
            .frameSlot = impl_->preparedFrameSlot,
            .offscreenSize = impl_->postProcessPass->OffscreenSize(),
            .colorFormat = colorFormat,
            .ldrSrv = impl_->postProcessPass->LdrSrv(),
            .ldrTexture = impl_->postProcessPass->LdrTexture(),
            .linearDepthSrv = impl_->postProcessPass->PresentDepthSrv(),
            .view = impl_->lastView,
            .invView = impl_->lastInvView,
            .proj = impl_->lastProj,
            .viewmodelProj = impl_->lastVmProj,
            .light = impl_->lastLight,
            .atmosphere = impl_->atmosphere,
        };
        impl_->presentPass->DrawPresent(commands, presentCtx);
        return;
    }
    const ScopedGpuProfileScope postScope(impl_->gpu, commands, "Post-processing");
    impl_->gpu.Core().CmdSetDescriptorPool(commands, *impl_->pipelines.DescriptorPool());
    impl_->postProcessPass->DrawComposite(commands, impl_->preparedFrameSlot, colorFormat);
}

} // namespace gck
