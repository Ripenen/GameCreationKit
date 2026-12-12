#include "mid/renderer3d/TemporalShadowPass.hpp"

#include "core/SimulationClock.hpp"

#include <FullscreenVS.hpp>
#include <TemporalShadowRawPS.hpp>
#include <TemporalShadowRawSinglePS.hpp>
#include <TemporalShadowResolvePS.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gck::detail3d {
namespace {

inline constexpr nri::Format TemporalShadowFormat = nri::Format::RG16_SFLOAT;

} // namespace

TemporalShadowPass::TemporalShadowPass(GpuContext& gpu, nri::DescriptorPool* sharedPool) : gpu_(gpu) {
    const auto& core = gpu_.Core();

    // 1. Raw pass layout: b0 CBV, t0..t4 (depth + 4 shadow maps), s0 comparison sampler, s1 clamp sampler.
    const nri::DescriptorRangeDesc rawRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER},
        {0, 1 + ShadowMapCount, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorSetDesc rawSetDesc{0, rawRanges, 2};

    nri::RootSamplerDesc rawSamplers[2]{};
    rawSamplers[0].registerIndex = 0;
    rawSamplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    rawSamplers[0].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::NEAREST};
    rawSamplers[0].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
    };
    rawSamplers[0].desc.compareOp = nri::CompareOp::LESS_EQUAL;
    rawSamplers[0].desc.borderColor.f = {1.0f, 1.0f, 1.0f, 1.0f};
    rawSamplers[0].desc.mipMax = 1.0f;

    rawSamplers[1].registerIndex = 1;
    rawSamplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    rawSamplers[1].desc.filters = {nri::Filter::NEAREST, nri::Filter::NEAREST, nri::Filter::NEAREST};
    rawSamplers[1].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    rawSamplers[1].desc.mipMax = 1.0f;

    const nri::PipelineLayoutDesc rawLayoutDesc{
        .rootRegisterSpace = 1,
        .rootSamplers = rawSamplers,
        .rootSamplerNum = 2,
        .descriptorSets = &rawSetDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), rawLayoutDesc, rawLayout_.Out(core)),
        "Create temporal shadow raw pipeline layout");

    // 2. Resolve pass layout: b0 CBV, t0 rawShadow, t1 prevHistory.
    const nri::DescriptorRangeDesc resolveRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER},
        {0, 2, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorSetDesc resolveSetDesc{0, resolveRanges, 2};
    const nri::PipelineLayoutDesc resolveLayoutDesc{
        .descriptorSets = &resolveSetDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), resolveLayoutDesc, resolveLayout_.Out(core)),
        "Create temporal shadow resolve pipeline layout");

    // 3. Allocate sets from shared pool
    CheckNri(core.AllocateDescriptorSets(*sharedPool, *rawLayout_, 0, rawSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate temporal shadow raw descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*sharedPool, *resolveLayout_, 0, resolveSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate temporal shadow resolve descriptor sets");

    // 4. Persistently mapped constant buffer
    constants_.Init(gpu_, "Temporal shadow constant buffer");

    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        const nri::Descriptor* cb = constants_.View(i);
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = rawSets_[i], .rangeIndex = 0, .descriptors = &cb, .descriptorNum = 1},
            {.descriptorSet = resolveSets_[i], .rangeIndex = 0, .descriptors = &cb, .descriptorNum = 1},
        };
        core.UpdateDescriptorRanges(updates, 2);
    }

    // 5. Fullscreen graphics pipelines
    const nri::ColorAttachmentDesc colorDesc{
        .format = TemporalShadowFormat,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };
    const auto createFsPipeline = [&](nri::PipelineLayout* layout, const void* psCode, std::uint64_t psSize,
        const char* label, NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
            {nri::StageBits::FRAGMENT_SHADER, psCode, psSize},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = layout,
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &colorDesc, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };

    createFsPipeline(rawLayout_.Get(), TemporalShadowRawPS, sizeof(TemporalShadowRawPS),
        "Create temporal shadow raw MSAA pipeline", rawMsaaPipeline_);
    createFsPipeline(rawLayout_.Get(), TemporalShadowRawSinglePS, sizeof(TemporalShadowRawSinglePS),
        "Create temporal shadow raw single-sample pipeline", rawSinglePipeline_);
    createFsPipeline(resolveLayout_.Get(), TemporalShadowResolvePS, sizeof(TemporalShadowResolvePS),
        "Create temporal shadow resolve pipeline", resolvePipeline_);
}

void TemporalShadowPass::DeferDestroyTargets() noexcept {
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        if (historySrvs_[i]) gpu_.DeferRelease(std::move(historySrvs_[i]));
        if (historyRtvs_[i]) gpu_.DeferRelease(std::move(historyRtvs_[i]));
        if (historyTextures_[i]) gpu_.DeferRelease(std::move(historyTextures_[i]));
    }
    if (rawSrv_) gpu_.DeferRelease(std::move(rawSrv_));
    if (rawRtv_) gpu_.DeferRelease(std::move(rawRtv_));
    if (rawTexture_) gpu_.DeferRelease(std::move(rawTexture_));
    targetSize_ = {};
    rawReady_ = false;
    historyReady_.fill(false);
    hasPrevFrame_ = false;
}

bool TemporalShadowPass::EnsureTargets(WindowSize viewport, nri::Descriptor* depthSrv,
    const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs) {
    if (viewport == targetSize_ && rawTexture_) {
        return false;
    }

    if (rawTexture_) {
        DeferDestroyTargets();
    }

    const auto& core = gpu_.Core();
    nri::TextureDesc texDesc{};
    texDesc.type = nri::TextureType::TEXTURE_2D;
    texDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    texDesc.format = TemporalShadowFormat;
    texDesc.width = static_cast<nri::Dim_t>(viewport.width);
    texDesc.height = static_cast<nri::Dim_t>(viewport.height);
    texDesc.mipNum = 1;
    texDesc.layerNum = 1;
    texDesc.sampleNum = 1;

    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, texDesc,
        rawTexture_.Out(core)), "Create raw temporal shadow texture");
    CheckNri(core.CreateTextureView({.texture = rawTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        rawRtv_.Out(core)), "Create raw temporal shadow RTV");
    CheckNri(core.CreateTextureView({
        .texture = rawTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, rawSrv_.Out(core)), "Create raw temporal shadow SRV");

    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, texDesc,
            historyTextures_[i].Out(core)), "Create temporal shadow history texture");
        CheckNri(core.CreateTextureView({.texture = historyTextures_[i].Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
            historyRtvs_[i].Out(core)), "Create temporal shadow history RTV");
        CheckNri(core.CreateTextureView({
            .texture = historyTextures_[i].Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, historySrvs_[i].Out(core)), "Create temporal shadow history SRV");
    }

    targetSize_ = viewport;
    rawReady_ = false;
    historyReady_.fill(false);
    hasPrevFrame_ = false;
    resolveDirty_.fill(true);

    UpdateExternalDescriptors(depthSrv, shadowSrvs);
    return true;
}

void TemporalShadowPass::UpdateExternalDescriptors(nri::Descriptor* depthSrv,
    const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs) {
    if (!depthSrv) {
        return;
    }
    cachedDepthSrv_ = depthSrv;
    cachedShadowSrvs_ = shadowSrvs;
    rawDirty_.fill(true);
}

void TemporalShadowPass::SyncFrameDescriptors(std::uint32_t frameSlot) {
    nri::UpdateDescriptorRangeDesc updates[2]{};
    std::uint32_t count = 0;

    const nri::Descriptor* rawTextures[1 + ShadowMapCount]{
        cachedDepthSrv_,
        cachedShadowSrvs_[0],
        cachedShadowSrvs_[1],
        cachedShadowSrvs_[2],
        cachedShadowSrvs_[3],
    };
    if (rawDirty_[frameSlot] && cachedDepthSrv_) {
        updates[count++] = {
            .descriptorSet = rawSets_[frameSlot],
            .rangeIndex = 1,
            .descriptors = rawTextures,
            .descriptorNum = 1 + ShadowMapCount,
        };
        rawDirty_[frameSlot] = false;
    }

    const std::uint32_t prevIdx = (frameSlot + GpuContext::FramesInFlight - 1u) % GpuContext::FramesInFlight;
    const nri::Descriptor* resolveTextures[2] = {
        rawSrv_.Get(),
        historySrvs_[prevIdx].Get(),
    };
    if (resolveDirty_[frameSlot] && rawSrv_) {
        updates[count++] = {
            .descriptorSet = resolveSets_[frameSlot],
            .rangeIndex = 1,
            .descriptors = resolveTextures,
            .descriptorNum = 2,
        };
        resolveDirty_[frameSlot] = false;
    }

    if (count > 0) {
        gpu_.Core().UpdateDescriptorRanges(updates, count);
    }
}

void TemporalShadowPass::EnsureShaderReadState(nri::CommandBuffer& commands) {
    std::array<nri::TextureBarrierDesc, GpuContext::FramesInFlight> barriers{};
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        if (historyReady_[i]) {
            continue;
        }
        barriers[count++] = {
            .texture = historyTextures_[i].Get(),
            .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        historyReady_[i] = true;
    }
    if (count > 0) {
        gpu_.Core().CmdBarrier(commands, {.textures = barriers.data(), .textureNum = count});
    }
    hasPrevFrame_ = false;
}

void TemporalShadowPass::Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, bool singleSampleDepth,
    const TemporalShadowInput& input) {
    SyncFrameDescriptors(frameSlot);

    const std::uint64_t resetEpoch = SimulationVisualResetEpoch();
    if (resetEpoch != lastVisualResetEpoch_) {
        lastVisualResetEpoch_ = resetEpoch;
        hasPrevFrame_ = false;
        frameCounter_ = 0;
        lastSimFrame_ = UINT64_MAX;
    }

    const std::uint32_t prevSlot = (frameSlot + GpuContext::FramesInFlight - 1u) % GpuContext::FramesInFlight;
    const Vec3 camDelta = input.cameraPos - prevCameraPos_;
    const bool teleported = hasPrevFrame_ && (Dot(camDelta, camDelta) > 25.0f);
    const bool historyValid = hasPrevFrame_ && !teleported && historyReady_[prevSlot];

    // R2 quasi-random temporal offset for Interleaved Gradient Noise rotation across frames.
    const float frameF = static_cast<float>(frameCounter_ & 1023u);
    const float jitterX = std::fmod(frameF * 0.75487766f, 1.0f) * 64.0f;
    const float jitterY = std::fmod(frameF * 0.56984029f, 1.0f) * 64.0f;
    const float blendAlpha = input.sunMoving ? 0.20f : 0.13f;

    GpuTemporalShadowConstants constants{};
    constants.invView = input.invView;
    constants.prevView = historyValid ? prevView_ : input.view;
    constants.prevViewProj = historyValid ? prevViewProj_ : input.viewProj;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        constants.cascadeViewProj[c] = input.cascadeViewProj[c];
    }
    constants.cascadeSplits = input.cascadeSplits;
    constants.cascadeTexelSizes = input.cascadeTexelSizes;
    constants.cascadeInvSizes = input.cascadeInvSizes;
    constants.farShadowParams = input.farShadowParams;
    constants.lightDirAndBias = {input.toLightDir.x, input.toLightDir.y, input.toLightDir.z, 0.0007f};
    constants.screenParams = {
        static_cast<float>(targetSize_.width),
        static_cast<float>(targetSize_.height),
        1.0f / static_cast<float>(targetSize_.width),
        1.0f / static_cast<float>(targetSize_.height),
    };
    constants.projParams = {
        1.0f / std::max(input.proj.cols[0].x, 1e-5f),
        1.0f / std::max(input.proj.cols[1].y, 1e-5f),
        input.proj.cols[2].z,
        input.proj.cols[3].z,
    };
    constants.temporalParams = {jitterX, jitterY, blendAlpha, historyValid ? 1.0f : 0.0f};
    constants.cameraPosAndNormal = {input.cameraPos.x, input.cameraPos.y, input.cameraPos.z, 0.020f};

    constants_.Write(frameSlot, constants);

    const auto& core = gpu_.Core();
    const nri::Viewport vp{
        .width = static_cast<float>(targetSize_.width),
        .height = static_cast<float>(targetSize_.height),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(targetSize_.width),
        .height = static_cast<nri::Dim_t>(targetSize_.height),
    };

    // Pass 1: Raw temporally jittered shadow visibility -> rawTexture_ (RG16F: shadow, linearZ).
    {
        const nri::TextureBarrierDesc toRawColor{
            .texture = rawTexture_.Get(),
            .before = rawReady_
                ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                      nri::StageBits::FRAGMENT_SHADER}
                : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toRawColor, .textureNum = 1});

        nri::AttachmentDesc color{};
        color.descriptor = rawRtv_.Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});
        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *rawLayout_);
        core.CmdSetPipeline(commands, singleSampleDepth ? *rawSinglePipeline_ : *rawMsaaPipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = rawSets_[frameSlot]});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);
        rawReady_ = true;
    }

    // Pass 2: Temporal reprojection + 3x3 variance clamping -> historyTextures_[frameSlot].
    {
        nri::TextureBarrierDesc barriers[3]{};
        std::uint32_t barrierCount = 0;
        barriers[barrierCount++] = {
            .texture = rawTexture_.Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        barriers[barrierCount++] = {
            .texture = historyTextures_[frameSlot].Get(),
            .before = historyReady_[frameSlot]
                ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                      nri::StageBits::FRAGMENT_SHADER}
                : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        if (!historyReady_[prevSlot]) {
            barriers[barrierCount++] = {
                .texture = historyTextures_[prevSlot].Get(),
                .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            historyReady_[prevSlot] = true;
        }
        core.CmdBarrier(commands, {.textures = barriers, .textureNum = barrierCount});

        nri::AttachmentDesc color{};
        color.descriptor = historyRtvs_[frameSlot].Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});
        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *resolveLayout_);
        core.CmdSetPipeline(commands, *resolvePipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = resolveSets_[frameSlot]});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);

        const nri::TextureBarrierDesc toShader{
            .texture = historyTextures_[frameSlot].Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toShader, .textureNum = 1});
        historyReady_[frameSlot] = true;
    }

    prevView_ = input.view;
    prevViewProj_ = input.viewProj;
    prevCameraPos_ = input.cameraPos;
    hasPrevFrame_ = true;
    if (IsSimulationClockActive()) {
        const std::uint64_t simFrame = SimulationFrameCounter();
        if (simFrame != lastSimFrame_) {
            lastSimFrame_ = simFrame;
            ++frameCounter_;
        }
    } else {
        ++frameCounter_;
    }
}

} // namespace gck::detail3d
