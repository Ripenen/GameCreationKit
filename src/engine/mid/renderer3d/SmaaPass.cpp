#include "mid/renderer3d/SmaaPass.hpp"

#include <AreaTex.h>
#include <SearchTex.h>
#include <SmaaBlendWeightPS.hpp>
#include <SmaaBlendWeightVS.hpp>
#include <SmaaEdgePS.hpp>
#include <SmaaEdgeVS.hpp>
#include <SmaaNeighborhoodPS.hpp>
#include <SmaaNeighborhoodVS.hpp>

#include <array>

namespace gck::detail3d {
namespace {

Vec4 MakeRtMetrics(WindowSize size) noexcept {
    const float w = static_cast<float>(size.width);
    const float h = static_cast<float>(size.height);
    return {1.0f / w, 1.0f / h, w, h};
}

} // namespace

SmaaPass::SmaaPass(GpuContext& gpu, nri::DescriptorPool* sharedPool) : gpu_(gpu) {
    CreateStaticResources(sharedPool);
}

void SmaaPass::CreateStaticResources(nri::DescriptorPool* sharedPool) {
    const auto& core = gpu_.Core();

    nri::RootSamplerDesc samplers[2]{};
    // s0: LinearSampler (b0 space1 root constant rtMetrics shares root space 1)
    samplers[0].registerIndex = 0;
    samplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    samplers[0].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::NEAREST};
    samplers[0].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    samplers[0].desc.mipMax = 16.0f;

    // s1: PointSampler
    samplers[1].registerIndex = 1;
    samplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    samplers[1].desc.filters = {nri::Filter::NEAREST, nri::Filter::NEAREST, nri::Filter::NEAREST};
    samplers[1].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    samplers[1].desc.mipMax = 16.0f;

    const nri::RootConstantDesc rootMetrics{
        0, sizeof(Vec4), nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER};
    const nri::DescriptorRangeDesc texRange{0, 3, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER};
    const nri::DescriptorSetDesc setDesc{0, &texRange, 1};
    const nri::PipelineLayoutDesc layoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &rootMetrics,
        .rootConstantNum = 1,
        .rootSamplers = samplers,
        .rootSamplerNum = 2,
        .descriptorSets = &setDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, smaaLayout_.Out(core)),
        "Create SMAA pipeline layout");

    CheckNri(core.AllocateDescriptorSets(*sharedPool, *smaaLayout_, 0, edgeSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate SMAA edge descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*sharedPool, *smaaLayout_, 0, blendWeightSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate SMAA blend weight descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*sharedPool, *smaaLayout_, 0, neighborhoodSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate SMAA neighborhood descriptor sets");

    // Precomputed AreaTex (160x560 RG8_UNORM) and SearchTex (64x16 R8_UNORM) from iryoku/smaa.
    nri::TextureDesc areaDesc{};
    areaDesc.type = nri::TextureType::TEXTURE_2D;
    areaDesc.usage = nri::TextureUsageBits::SHADER_RESOURCE;
    areaDesc.format = nri::Format::RG8_UNORM;
    areaDesc.width = AREATEX_WIDTH;
    areaDesc.height = AREATEX_HEIGHT;
    areaDesc.mipNum = 1;
    areaDesc.layerNum = 1;
    areaDesc.sampleNum = 1;
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, areaDesc,
        areaTexture_.Out(core)), "Create SMAA AreaTex");
    CheckNri(core.CreateTextureView({
        .texture = areaTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, areaSrv_.Out(core)), "Create SMAA AreaTex SRV");

    nri::TextureDesc searchDesc{};
    searchDesc.type = nri::TextureType::TEXTURE_2D;
    searchDesc.usage = nri::TextureUsageBits::SHADER_RESOURCE;
    searchDesc.format = nri::Format::R8_UNORM;
    searchDesc.width = SEARCHTEX_WIDTH;
    searchDesc.height = SEARCHTEX_HEIGHT;
    searchDesc.mipNum = 1;
    searchDesc.layerNum = 1;
    searchDesc.sampleNum = 1;
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, searchDesc,
        searchTexture_.Out(core)), "Create SMAA SearchTex");
    CheckNri(core.CreateTextureView({
        .texture = searchTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, searchSrv_.Out(core)), "Create SMAA SearchTex SRV");

    const std::array<TextureUploadSlice, 2> lutUploads{{
        {
            .dst = areaTexture_.Get(),
            .data = areaTexBytes,
            .rowPitch = AREATEX_PITCH,
            .width = AREATEX_WIDTH,
            .height = AREATEX_HEIGHT,
        },
        {
            .dst = searchTexture_.Get(),
            .data = searchTexBytes,
            .rowPitch = SEARCHTEX_PITCH,
            .width = SEARCHTEX_WIDTH,
            .height = SEARCHTEX_HEIGHT,
        },
    }};
    gpu_.UploadResources(lutUploads, {});

    const auto makeOffscreenPipeline = [&](const void* vsCode, std::uint64_t vsSize, const void* psCode,
        std::uint64_t psSize, nri::Format format, const char* label, NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, vsCode, vsSize},
            {nri::StageBits::FRAGMENT_SHADER, psCode, psSize},
        };
        const nri::ColorAttachmentDesc color{
            .format = format,
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = false,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = smaaLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &color, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };

    makeOffscreenPipeline(SmaaEdgeVS, sizeof(SmaaEdgeVS), SmaaEdgePS, sizeof(SmaaEdgePS),
        EdgesFormat, "Create SMAA edge detection pipeline", edgePipeline_);
    makeOffscreenPipeline(SmaaBlendWeightVS, sizeof(SmaaBlendWeightVS), SmaaBlendWeightPS, sizeof(SmaaBlendWeightPS),
        BlendFormat, "Create SMAA blending weight pipeline", blendWeightPipeline_);
}

void SmaaPass::EnsureViewportTargets(std::uint32_t frameSlot, WindowSize size, nri::Descriptor* ldrSrv) {
    const bool sizeChanged = (size != targetSize_) || !edgesTexture_ || !blendTexture_;
    const bool srvChanged = (ldrSrv != boundLdrSrv_);
    if (sizeChanged || srvChanged) {
        setsDirty_.fill(true);
    }

    if (sizeChanged) {
        DeferDestroyViewportTargets();

        const auto& core = gpu_.Core();
        const auto w = static_cast<nri::Dim_t>(size.width);
        const auto h = static_cast<nri::Dim_t>(size.height);

        nri::TextureDesc edgesDesc{};
        edgesDesc.type = nri::TextureType::TEXTURE_2D;
        edgesDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
        edgesDesc.format = EdgesFormat;
        edgesDesc.width = w;
        edgesDesc.height = h;
        edgesDesc.mipNum = 1;
        edgesDesc.layerNum = 1;
        edgesDesc.sampleNum = 1;
        edgesDesc.optimizedClearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, edgesDesc,
            edgesTexture_.Out(core)), "Create SMAA edges texture");
        CheckNri(core.CreateTextureView({.texture = edgesTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
            edgesRtv_.Out(core)), "Create SMAA edges RTV");
        CheckNri(core.CreateTextureView({
            .texture = edgesTexture_.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, edgesSrv_.Out(core)), "Create SMAA edges SRV");

        nri::TextureDesc blendDesc = edgesDesc;
        blendDesc.format = BlendFormat;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, blendDesc,
            blendTexture_.Out(core)), "Create SMAA blend weight texture");
        CheckNri(core.CreateTextureView({.texture = blendTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
            blendRtv_.Out(core)), "Create SMAA blend weight RTV");
        CheckNri(core.CreateTextureView({
            .texture = blendTexture_.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, blendSrv_.Out(core)), "Create SMAA blend weight SRV");

        targetSize_ = size;
        edgesReady_ = false;
        blendReady_ = false;
    }

    boundLdrSrv_ = ldrSrv;
    if (!setsDirty_[frameSlot] || !ldrSrv || !edgesSrv_ || !blendSrv_) {
        return;
    }

    const nri::Descriptor* edgeTextures[3] = {ldrSrv, areaSrv_.Get(), searchSrv_.Get()};
    const nri::Descriptor* weightTextures[3] = {edgesSrv_.Get(), areaSrv_.Get(), searchSrv_.Get()};
    const nri::Descriptor* neighborTextures[3] = {ldrSrv, blendSrv_.Get(), searchSrv_.Get()};
    const nri::UpdateDescriptorRangeDesc updates[] = {
        {.descriptorSet = edgeSets_[frameSlot], .rangeIndex = 0, .descriptors = edgeTextures, .descriptorNum = 3},
        {.descriptorSet = blendWeightSets_[frameSlot], .rangeIndex = 0, .descriptors = weightTextures, .descriptorNum = 3},
        {.descriptorSet = neighborhoodSets_[frameSlot], .rangeIndex = 0, .descriptors = neighborTextures, .descriptorNum = 3},
    };
    gpu_.Core().UpdateDescriptorRanges(updates, 3);
    setsDirty_[frameSlot] = false;
}

void SmaaPass::DeferDestroyViewportTargets() noexcept {
    if (blendSrv_) gpu_.DeferRelease(std::move(blendSrv_));
    if (blendRtv_) gpu_.DeferRelease(std::move(blendRtv_));
    if (blendTexture_) gpu_.DeferRelease(std::move(blendTexture_));
    if (edgesSrv_) gpu_.DeferRelease(std::move(edgesSrv_));
    if (edgesRtv_) gpu_.DeferRelease(std::move(edgesRtv_));
    if (edgesTexture_) gpu_.DeferRelease(std::move(edgesTexture_));
    targetSize_ = {};
    boundLdrSrv_ = nullptr;
    setsDirty_.fill(true);
    edgesReady_ = false;
    blendReady_ = false;
}

void SmaaPass::CreateNeighborhoodPipeline(nri::Format colorFormat) {
    const auto& core = gpu_.Core();
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, SmaaNeighborhoodVS, sizeof(SmaaNeighborhoodVS)},
        {nri::StageBits::FRAGMENT_SHADER, SmaaNeighborhoodPS, sizeof(SmaaNeighborhoodPS)},
    };
    const nri::ColorAttachmentDesc color{
        .format = colorFormat,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = smaaLayout_.Get(),
        .vertexInput = nullptr,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
        .outputMerger = {.colors = &color, .colorNum = 1},
        .shaders = shaders,
        .shaderNum = 2,
    };
    NriPipeline replacement;
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, replacement.Out(core)),
        "Create SMAA neighborhood blending pipeline");
    if (neighborhoodPipeline_) {
        gpu_.DeferRelease(std::move(neighborhoodPipeline_));
    }
    neighborhoodPipeline_ = std::move(replacement);
    neighborhoodFormat_ = colorFormat;
}

void SmaaPass::Warmup(WindowSize size, nri::Descriptor* ldrSrv, nri::Format colorFormat) {
    if (size.width > 0 && size.height > 0 && ldrSrv) {
        EnsureViewportTargets(gpu_.FrameSlot(), size, ldrSrv);
    }
    if (colorFormat != nri::Format::UNKNOWN && colorFormat != neighborhoodFormat_) {
        CreateNeighborhoodPipeline(colorFormat);
    }
}

void SmaaPass::ExecuteOffscreen(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize size,
    nri::Descriptor* ldrSrv) {
    EnsureViewportTargets(frameSlot, size, ldrSrv);

    const auto& core = gpu_.Core();
    const Vec4 rtMetrics = MakeRtMetrics(size);
    const nri::Viewport vp{
        .width = static_cast<float>(size.width),
        .height = static_cast<float>(size.height),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(size.width),
        .height = static_cast<nri::Dim_t>(size.height),
    };

    // Pass 1: Color Edge Detection (ldrTexture_ -> edgesTexture_)
    {
        const nri::TextureBarrierDesc toEdgesColor{
            .texture = edgesTexture_.Get(),
            .before = edgesReady_
                ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                      nri::StageBits::FRAGMENT_SHADER}
                : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toEdgesColor, .textureNum = 1});

        nri::AttachmentDesc color{};
        color.descriptor = edgesRtv_.Get();
        color.loadOp = nri::LoadOp::CLEAR;
        color.storeOp = nri::StoreOp::STORE;
        color.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *smaaLayout_);
        core.CmdSetPipeline(commands, *edgePipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = edgeSets_[frameSlot]});
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rtMetrics, .size = sizeof(rtMetrics)});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);
    }

    // Pass 2: Blending Weight Calculation (edgesTexture_ + AreaTex + SearchTex -> blendTexture_)
    {
        const nri::TextureBarrierDesc pass2Barriers[] = {
            {
                .texture = edgesTexture_.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            },
            {
                .texture = blendTexture_.Get(),
                .before = blendReady_
                    ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                          nri::StageBits::FRAGMENT_SHADER}
                    : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            },
        };
        core.CmdBarrier(commands, {.textures = pass2Barriers, .textureNum = 2});
        edgesReady_ = true;

        nri::AttachmentDesc color{};
        color.descriptor = blendRtv_.Get();
        color.loadOp = nri::LoadOp::CLEAR;
        color.storeOp = nri::StoreOp::STORE;
        color.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);
        core.CmdSetPipeline(commands, *blendWeightPipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = blendWeightSets_[frameSlot]});
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rtMetrics, .size = sizeof(rtMetrics)});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);

        const nri::TextureBarrierDesc toBlendShader{
            .texture = blendTexture_.Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toBlendShader, .textureNum = 1});
        blendReady_ = true;
    }
}

void SmaaPass::DrawNeighborhood(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat) {
    if (!neighborhoodSets_[frameSlot] || targetSize_.width == 0 || targetSize_.height == 0) {
        return;
    }
    if (colorFormat != neighborhoodFormat_) {
        CreateNeighborhoodPipeline(colorFormat);
    }

    const auto& core = gpu_.Core();
    const Vec4 rtMetrics = MakeRtMetrics(targetSize_);
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *smaaLayout_);
    core.CmdSetPipeline(commands, *neighborhoodPipeline_);
    core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = neighborhoodSets_[frameSlot]});
    core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rtMetrics, .size = sizeof(rtMetrics)});
    core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
}

} // namespace gck::detail3d
