#include "mid/renderer3d/ScenePassExecutor3D.hpp"

#include "low/GpuContext.hpp"
#include "mid/mcp/McpProfiler.hpp"
#include "mid/renderer3d/LightCullingPass3D.hpp"
#include "mid/renderer3d/LocalShadowMap3D.hpp"
#include "mid/renderer3d/ParticleRenderer3D.hpp"
#include "mid/renderer3d/PostProcess3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneDebugOverlay3D.hpp"
#include "mid/renderer3d/ScenePipelines3D.hpp"
#include "mid/renderer3d/ShadowMap3D.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"
#include "mid/renderer3d/TemporalShadowPass.hpp"

namespace gck::detail3d {
namespace {

struct BatchDrawState {
    const nri::CoreInterface* core = nullptr;
    nri::Buffer* indexBuffer = nullptr;
    nri::VertexBufferDesc staticVb{};
    nri::VertexBufferDesc skinnedVb{};

    void Draw(nri::CommandBuffer& commands, std::span<const InstanceBatch> batches, std::uint32_t cascadeIndex) const {
        core->CmdSetIndexBuffer(commands, *indexBuffer, 0, nri::IndexType::UINT32);
        bool vbBound = false;
        bool currentSkinned = false;
        for (const InstanceBatch& batch : batches) {
            if (!vbBound || batch.isSkinned != currentSkinned) {
                const nri::VertexBufferDesc& vbDesc = batch.isSkinned ? skinnedVb : staticVb;
                core->CmdSetVertexBuffers(commands, 0, &vbDesc, 1);
                vbBound = true;
                currentSkinned = batch.isSkinned;
            }
            const DrawRootConstants rc{batch.baseInstance, cascadeIndex};
            core->CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rc, .size = sizeof(rc)});
            core->CmdDrawIndexed(commands, {
                .indexNum = batch.indexCount,
                .instanceNum = batch.instanceCount,
                .baseIndex = batch.baseIndex,
                .baseVertex = static_cast<std::int32_t>(batch.baseVertex),
            });
        }
    }
};

} // namespace

void SetFullViewportAndScissor(const nri::CoreInterface& core, nri::CommandBuffer& commands, WindowSize viewport) {
    const nri::Viewport vp{
        .width = static_cast<float>(viewport.width),
        .height = static_cast<float>(viewport.height),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(viewport.width),
        .height = static_cast<nri::Dim_t>(viewport.height),
    };
    core.CmdSetViewports(commands, &vp, 1);
    core.CmdSetScissors(commands, &scissor, 1);
}

namespace {
void DrawParticlesProfiled(GpuContext& gpu, ParticleRenderer3D& pass, nri::CommandBuffer& commands,
    std::uint32_t frameSlot) {
    if (pass.ActiveCount() > 0u) {
        const ScopedGpuProfileScope partScope(gpu, commands, "Particles");
        pass.Draw(commands, frameSlot);
    } else {
        pass.Draw(commands, frameSlot);
    }
}

void ExecuteSkinningPass(nri::CommandBuffer& commands, const ScenePassContext& ctx) {
    if (!ctx.skinningPass) {
        return;
    }
    if (ctx.skinningPass->DispatchedMeshCount() > 0u) {
        const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Compute Skinning");
        ctx.skinningPass->UploadAndDispatch(commands, ctx.frame->frameSlot, *ctx.resources);
    } else {
        ctx.skinningPass->UploadAndDispatch(commands, ctx.frame->frameSlot, *ctx.resources);
    }
}

void ExecuteShadowPasses(nri::CommandBuffer& commands, const ScenePassContext& ctx, const BatchDrawState& draw) {
    const auto& core = ctx.gpu->Core();
    const PreparedSceneFrame& frame = *ctx.frame;
    const ScenePipelines3D& pipelines = *ctx.pipelines;

    // Pass 1: 3-Cascade CSM + Cached Far Shadow Map (D16_UNORM Depth-Only)
    const ShadowFrameState& shadowState = *frame.shadowState;
    if (frame.shadowsEnabled && shadowState.updateMask != 0u) {
        const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Shadow Maps");
        ctx.shadowMap->BeginCascades(commands, shadowState.updateMask);
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((shadowState.updateMask & (1u << c)) == 0u) {
                continue;
            }
            ctx.shadowMap->BeginCascadePass(commands, c);
            if (!frame.cascadeBatches[c].empty()) {
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.ShadowLayout());
                core.CmdSetPipeline(commands, *pipelines.ShadowPipeline());
                core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = pipelines.ShadowSet(frame.frameSlot)});
                draw.Draw(commands, frame.cascadeBatches[c], c);
            }
            ctx.shadowMap->EndCascadePass(commands);
        }
        ctx.shadowMap->EndCascades(commands, shadowState.updateMask);
    } else {
        ctx.shadowMap->EnsureShaderReadState(commands);
    }

    // Pass 1b: Dynamic Local Light Shadow Maps (Spot 1 slice / Point 6 faces)
    if (frame.shadowsEnabled && frame.activeLocalShadowSlices > 0u) {
        const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Local Shadows");
        ctx.localShadowMap->BeginSlices(commands, frame.activeLocalShadowSlices);
        for (std::uint32_t s = 0; s < frame.activeLocalShadowSlices; ++s) {
            ctx.localShadowMap->BeginSlicePass(commands, s);
            if (!frame.localShadowBatches[s].empty()) {
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.ShadowLayout());
                core.CmdSetPipeline(commands, *pipelines.LocalShadowPipeline());
                core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = pipelines.ShadowSet(frame.frameSlot)});
                draw.Draw(commands, frame.localShadowBatches[s], s);
            }
            ctx.localShadowMap->EndSlicePass(commands);
        }
        ctx.localShadowMap->EndSlices(commands, frame.activeLocalShadowSlices);
    } else {
        ctx.localShadowMap->EnsureShaderReadState(commands);
    }
}

void ExecuteDepthPrepass(nri::CommandBuffer& commands, const ScenePassContext& ctx, const BatchDrawState& draw) {
    const auto& core = ctx.gpu->Core();
    const PreparedSceneFrame& frame = *ctx.frame;
    const ScenePipelines3D& pipelines = *ctx.pipelines;

    const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Depth Pre-pass");
    ctx.postProcessPass->TransitionDepthForPrepass(commands);

    nri::RenderingDesc depthPass{};
    depthPass.depth.descriptor = ctx.postProcessPass->HdrDepthMsaaDsv();
    depthPass.depth.clearValue.depthStencil.depth = 1.0f;
    depthPass.depth.loadOp = nri::LoadOp::CLEAR;
    depthPass.depth.storeOp = nri::StoreOp::STORE;
    core.CmdBeginRendering(commands, depthPass);

    SetFullViewportAndScissor(core, commands, frame.viewport);

    if (!frame.cameraBatches.empty()) {
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.ShadowLayout());
        core.CmdSetPipeline(commands, *pipelines.DepthPrepassPipeline());
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = pipelines.ShadowSet(frame.frameSlot)});
        draw.Draw(commands, frame.cameraBatches, 0u);
    }

    core.CmdEndRendering(commands);
}

void ExecuteTemporalShadowPass(nri::CommandBuffer& commands, const ScenePassContext& ctx) {
    const PreparedSceneFrame& frame = *ctx.frame;
    if (!frame.shadowsEnabled) {
        ctx.temporalShadowPass->EnsureShaderReadState(commands);
        return;
    }

    const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Temporal Shadows");
    ctx.postProcessPass->EnsureDepthInShaderRead(commands);

    const ShadowFrameState& shadowState = *frame.shadowState;
    TemporalShadowInput tsInput{};
    tsInput.view = frame.view;
    tsInput.invView = frame.invView;
    tsInput.proj = frame.proj;
    tsInput.viewProj = frame.viewProj;
    tsInput.cascadeViewProj = shadowState.viewProj;
    tsInput.cascadeSplits = {
        shadowState.splits[0],
        shadowState.splits[1],
        shadowState.splits[2],
        0.0f,
    };
    tsInput.cascadeTexelSizes = {
        shadowState.texelWorldSizes[0],
        shadowState.texelWorldSizes[1],
        shadowState.texelWorldSizes[2],
        0.0f,
    };
    tsInput.cascadeInvSizes = {
        1.0f / static_cast<float>(frame.shadowSizes[0]),
        1.0f / static_cast<float>(frame.shadowSizes[1]),
        1.0f / static_cast<float>(frame.shadowSizes[2]),
        shadowState.cascade0ZSpan,
    };
    tsInput.farShadowParams = {
        shadowState.texelWorldSizes[FarShadowSlot],
        1.0f / static_cast<float>(frame.shadowSizes[FarShadowSlot]),
        shadowState.farMaxDistance,
        1.0f,
    };
    tsInput.toLightDir = shadowState.toLightDir;
    tsInput.cameraPos = frame.hdrCtx.camera->position;
    tsInput.sunMoving = shadowState.sunMoving;
    ctx.temporalShadowPass->Execute(commands, frame.frameSlot, ctx.msaaSamples == 1, tsInput);
}

void ExecuteLightCullingPass(nri::CommandBuffer& commands, const ScenePassContext& ctx) {
    const PreparedSceneFrame& frame = *ctx.frame;
    if (!ctx.lightCullingPass || frame.stats.localLightCount == 0u) {
        return;
    }

    const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Light Culling");
    ctx.postProcessPass->EnsureDepthInShaderRead(commands);
    ctx.lightCullingPass->Execute(commands, frame.frameSlot, frame.viewport, frame.view, frame.proj,
        frame.stats.localLightCount, ctx.msaaSamples == 1, ctx.postProcessPass->HdrDepthMsaaSrv(),
        ctx.localLightsSrv);
}

void ExecuteMainHdrPass(nri::CommandBuffer& commands, const ScenePassContext& ctx, const BatchDrawState& draw) {
    const auto& core = ctx.gpu->Core();
    const PreparedSceneFrame& frame = *ctx.frame;
    const ScenePipelines3D& pipelines = *ctx.pipelines;
    SceneDebugOverlay3D& debugOverlay = *ctx.debugOverlay;

    const ScopedGpuProfileScope geometryScope(*ctx.gpu, commands, "Geometry");
    ctx.postProcessPass->TransitionForHdrPass(commands);

    nri::AttachmentDesc hdrColor{};
    hdrColor.descriptor = ctx.postProcessPass->HdrMsaaRtv();
    hdrColor.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
    hdrColor.loadOp = nri::LoadOp::CLEAR;
    hdrColor.storeOp = nri::StoreOp::STORE;

    nri::RenderingDesc hdrPass{};
    hdrPass.colors = &hdrColor;
    hdrPass.colorNum = 1;
    hdrPass.depth.descriptor = ctx.postProcessPass->HdrDepthMsaaDsv();
    hdrPass.depth.loadOp = nri::LoadOp::LOAD;
    hdrPass.depth.storeOp = nri::StoreOp::STORE;
    core.CmdBeginRendering(commands, hdrPass);

    SetFullViewportAndScissor(core, commands, frame.viewport);

    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.MainLayout());
    core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = pipelines.MainSet(frame.frameSlot)});
    core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = pipelines.MaterialTextureSet()});

    if (!frame.cameraBatches.empty()) {
        core.CmdSetPipeline(commands, *pipelines.MainGeometryPipeline(debugOverlay.UseOverdrawPipeline()));
        draw.Draw(commands, frame.cameraBatches, 0u);
    }

    if (debugOverlay.DrawSkyboxAndParticles()) {
        core.CmdSetPipeline(commands, *pipelines.SkyboxPipeline());
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
    }

    if (!frame.translucentBatches.empty() && !debugOverlay.UseOverdrawPipeline()) {
        const ScopedGpuProfileScope transScope(*ctx.gpu, commands, "Translucent");
        core.CmdSetPipeline(commands, *pipelines.TranslucentPipeline());
        draw.Draw(commands, frame.translucentBatches, 0u);
    }

    if (debugOverlay.Wireframe() && !frame.cameraBatches.empty() && pipelines.WireframePipeline()) {
        const ScopedGpuProfileScope dbgScope(*ctx.gpu, commands, "Debug Overlay");
        core.CmdSetPipeline(commands, *pipelines.WireframePipeline());
        draw.Draw(commands, frame.cameraBatches, 0u);
    }

    if (!ctx.customHdrPasses.empty()) {
        for (IHdrRenderPass3D* pass : ctx.customHdrPasses) {
            const ScopedGpuProfileScope customScope(*ctx.gpu, commands, pass->DebugName());
            pass->DrawHdr(commands, frame.hdrCtx);
        }
        core.CmdSetDescriptorPool(commands, *pipelines.DescriptorPool());
    }

    if (debugOverlay.DrawSkyboxAndParticles()) {
        DrawParticlesProfiled(*ctx.gpu, *ctx.particlePass, commands, frame.frameSlot);
    }

    debugOverlay.DrawWorld(commands, frame.frameSlot, frame.viewProj);

    core.CmdEndRendering(commands);
}

void ExecuteViewmodelPass(nri::CommandBuffer& commands, const ScenePassContext& ctx, const BatchDrawState& draw) {
    const PreparedSceneFrame& frame = *ctx.frame;
    if (!frame.hasViewmodelRender) {
        return;
    }

    const auto& core = ctx.gpu->Core();
    const ScenePipelines3D& pipelines = *ctx.pipelines;
    SceneDebugOverlay3D& debugOverlay = *ctx.debugOverlay;

    const ScopedGpuProfileScope vmScope(*ctx.gpu, commands, "Viewmodel");
    const bool hasVmBatches = !frame.viewmodelBatches.empty();

    // Pass 4b: Viewmodel Depth Pre-pass
    if (hasVmBatches) {
        ctx.postProcessPass->TransitionForViewmodelPrepass(commands);

        nri::RenderingDesc vmDepthPass{};
        vmDepthPass.depth.descriptor = ctx.postProcessPass->HdrDepthMsaaDsv();
        vmDepthPass.depth.clearValue.depthStencil.depth = 1.0f;
        vmDepthPass.depth.loadOp = nri::LoadOp::CLEAR;
        vmDepthPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, vmDepthPass);

        SetFullViewportAndScissor(core, commands, frame.viewport);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.ShadowLayout());
        core.CmdSetPipeline(commands, *pipelines.DepthPrepassPipeline());
        core.CmdSetDescriptorSet(commands,
            {.setIndex = 0, .descriptorSet = pipelines.ViewmodelShadowSet(frame.frameSlot)});
        draw.Draw(commands, frame.viewmodelBatches, 0u);

        core.CmdEndRendering(commands);
    }

    // Pass 4c: Viewmodel HDR PBR (+ Debug Wireframe) + Custom HDR + Viewmodel Particles
    {
        ctx.postProcessPass->TransitionForViewmodelHdr(commands, hasVmBatches);

        nri::AttachmentDesc hdrColor{};
        hdrColor.descriptor = ctx.postProcessPass->HdrMsaaRtv();
        hdrColor.loadOp = nri::LoadOp::LOAD;
        hdrColor.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc vmHdrPass{};
        vmHdrPass.colors = &hdrColor;
        vmHdrPass.colorNum = 1;
        vmHdrPass.depth.descriptor = ctx.postProcessPass->HdrDepthMsaaDsv();
        if (hasVmBatches) {
            vmHdrPass.depth.loadOp = nri::LoadOp::LOAD;
        } else {
            vmHdrPass.depth.clearValue.depthStencil.depth = 1.0f;
            vmHdrPass.depth.loadOp = nri::LoadOp::CLEAR;
        }
        vmHdrPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, vmHdrPass);

        SetFullViewportAndScissor(core, commands, frame.viewport);

        if (hasVmBatches) {
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *pipelines.MainLayout());
            core.CmdSetDescriptorSet(commands,
                {.setIndex = 0, .descriptorSet = pipelines.ViewmodelMainSet(frame.frameSlot)});
            core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = pipelines.MaterialTextureSet()});
            core.CmdSetPipeline(commands, *pipelines.MainGeometryPipeline(debugOverlay.UseOverdrawPipeline()));
            draw.Draw(commands, frame.viewmodelBatches, 0u);

            if (debugOverlay.Wireframe() && pipelines.WireframePipeline()) {
                const ScopedGpuProfileScope dbgScope(*ctx.gpu, commands, "Debug Overlay");
                core.CmdSetPipeline(commands, *pipelines.WireframePipeline());
                draw.Draw(commands, frame.viewmodelBatches, 0u);
            }
        }

        if (!ctx.customHdrPasses.empty()) {
            HdrPassContext vmHdrCtx = frame.hdrCtx;
            vmHdrCtx.proj = frame.vmProj;
            vmHdrCtx.viewProj = frame.vmViewProj;
            for (IHdrRenderPass3D* pass : ctx.customHdrPasses) {
                const ScopedGpuProfileScope customScope(*ctx.gpu, commands, pass->DebugName());
                pass->DrawViewmodelHdr(commands, vmHdrCtx);
            }
            core.CmdSetDescriptorPool(commands, *pipelines.DescriptorPool());
        }

        DrawParticlesProfiled(*ctx.gpu, *ctx.viewmodelParticlePass, commands, frame.frameSlot);

        debugOverlay.DrawViewmodel(commands, frame.frameSlot, frame.vmViewProj);

        core.CmdEndRendering(commands);
    }

    if (ctx.hasPresentPass && hasVmBatches) {
        const ScopedGpuProfileScope postScope(*ctx.gpu, commands, "Post-processing");
        ctx.postProcessPass->CapturePresentDepth(commands, frame.frameSlot, frame.vmProj, true);
    }
}

} // namespace

void ExecuteSceneOffscreenPasses(nri::CommandBuffer& commands, const ScenePassContext& ctx) {
    const PreparedSceneFrame& frame = *ctx.frame;

    // Pass 0: GPU Compute Skinning
    ExecuteSkinningPass(commands, ctx);

    const BatchDrawState draw{
        .core = &ctx.gpu->Core(),
        .indexBuffer = ctx.resources->IndexBuffer(),
        .staticVb = {.buffer = ctx.resources->VertexBuffer(), .offset = 0, .stride = sizeof(Vertex3D)},
        .skinnedVb = {
            .buffer = ctx.skinningPass ? ctx.skinningPass->OutputVertexBuffer(frame.frameSlot) : nullptr,
            .offset = 0,
            .stride = sizeof(Vertex3D),
        },
    };

    // Pass 1 & 1b: CSM + Local Light Shadow Maps
    ExecuteShadowPasses(commands, ctx, draw);

    // Pass 2: MSAA Depth Pre-pass
    ExecuteDepthPrepass(commands, ctx, draw);

    // Pass 3: Half-Res SSAO + Separable Bilateral Blur
    if (ctx.ssao->enabled) {
        const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "SSAO");
        ctx.postProcessPass->ExecuteSsao(commands, frame.frameSlot, frame.proj, *ctx.ssao);
    }

    // Pass 3b: Temporal Shadow Filtering
    ExecuteTemporalShadowPass(commands, ctx);

    // Pass 3c: Forward+ Tiled 2.5D Local Light Culling
    ExecuteLightCullingPass(commands, ctx);

    if (ctx.hasPresentPass) {
        const ScopedGpuProfileScope gpuScope(*ctx.gpu, commands, "Post-processing");
        ctx.postProcessPass->CapturePresentDepth(commands, frame.frameSlot, frame.proj, false);
    }

    // Pass 4: HDR MSAA PBR + Skybox + Custom HDR + Particles + Debug
    ExecuteMainHdrPass(commands, ctx, draw);

    // Pass 4b & 4c: Dedicated First-Person Viewmodel Depth + HDR
    ExecuteViewmodelPass(commands, ctx, draw);

    // Pass 5, 6, 7: Optional Karis Resolve + Bloom + ToneMap
    {
        const ScopedGpuProfileScope postScope(*ctx.gpu, commands, "Post-processing");
        ctx.postProcessPass->ExecuteResolveAndBloom(commands, frame.frameSlot, *ctx.postProcess, ctx.hasPresentPass);
    }
}

} // namespace gck::detail3d
