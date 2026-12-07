#include "mid/renderer3d/StylizedPostPass.hpp"

#include <FullscreenVS.hpp>
#include <StylizedCompositeMsaaPS.hpp>
#include <StylizedCompositeResolvedPS.hpp>
#include <StylizedCompositeSinglePS.hpp>
#include <StylizedCompositeSingleResolvedPS.hpp>

namespace gck::detail3d {

StylizedPostPass::StylizedPostPass(GpuContext& gpu, nri::PipelineLayout& compositeLayout) : gpu_(gpu) {
    const auto& core = gpu_.Core();
    const nri::ColorAttachmentDesc color{
        .format = LdrFormat,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };

    const auto makeComposite = [&](const void* psCode, std::uint64_t psSize, const char* label, NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
            {nri::StageBits::FRAGMENT_SHADER, psCode, psSize},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = &compositeLayout,
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &color, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };

    makeComposite(StylizedCompositeResolvedPS, sizeof(StylizedCompositeResolvedPS),
        "Create stylized outline resolved composite pipeline", compositeResolvedPipeline_);
    makeComposite(StylizedCompositeMsaaPS, sizeof(StylizedCompositeMsaaPS),
        "Create stylized outline direct MSAA composite pipeline", compositeMsaaPipeline_);
    makeComposite(StylizedCompositeSingleResolvedPS, sizeof(StylizedCompositeSingleResolvedPS),
        "Create stylized outline single-sample bloom composite pipeline", compositeSingleResolvedPipeline_);
    makeComposite(StylizedCompositeSinglePS, sizeof(StylizedCompositeSinglePS),
        "Create stylized outline single-sample direct composite pipeline", compositeSinglePipeline_);
}

void StylizedPostPass::SetMsaaSamples(std::uint8_t samples) {
    if (samples == msaaSamples_) {
        return;
    }
    gpu_.WaitIdle();
    DestroyTarget();
    msaaSamples_ = samples;
}

bool StylizedPostPass::EnsureNormalTarget(WindowSize viewport) {
    if (viewport == targetSize_ && normalMsaaTexture_) {
        return false;
    }

    // Wait only when recreating an existing target so descriptor updates remain race-free without stalling first init.
    if (normalMsaaTexture_) {
        gpu_.WaitIdle();
        DestroyTarget();
    }

    const auto& core = gpu_.Core();
    nri::TextureDesc normalMsaaDesc{};
    normalMsaaDesc.type = nri::TextureType::TEXTURE_2D;
    normalMsaaDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    normalMsaaDesc.format = NormalFormat;
    normalMsaaDesc.width = static_cast<nri::Dim_t>(viewport.width);
    normalMsaaDesc.height = static_cast<nri::Dim_t>(viewport.height);
    normalMsaaDesc.mipNum = 1;
    normalMsaaDesc.layerNum = 1;
    normalMsaaDesc.sampleNum = msaaSamples_;
    normalMsaaDesc.optimizedClearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};

    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, normalMsaaDesc,
        normalMsaaTexture_.Out(core)), "Create stylized view-normal MSAA texture");
    CheckNri(core.CreateTextureView({.texture = normalMsaaTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        normalMsaaRtv_.Out(core)), "Create stylized view-normal MSAA RTV");
    CheckNri(core.CreateTextureView({
        .texture = normalMsaaTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, normalMsaaSrv_.Out(core)), "Create stylized view-normal MSAA SRV");

    targetSize_ = viewport;
    normalReady_ = false;
    return true;
}

void StylizedPostPass::DestroyTarget() {
    normalMsaaSrv_.Reset();
    normalMsaaRtv_.Reset();
    normalMsaaTexture_.Reset();
    targetSize_ = {};
    normalReady_ = false;
}

nri::TextureBarrierDesc StylizedPostPass::MakePrepassBarrier() noexcept {
    const nri::TextureBarrierDesc barrier{
        .texture = normalMsaaTexture_.Get(),
        .before = normalReady_
            ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                  nri::StageBits::FRAGMENT_SHADER}
            : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
        .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
            nri::StageBits::COLOR_ATTACHMENT},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::COLOR,
    };
    return barrier;
}

nri::TextureBarrierDesc StylizedPostPass::MakeShaderReadBarrier(bool writtenThisFrame) noexcept {
    const nri::TextureBarrierDesc barrier{
        .texture = normalMsaaTexture_.Get(),
        .before = writtenThisFrame
            ? nri::AccessLayoutStage{nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                  nri::StageBits::COLOR_ATTACHMENT}
            : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
        .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
            nri::StageBits::FRAGMENT_SHADER},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::COLOR,
    };
    normalReady_ = true;
    return barrier;
}

void StylizedPostPass::FillOutlineConstants(const StylizedPostEffects& stylized, bool active,
    GpuPostCompositeConstants& out) noexcept {
    const StylizedOutlineSettings& outline = stylized.outline;
    out.outlineParams = {
        active ? 1.0f : 0.0f,
        outline.thickness,
        outline.depthThreshold,
        outline.normalThreshold,
    };
    out.outlineExtra = {
        0.0f,
        outline.fadeStart,
        outline.fadeEnd,
        stylized.enabled ? 1.0f : 0.0f,
    };
    out.outlineColor = {
        outline.color.r,
        outline.color.g,
        outline.color.b,
        0.0f,
    };
}

} // namespace gck::detail3d
