#pragma once

#include "mid/HdrRenderPass3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/renderer3d/SceneFrameBuilder3D.hpp"

#include <NRI.h>

#include <cstdint>
#include <span>

namespace gck {
class GpuContext;
}

namespace gck::detail3d {

class LightCullingPass3D;
class LocalShadowMap3D;
class ParticleRenderer3D;
class PostProcess3D;
class ResourceStore3D;
class SceneDebugOverlay3D;
class ScenePipelines3D;
class ShadowMap3D;
class SkinningPass3D;
class TemporalShadowPass;

void SetFullViewportAndScissor(const nri::CoreInterface&, nri::CommandBuffer&, WindowSize);

struct ScenePassContext {
    GpuContext* gpu = nullptr;
    const ScenePipelines3D* pipelines = nullptr;
    const ResourceStore3D* resources = nullptr;
    const PreparedSceneFrame* frame = nullptr;
    std::uint8_t msaaSamples = 1;
    const SsaoSettings* ssao = nullptr;
    const PostProcessSettings* postProcess = nullptr;
    SkinningPass3D* skinningPass = nullptr;
    ShadowMap3D* shadowMap = nullptr;
    LocalShadowMap3D* localShadowMap = nullptr;
    TemporalShadowPass* temporalShadowPass = nullptr;
    LightCullingPass3D* lightCullingPass = nullptr;
    const nri::Descriptor* localLightsSrv = nullptr;
    PostProcess3D* postProcessPass = nullptr;
    ParticleRenderer3D* particlePass = nullptr;
    ParticleRenderer3D* viewmodelParticlePass = nullptr;
    std::span<IHdrRenderPass3D* const> customHdrPasses;
    bool hasPresentPass = false;
    SceneDebugOverlay3D* debugOverlay = nullptr;
};

// Records all offscreen 3D rendering passes (Passes 0 through 7) from a PreparedSceneFrame.
void ExecuteSceneOffscreenPasses(nri::CommandBuffer& commands, const ScenePassContext& ctx);

} // namespace gck::detail3d
