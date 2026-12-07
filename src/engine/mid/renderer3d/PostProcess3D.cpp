#include "mid/renderer3d/PostProcess3D.hpp"

#include <BloomDownsamplePS.hpp>
#include <BloomPrefilterPS.hpp>
#include <BloomUpsamplePS.hpp>
#include <CompositeMsaaPS.hpp>
#include <CompositeResolvedPS.hpp>
#include <CompositeSinglePS.hpp>
#include <CompositeSingleResolvedPS.hpp>
#include <FullscreenVS.hpp>
#include <FxaaPS.hpp>
#include <HdrResolvePS.hpp>
#include <SsaoBlurPS.hpp>
#include <SsaoBlurSinglePS.hpp>
#include <SsaoPS.hpp>
#include <SsaoSinglePS.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace gck::detail3d {

PostProcess3D::PostProcess3D(GpuContext& gpu) : gpu_(gpu) {
    const auto& core = gpu_.Core();

    // Shared linear clamp sampler for SSAO, Bloom, and Composite.
    nri::RootSamplerDesc linearClampSampler{};
    linearClampSampler.registerIndex = 0;
    linearClampSampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;
    linearClampSampler.desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::NEAREST};
    linearClampSampler.desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    linearClampSampler.desc.mipMax = 16.0f;
    const nri::RootConstantDesc postRootConst{0, sizeof(Vec4), nri::StageBits::FRAGMENT_SHADER};

    // SSAO + Bilateral Blur layout: b0 CBV + t0..t1 (depthMsaa, ssaoInput) + float4 root constant.
    const nri::DescriptorRangeDesc ssaoRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER},
        {0, 2, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorSetDesc ssaoSetDesc{0, ssaoRanges, 2};
    const nri::PipelineLayoutDesc ssaoLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &postRootConst,
        .rootConstantNum = 1,
        .rootSamplers = &linearClampSampler,
        .rootSamplerNum = 1,
        .descriptorSets = &ssaoSetDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), ssaoLayoutDesc, ssaoLayout_.Out(core)),
        "Create SSAO pipeline layout");

    const nri::DescriptorRangeDesc bloomRange{0, 1, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER};
    const nri::DescriptorSetDesc bloomSetDesc{0, &bloomRange, 1};
    const nri::PipelineLayoutDesc bloomLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &postRootConst,
        .rootConstantNum = 1,
        .rootSamplers = &linearClampSampler,
        .rootSamplerNum = 1,
        .descriptorSets = &bloomSetDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), bloomLayoutDesc, bloomLayout_.Out(core)),
        "Create bloom pipeline layout");

    const nri::DescriptorRangeDesc compositeRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER},
        {0, 4, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorSetDesc compositeSetDesc{0, compositeRanges, 2};
    const nri::PipelineLayoutDesc compositeLayoutDesc{
        .rootRegisterSpace = 1,
        .rootSamplers = &linearClampSampler,
        .rootSamplerNum = 1,
        .descriptorSets = &compositeSetDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), compositeLayoutDesc, compositeLayout_.Out(core)),
        "Create composite pipeline layout");

    constexpr std::uint32_t ssaoSetCount = GpuContext::FramesInFlight * 3;
    constexpr std::uint32_t compositeSetCount = GpuContext::FramesInFlight;
    constexpr std::uint32_t postSetCount = BloomMipCount + (BloomMipCount - 1) + compositeSetCount + 2;
    constexpr std::uint32_t postTexCount = BloomMipCount + (BloomMipCount - 1) + compositeSetCount * 4 + 2;
    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = ssaoSetCount + postSetCount,
        .constantBufferMaxNum = ssaoSetCount + compositeSetCount,
        .textureMaxNum = ssaoSetCount * 2 + postTexCount,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)),
        "Create post-process descriptor pool");

    CheckNri(core.AllocateDescriptorSets(*pool_, *ssaoLayout_, 0, ssaoSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate SSAO descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *ssaoLayout_, 0, ssaoBlurHSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate SSAO horizontal blur descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *ssaoLayout_, 0, ssaoBlurVSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate SSAO vertical blur descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bloomLayout_, 0, bloomDownsampleSets_.data(), BloomMipCount, 0),
        "Allocate bloom downsample descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bloomLayout_, 0, bloomUpsampleSets_.data(), BloomMipCount - 1, 0),
        "Allocate bloom upsample descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *compositeLayout_, 0, compositeSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate composite descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bloomLayout_, 0, &hdrResolveSet_, 1, 0),
        "Allocate HDR resolve descriptor set");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bloomLayout_, 0, &fxaaSet_, 1, 0),
        "Allocate FXAA descriptor set");

    // Persistently mapped SSAO constant buffer
    const auto cbAlign =
        std::max<std::uint64_t>(256, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.constantBufferOffset);
    ssaoConstantStride_ = AlignUp(sizeof(GpuSsaoConstants), cbAlign);
    const std::uint64_t totalSsaoCbBytes = ssaoConstantStride_ * GpuContext::FramesInFlight;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = totalSsaoCbBytes, .usage = nri::BufferUsageBits::CONSTANT}, ssaoConstantBuffer_.Out(core)),
        "Create SSAO constant buffer");
    ssaoConstantMapped_ = static_cast<std::uint8_t*>(core.MapBuffer(*ssaoConstantBuffer_, 0, totalSsaoCbBytes));
    if (!ssaoConstantMapped_) {
        throw std::runtime_error("Could not persistently map SSAO constant buffer");
    }
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateBufferView({
            .buffer = ssaoConstantBuffer_.Get(),
            .type = nri::BufferView::CONSTANT_BUFFER,
            .offset = ssaoConstantStride_ * i,
            .size = ssaoConstantStride_,
        }, ssaoConstantViews_[i].Out(core)), "Create SSAO constant buffer view");
    }

    // Persistently mapped Composite constant buffer
    compositeConstantStride_ = AlignUp(sizeof(GpuPostCompositeConstants), cbAlign);
    const std::uint64_t totalCompositeCbBytes = compositeConstantStride_ * GpuContext::FramesInFlight;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = totalCompositeCbBytes, .usage = nri::BufferUsageBits::CONSTANT},
        compositeConstantBuffer_.Out(core)), "Create composite constant buffer");
    compositeConstantMapped_ = static_cast<std::uint8_t*>(
        core.MapBuffer(*compositeConstantBuffer_, 0, totalCompositeCbBytes));
    if (!compositeConstantMapped_) {
        throw std::runtime_error("Could not persistently map composite constant buffer");
    }
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateBufferView({
            .buffer = compositeConstantBuffer_.Get(),
            .type = nri::BufferView::CONSTANT_BUFFER,
            .offset = compositeConstantStride_ * i,
            .size = compositeConstantStride_,
        }, compositeConstantViews_[i].Out(core)), "Create composite constant buffer view");
    }

    // SSAO & Bilateral Blur pipelines
    const auto makeSsaoPipeline = [&](const void* psBytecode, std::uint64_t psSize, const char* label,
        NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
            {nri::StageBits::FRAGMENT_SHADER, psBytecode, psSize},
        };
        const nri::ColorAttachmentDesc color{
            .format = nri::Format::R8_UNORM,
            .colorWriteMask = nri::ColorWriteBits::R,
            .blendEnabled = false,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = ssaoLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &color, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };
    makeSsaoPipeline(SsaoPS, sizeof(SsaoPS), "Create SSAO pipeline", ssaoPipeline_);
    makeSsaoPipeline(SsaoBlurPS, sizeof(SsaoBlurPS), "Create SSAO bilateral blur pipeline", ssaoBlurPipeline_);
    makeSsaoPipeline(SsaoSinglePS, sizeof(SsaoSinglePS), "Create SSAO single-sample pipeline", ssaoSinglePipeline_);
    makeSsaoPipeline(SsaoBlurSinglePS, sizeof(SsaoBlurSinglePS), "Create SSAO single-sample bilateral blur pipeline",
        ssaoBlurSinglePipeline_);

    // Bloom pipelines
    const auto makeBloomPipeline = [&](const void* psBytecode, std::uint64_t psSize, bool additive,
        const char* label, NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
            {nri::StageBits::FRAGMENT_SHADER, psBytecode, psSize},
        };
        const nri::ColorAttachmentDesc color{
            .format = HdrFormat,
            .colorBlend = {nri::BlendFactor::ONE, nri::BlendFactor::ONE, nri::BlendOp::ADD},
            .alphaBlend = {nri::BlendFactor::ONE, nri::BlendFactor::ONE, nri::BlendOp::ADD},
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = additive,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = bloomLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &color, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };
    makeBloomPipeline(HdrResolvePS, sizeof(HdrResolvePS), false, "Create HDR MSAA shader resolve pipeline",
        hdrResolvePipeline_);
    makeBloomPipeline(BloomPrefilterPS, sizeof(BloomPrefilterPS), false, "Create bloom prefilter pipeline",
        bloomPrefilterPipeline_);
    makeBloomPipeline(BloomDownsamplePS, sizeof(BloomDownsamplePS), false, "Create bloom downsample pipeline",
        bloomDownsamplePipeline_);
    makeBloomPipeline(BloomUpsamplePS, sizeof(BloomUpsamplePS), true, "Create bloom upsample pipeline",
        bloomUpsamplePipeline_);

    // Standard HDR -> LDR sRGB+Luma composite pipelines (resolved + direct 4x MSAA without Bloom)
    const auto makeCompositePipeline = [&](const void* psCode, std::uint64_t psSize, const char* label,
        NriPipeline& out) {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
            {nri::StageBits::FRAGMENT_SHADER, psCode, psSize},
        };
        const nri::ColorAttachmentDesc color{
            .format = LdrFormat,
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = false,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = compositeLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .outputMerger = {.colors = &color, .colorNum = 1},
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };
    makeCompositePipeline(CompositeResolvedPS, sizeof(CompositeResolvedPS),
        "Create HDR resolved composite pipeline", compositeResolvedPipeline_);
    makeCompositePipeline(CompositeMsaaPS, sizeof(CompositeMsaaPS),
        "Create HDR direct MSAA composite pipeline", compositeMsaaPipeline_);
    makeCompositePipeline(CompositeSingleResolvedPS, sizeof(CompositeSingleResolvedPS),
        "Create HDR single-sample bloom composite pipeline", compositeSingleResolvedPipeline_);
    makeCompositePipeline(CompositeSinglePS, sizeof(CompositeSinglePS),
        "Create HDR single-sample direct composite pipeline", compositeSinglePipeline_);

    stylizedPass_ = std::make_unique<StylizedPostPass>(gpu_, *compositeLayout_);
}

bool PostProcess3D::SetMsaaSamples(std::uint8_t samples) {
    const std::uint8_t sanitized = (samples <= 1) ? 1u : ((samples <= 2) ? 2u : ((samples <= 4) ? 4u : 8u));
    if (sanitized == msaaSamples_) {
        return false;
    }
    gpu_.WaitIdle();
    DestroyTargets();
    msaaSamples_ = sanitized;
    stylizedPass_->SetMsaaSamples(sanitized);
    return true;
}

PostProcess3D::~PostProcess3D() {
    if (compositeConstantMapped_ && compositeConstantBuffer_) {
        gpu_.Core().UnmapBuffer(*compositeConstantBuffer_);
        compositeConstantMapped_ = nullptr;
    }
    if (ssaoConstantMapped_ && ssaoConstantBuffer_) {
        gpu_.Core().UnmapBuffer(*ssaoConstantBuffer_);
        ssaoConstantMapped_ = nullptr;
    }
}

bool PostProcess3D::EnsureTargets(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv) {
    if (viewport == offscreenSize_ && hdrMsaaTexture_) {
        return false;
    }

    if (hdrMsaaTexture_) {
        gpu_.WaitIdle();
        DestroyTargets();
    }

    const auto& core = gpu_.Core();
    const auto w = static_cast<nri::Dim_t>(viewport.width);
    const auto h = static_cast<nri::Dim_t>(viewport.height);

    nri::TextureDesc hdrMsaaDesc{};
    hdrMsaaDesc.type = nri::TextureType::TEXTURE_2D;
    hdrMsaaDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    hdrMsaaDesc.format = HdrFormat;
    hdrMsaaDesc.width = w;
    hdrMsaaDesc.height = h;
    hdrMsaaDesc.mipNum = 1;
    hdrMsaaDesc.layerNum = 1;
    hdrMsaaDesc.sampleNum = msaaSamples_;
    hdrMsaaDesc.optimizedClearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, hdrMsaaDesc,
        hdrMsaaTexture_.Out(core)), "Create HDR MSAA color texture");
    CheckNri(core.CreateTextureView({.texture = hdrMsaaTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        hdrMsaaRtv_.Out(core)), "Create HDR MSAA RTV");
    CheckNri(core.CreateTextureView({
        .texture = hdrMsaaTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, hdrMsaaSrv_.Out(core)), "Create HDR MSAA SRV");

    nri::TextureDesc depthMsaaDesc{};
    depthMsaaDesc.type = nri::TextureType::TEXTURE_2D;
    depthMsaaDesc.usage = nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    depthMsaaDesc.format = GpuContext::DepthFormat;
    depthMsaaDesc.width = w;
    depthMsaaDesc.height = h;
    depthMsaaDesc.mipNum = 1;
    depthMsaaDesc.layerNum = 1;
    depthMsaaDesc.sampleNum = msaaSamples_;
    depthMsaaDesc.optimizedClearValue.depthStencil.depth = 1.0f;
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, depthMsaaDesc,
        hdrDepthMsaaTexture_.Out(core)), "Create HDR MSAA depth texture");
    CheckNri(core.CreateTextureView({
        .texture = hdrDepthMsaaTexture_.Get(),
        .type = nri::TextureView::DEPTH_STENCIL_ATTACHMENT,
        .planes = nri::PlaneBits::DEPTH,
    }, hdrDepthMsaaDsv_.Out(core)), "Create HDR MSAA DSV");
    CheckNri(core.CreateTextureView({
        .texture = hdrDepthMsaaTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::DEPTH,
    }, hdrDepthMsaaSrv_.Out(core)), "Create HDR MSAA depth SRV");

    if (msaaSamples_ > 1) {
        nri::TextureDesc hdrResolvedDesc{};
        hdrResolvedDesc.type = nri::TextureType::TEXTURE_2D;
        hdrResolvedDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
        hdrResolvedDesc.format = HdrFormat;
        hdrResolvedDesc.width = w;
        hdrResolvedDesc.height = h;
        hdrResolvedDesc.mipNum = 1;
        hdrResolvedDesc.layerNum = 1;
        hdrResolvedDesc.sampleNum = 1;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, hdrResolvedDesc,
            hdrResolvedTexture_.Out(core)), "Create resolved HDR texture");
        CheckNri(core.CreateTextureView({.texture = hdrResolvedTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
            hdrResolvedRtv_.Out(core)), "Create resolved HDR RTV");
        CheckNri(core.CreateTextureView({
            .texture = hdrResolvedTexture_.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, hdrResolvedSrv_.Out(core)), "Create resolved HDR SRV");
    }

    nri::TextureDesc ldrDesc{};
    ldrDesc.type = nri::TextureType::TEXTURE_2D;
    ldrDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    ldrDesc.format = LdrFormat;
    ldrDesc.width = w;
    ldrDesc.height = h;
    ldrDesc.mipNum = 1;
    ldrDesc.layerNum = 1;
    ldrDesc.sampleNum = 1;
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, ldrDesc,
        ldrTexture_.Out(core)), "Create LDR sRGB+Luma texture");
    CheckNri(core.CreateTextureView({.texture = ldrTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        ldrRtv_.Out(core)), "Create LDR sRGB+Luma RTV");
    CheckNri(core.CreateTextureView({
        .texture = ldrTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, ldrSrv_.Out(core)), "Create LDR sRGB+Luma SRV");

    // Half-resolution SSAO + Bilateral Blur ping-pong targets (R8_UNORM)
    ssaoWidth_ = std::max<std::uint32_t>(viewport.width / 2, 1);
    ssaoHeight_ = std::max<std::uint32_t>(viewport.height / 2, 1);
    nri::TextureDesc ssaoDesc{};
    ssaoDesc.type = nri::TextureType::TEXTURE_2D;
    ssaoDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    ssaoDesc.format = nri::Format::R8_UNORM;
    ssaoDesc.width = static_cast<nri::Dim_t>(ssaoWidth_);
    ssaoDesc.height = static_cast<nri::Dim_t>(ssaoHeight_);
    ssaoDesc.mipNum = 1;
    ssaoDesc.layerNum = 1;
    ssaoDesc.sampleNum = 1;
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, ssaoDesc,
        ssaoTexture_.Out(core)), "Create SSAO texture");
    CheckNri(core.CreateTextureView({.texture = ssaoTexture_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        ssaoRtv_.Out(core)), "Create SSAO RTV");
    CheckNri(core.CreateTextureView({
        .texture = ssaoTexture_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, ssaoSrv_.Out(core)), "Create SSAO SRV");

    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, ssaoDesc,
        ssaoBlurTemp_.Out(core)), "Create SSAO blur temp texture");
    CheckNri(core.CreateTextureView({.texture = ssaoBlurTemp_.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
        ssaoBlurTempRtv_.Out(core)), "Create SSAO blur temp RTV");
    CheckNri(core.CreateTextureView({
        .texture = ssaoBlurTemp_.Get(),
        .type = nri::TextureView::TEXTURE,
        .planes = nri::PlaneBits::COLOR,
    }, ssaoBlurTempSrv_.Out(core)), "Create SSAO blur temp SRV");

    // Bloom pyramid mip chain (1/2 .. 1/32 resolution)
    std::uint32_t mipW = viewport.width;
    std::uint32_t mipH = viewport.height;
    for (std::uint32_t i = 0; i < BloomMipCount; ++i) {
        mipW = std::max<std::uint32_t>(mipW / 2, 1);
        mipH = std::max<std::uint32_t>(mipH / 2, 1);
        BloomMip& mip = bloomMips_[i];
        mip.width = mipW;
        mip.height = mipH;

        nri::TextureDesc mipDesc{};
        mipDesc.type = nri::TextureType::TEXTURE_2D;
        mipDesc.usage = nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
        mipDesc.format = HdrFormat;
        mipDesc.width = static_cast<nri::Dim_t>(mipW);
        mipDesc.height = static_cast<nri::Dim_t>(mipH);
        mipDesc.mipNum = 1;
        mipDesc.layerNum = 1;
        mipDesc.sampleNum = 1;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, mipDesc,
            mip.texture.Out(core)), "Create bloom mip texture");
        CheckNri(core.CreateTextureView({.texture = mip.texture.Get(), .type = nri::TextureView::COLOR_ATTACHMENT},
            mip.rtv.Out(core)), "Create bloom mip RTV");
        CheckNri(core.CreateTextureView({
            .texture = mip.texture.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, mip.srv.Out(core)), "Create bloom mip SRV");
    }

    offscreenSize_ = viewport;
    depthReady_ = false;
    depthInShaderRead_ = false;
    hdrMsaaReady_ = false;
    hdrResolvedReady_ = false;
    ldrReady_ = false;
    ssaoReady_ = false;
    bloomReady_ = false;
    UpdateDescriptorSets(fallbackWhiteSrv);
    return true;
}

void PostProcess3D::EnsureStylizedNormalTarget() {
    if (offscreenSize_.width == 0 || offscreenSize_.height == 0) {
        return;
    }
    if (stylizedPass_->EnsureNormalTarget(offscreenSize_)) {
        UpdateCompositeNormalDescriptors();
    }
}

bool PostProcess3D::Warmup(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv, nri::Format swapChainFormat,
    const PostProcessSettings& postProcess, const StylizedPostEffects& stylized) {
    bool targetsRecreated = false;
    if (viewport.width > 0 && viewport.height > 0) {
        targetsRecreated = EnsureTargets(viewport, fallbackWhiteSrv);
        if (stylized.IsOutlineActive()) {
            EnsureStylizedNormalTarget();
        }
    }

    activeAaMode_ = postProcess.aaMode;
    if (activeAaMode_ == PostAaMode::Smaa) {
        if (!smaaPass_) {
            smaaPass_ = std::make_unique<SmaaPass>(gpu_);
        }
        smaaPass_->Warmup(offscreenSize_, ldrSrv_.Get(), swapChainFormat);
    }
    if (swapChainFormat != nri::Format::UNKNOWN && swapChainFormat != fxaaPipelineFormat_) {
        CreateFxaaPipeline(swapChainFormat);
    }
    return targetsRecreated;
}

void PostProcess3D::DestroyTargets() {
    stylizedPass_->DestroyTarget();
    if (smaaPass_) {
        smaaPass_->InvalidateLdrBinding();
    }
    for (BloomMip& mip : bloomMips_) {
        mip.srv.Reset();
        mip.rtv.Reset();
        mip.texture.Reset();
        mip.width = 0;
        mip.height = 0;
    }
    ssaoBlurTempSrv_.Reset();
    ssaoBlurTempRtv_.Reset();
    ssaoBlurTemp_.Reset();
    ssaoSrv_.Reset();
    ssaoRtv_.Reset();
    ssaoTexture_.Reset();
    ldrSrv_.Reset();
    ldrRtv_.Reset();
    ldrTexture_.Reset();
    hdrResolvedSrv_.Reset();
    hdrResolvedRtv_.Reset();
    hdrResolvedTexture_.Reset();
    hdrDepthMsaaSrv_.Reset();
    hdrDepthMsaaDsv_.Reset();
    hdrDepthMsaaTexture_.Reset();
    hdrMsaaSrv_.Reset();
    hdrMsaaRtv_.Reset();
    hdrMsaaTexture_.Reset();
    offscreenSize_ = {};
    ssaoWidth_ = 0;
    ssaoHeight_ = 0;
    depthReady_ = false;
    depthInShaderRead_ = false;
    hdrMsaaReady_ = false;
    hdrResolvedReady_ = false;
    ldrReady_ = false;
    ssaoReady_ = false;
    bloomReady_ = false;
}

void PostProcess3D::UpdateDescriptorSets(nri::Descriptor* fallbackWhiteSrv) {
    const auto& core = gpu_.Core();
    std::vector<nri::UpdateDescriptorRangeDesc> updates;
    updates.reserve(GpuContext::FramesInFlight * 8 + BloomMipCount + (BloomMipCount - 1) + 2);

    const nri::Descriptor* ssaoGenTex[2] = {hdrDepthMsaaSrv_.Get(), fallbackWhiteSrv};
    const nri::Descriptor* ssaoBlurHTex[2] = {hdrDepthMsaaSrv_.Get(), ssaoSrv_.Get()};
    const nri::Descriptor* ssaoBlurVTex[2] = {hdrDepthMsaaSrv_.Get(), ssaoBlurTempSrv_.Get()};
    std::array<const nri::Descriptor*, GpuContext::FramesInFlight> cbPtrs{};
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        cbPtrs[i] = ssaoConstantViews_[i].Get();
        updates.push_back({.descriptorSet = ssaoSets_[i], .rangeIndex = 0, .descriptors = &cbPtrs[i], .descriptorNum = 1});
        updates.push_back({.descriptorSet = ssaoSets_[i], .rangeIndex = 1, .descriptors = ssaoGenTex, .descriptorNum = 2});
        updates.push_back({.descriptorSet = ssaoBlurHSets_[i], .rangeIndex = 0, .descriptors = &cbPtrs[i], .descriptorNum = 1});
        updates.push_back({.descriptorSet = ssaoBlurHSets_[i], .rangeIndex = 1, .descriptors = ssaoBlurHTex, .descriptorNum = 2});
        updates.push_back({.descriptorSet = ssaoBlurVSets_[i], .rangeIndex = 0, .descriptors = &cbPtrs[i], .descriptorNum = 1});
        updates.push_back({.descriptorSet = ssaoBlurVSets_[i], .rangeIndex = 1, .descriptors = ssaoBlurVTex, .descriptorNum = 2});
    }

    const nri::Descriptor* resolvedPtr = (msaaSamples_ > 1) ? hdrResolvedSrv_.Get() : hdrMsaaSrv_.Get();
    std::array<const nri::Descriptor*, BloomMipCount> mipSrvs{};
    for (std::uint32_t i = 0; i < BloomMipCount; ++i) {
        mipSrvs[i] = bloomMips_[i].srv.Get();
    }

    updates.push_back({
        .descriptorSet = bloomDownsampleSets_[0],
        .rangeIndex = 0,
        .descriptors = &resolvedPtr,
        .descriptorNum = 1,
    });
    for (std::uint32_t i = 1; i < BloomMipCount; ++i) {
        updates.push_back({
            .descriptorSet = bloomDownsampleSets_[i],
            .rangeIndex = 0,
            .descriptors = &mipSrvs[i - 1],
            .descriptorNum = 1,
        });
    }
    for (std::uint32_t i = 0; i < BloomMipCount - 1; ++i) {
        updates.push_back({
            .descriptorSet = bloomUpsampleSets_[i],
            .rangeIndex = 0,
            .descriptors = &mipSrvs[i + 1],
            .descriptorNum = 1,
        });
    }

    const nri::Descriptor* hdrMsaaPtr = hdrMsaaSrv_.Get();
    const nri::Descriptor* normalSrvOrPlaceholder =
        stylizedPass_->HasTarget() ? stylizedPass_->NormalMsaaSrv() : hdrMsaaPtr;
    const nri::Descriptor* compositeTextures[4] = {
        resolvedPtr,
        mipSrvs[0],
        normalSrvOrPlaceholder,
        hdrMsaaPtr,
    };
    std::array<const nri::Descriptor*, GpuContext::FramesInFlight> compCbPtrs{};
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        compCbPtrs[i] = compositeConstantViews_[i].Get();
        updates.push_back({
            .descriptorSet = compositeSets_[i],
            .rangeIndex = 0,
            .descriptors = &compCbPtrs[i],
            .descriptorNum = 1,
        });
        updates.push_back({
            .descriptorSet = compositeSets_[i],
            .rangeIndex = 1,
            .descriptors = compositeTextures,
            .descriptorNum = 4,
        });
    }
    if (msaaSamples_ > 1) {
        updates.push_back({
            .descriptorSet = hdrResolveSet_,
            .rangeIndex = 0,
            .descriptors = &hdrMsaaPtr,
            .descriptorNum = 1,
        });
    }
    const nri::Descriptor* ldrPtr = ldrSrv_.Get();
    updates.push_back({
        .descriptorSet = fxaaSet_,
        .rangeIndex = 0,
        .descriptors = &ldrPtr,
        .descriptorNum = 1,
    });
    core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));
}

void PostProcess3D::UpdateCompositeNormalDescriptors() {
    const nri::Descriptor* normalPtr = stylizedPass_->NormalMsaaSrv();
    if (!normalPtr) {
        return;
    }
    std::array<nri::UpdateDescriptorRangeDesc, GpuContext::FramesInFlight> updates{};
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        updates[i] = {
            .descriptorSet = compositeSets_[i],
            .rangeIndex = 1,
            .baseDescriptor = 2,
            .descriptors = &normalPtr,
            .descriptorNum = 1,
        };
    }
    gpu_.Core().UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));
}

void PostProcess3D::CreateFxaaPipeline(nri::Format format) {
    const auto& core = gpu_.Core();
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)},
        {nri::StageBits::FRAGMENT_SHADER, FxaaPS, sizeof(FxaaPS)},
    };
    const nri::ColorAttachmentDesc color{
        .format = format,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = bloomLayout_.Get(),
        .vertexInput = nullptr,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
        .outputMerger = {.colors = &color, .colorNum = 1},
        .shaders = shaders,
        .shaderNum = 2,
    };

    NriPipeline replacement;
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, replacement.Out(core)),
        "Create FXAA presentation pipeline");
    if (fxaaPipeline_) {
        gpu_.WaitIdle();
    }
    fxaaPipeline_ = std::move(replacement);
    fxaaPipelineFormat_ = format;
}

void PostProcess3D::TransitionDepthForPrepass(nri::CommandBuffer& commands, bool writeNormals) {
    nri::TextureBarrierDesc barriers[2]{};
    barriers[0] = {
        .texture = hdrDepthMsaaTexture_.Get(),
        .before = !depthReady_
            ? nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE}
            : (depthInShaderRead_
                  ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                        nri::StageBits::FRAGMENT_SHADER}
                  : nri::AccessLayoutStage{nri::AccessBits::DEPTH_STENCIL_ATTACHMENT,
                        nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT}),
        .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::DEPTH,
    };
    std::uint32_t barrierCount = 1;
    if (writeNormals) {
        barriers[1] = stylizedPass_->MakePrepassBarrier();
        barrierCount = 2;
    }
    gpu_.Core().CmdBarrier(commands, {.textures = barriers, .textureNum = barrierCount});
    depthReady_ = true;
    depthInShaderRead_ = false;
}

void PostProcess3D::ExecuteSsao(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj,
    const Mat4& invProj, const SsaoSettings& ssao) {
    if (!ssao.enabled) {
        return;
    }

    const GpuSsaoConstants ssaoData{
        .proj = proj,
        .invProj = invProj,
        .screenParams = {
            static_cast<float>(offscreenSize_.width),
            static_cast<float>(offscreenSize_.height),
            static_cast<float>(ssaoWidth_),
            static_cast<float>(ssaoHeight_),
        },
        .ssaoParams = {
            ssao.radius,
            ssao.bias,
            ssao.intensity,
            1.0f,
        },
    };
    std::memcpy(ssaoConstantMapped_ + ssaoConstantStride_ * frameSlot, &ssaoData, sizeof(GpuSsaoConstants));

    const auto& core = gpu_.Core();
    const nri::TextureBarrierDesc preSsao[] = {
        {
            .texture = hdrDepthMsaaTexture_.Get(),
            .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
                nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        },
        {
            .texture = ssaoTexture_.Get(),
            .before = ssaoReady_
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
    core.CmdBarrier(commands, {.textures = preSsao, .textureNum = 2});
    depthInShaderRead_ = true;

    const nri::Viewport ssaoVp{
        .width = static_cast<float>(ssaoWidth_),
        .height = static_cast<float>(ssaoHeight_),
        .depthMax = 1.0f,
    };
    const nri::Rect ssaoScissor{
        .width = static_cast<nri::Dim_t>(ssaoWidth_),
        .height = static_cast<nri::Dim_t>(ssaoHeight_),
    };

    // 1. Raw half-res SSAO generation (full-screen overwrite -> DONT_CARE)
    {
        nri::AttachmentDesc color{};
        color.descriptor = ssaoRtv_.Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        core.CmdSetViewports(commands, &ssaoVp, 1);
        core.CmdSetScissors(commands, &ssaoScissor, 1);
        core.CmdSetDescriptorPool(commands, *pool_);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *ssaoLayout_);
        core.CmdSetPipeline(commands, msaaSamples_ == 1 ? *ssaoSinglePipeline_ : *ssaoPipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = ssaoSets_[frameSlot]});
        const Vec4 dummy{0.0f, 0.0f, 0.0f, 0.0f};
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &dummy, .size = sizeof(dummy)});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);
    }

    // 2. Horizontal Bilateral Blur (ssaoTexture_ -> ssaoBlurTemp_)
    {
        const nri::TextureBarrierDesc barriers[] = {
            {
                .texture = ssaoTexture_.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            },
            {
                .texture = ssaoBlurTemp_.Get(),
                .before = ssaoReady_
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
        core.CmdBarrier(commands, {.textures = barriers, .textureNum = 2});

        nri::AttachmentDesc color{};
        color.descriptor = ssaoBlurTempRtv_.Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        core.CmdSetViewports(commands, &ssaoVp, 1);
        core.CmdSetScissors(commands, &ssaoScissor, 1);
        core.CmdSetPipeline(commands, msaaSamples_ == 1 ? *ssaoBlurSinglePipeline_ : *ssaoBlurPipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = ssaoBlurHSets_[frameSlot]});
        const Vec4 blurH{
            1.0f / static_cast<float>(ssaoWidth_), 0.0f,
            static_cast<float>(offscreenSize_.width), static_cast<float>(offscreenSize_.height),
        };
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &blurH, .size = sizeof(blurH)});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);
    }

    // 3. Vertical Bilateral Blur (ssaoBlurTemp_ -> ssaoTexture_)
    {
        const nri::TextureBarrierDesc barriers[] = {
            {
                .texture = ssaoBlurTemp_.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            },
            {
                .texture = ssaoTexture_.Get(),
                .before = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            },
        };
        core.CmdBarrier(commands, {.textures = barriers, .textureNum = 2});

        nri::AttachmentDesc color{};
        color.descriptor = ssaoRtv_.Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        core.CmdSetViewports(commands, &ssaoVp, 1);
        core.CmdSetScissors(commands, &ssaoScissor, 1);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = ssaoBlurVSets_[frameSlot]});
        const Vec4 blurV{
            0.0f, 1.0f / static_cast<float>(ssaoHeight_),
            static_cast<float>(offscreenSize_.width), static_cast<float>(offscreenSize_.height),
        };
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &blurV, .size = sizeof(blurV)});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);

        // Leave ssaoTexture_ in SHADER_RESOURCE for the HDR PBR pass.
        const nri::TextureBarrierDesc ssaoToShader{
            .texture = ssaoTexture_.Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &ssaoToShader, .textureNum = 1});
    }

    ssaoReady_ = true;
}

void PostProcess3D::EnsureDepthInShaderRead(nri::CommandBuffer& commands) {
    if (depthInShaderRead_) {
        return;
    }
    const nri::TextureBarrierDesc depthToShader{
        .texture = hdrDepthMsaaTexture_.Get(),
        .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::DEPTH,
    };
    gpu_.Core().CmdBarrier(commands, {.textures = &depthToShader, .textureNum = 1});
    depthInShaderRead_ = true;
}

void PostProcess3D::TransitionForHdrPass(nri::CommandBuffer& commands) {
    const nri::TextureBarrierDesc preHdr[] = {
        {
            .texture = hdrDepthMsaaTexture_.Get(),
            .before = depthInShaderRead_
                ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                      nri::StageBits::FRAGMENT_SHADER}
                : nri::AccessLayoutStage{nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE,
                      nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
            .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
                nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        },
        {
            .texture = hdrMsaaTexture_.Get(),
            .before = hdrMsaaReady_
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
    gpu_.Core().CmdBarrier(commands, {.textures = preHdr, .textureNum = 2});
    depthInShaderRead_ = false;
}

void PostProcess3D::TransitionForViewmodelPrepass(nri::CommandBuffer& commands) {
    const nri::TextureBarrierDesc barrier{
        .texture = hdrDepthMsaaTexture_.Get(),
        .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::DEPTH,
    };
    gpu_.Core().CmdBarrier(commands, {.textures = &barrier, .textureNum = 1});
}

void PostProcess3D::TransitionForViewmodelHdr(nri::CommandBuffer& commands) {
    const nri::TextureBarrierDesc barrier{
        .texture = hdrDepthMsaaTexture_.Get(),
        .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .mipNum = 1,
        .layerNum = 1,
        .planes = nri::PlaneBits::DEPTH,
    };
    gpu_.Core().CmdBarrier(commands, {.textures = &barrier, .textureNum = 1});
}

void PostProcess3D::ExecuteResolveAndBloom(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj,
    const AtmosphereSettings& atmosphere, const PostProcessSettings& postProcess,
    const StylizedPostEffects& stylized, bool resolveOutlines) {
    const auto& core = gpu_.Core();
    const bool runBloom = postProcess.bloomIntensity > 0.0f;
    const bool singleSample = (msaaSamples_ == 1);
    const bool needResolvePass = runBloom && !singleSample;
    activeAaMode_ = postProcess.aaMode;

    const ToneMappingMode effectiveToneMapping =
        (stylized.enabled && stylized.useNeutralToneMapping) ? ToneMappingMode::Neutral : postProcess.toneMapping;

    GpuPostCompositeConstants compositeData{
        .toneParams = {
            postProcess.exposure,
            postProcess.bloomIntensity,
            postProcess.vignetteIntensity,
            effectiveToneMapping == ToneMappingMode::Neutral ? 1.0f : 0.0f,
        },
        .screenParams = {
            static_cast<float>(offscreenSize_.width),
            static_cast<float>(offscreenSize_.height),
            1.0f / static_cast<float>(offscreenSize_.width),
            1.0f / static_cast<float>(offscreenSize_.height),
        },
        .projParams = {
            1.0f / std::max(proj.cols[0].x, 1e-5f),
            1.0f / std::max(proj.cols[1].y, 1e-5f),
            proj.cols[2].z,
            proj.cols[3].z,
        },
        .fogParams = {
            atmosphere.fogStart,
            atmosphere.fogEnd,
            atmosphere.fogDensity,
            atmosphere.fogMaxOpacity,
        },
    };
    StylizedPostPass::FillOutlineConstants(stylized, resolveOutlines, compositeData);
    std::memcpy(compositeConstantMapped_ + compositeConstantStride_ * frameSlot, &compositeData,
        sizeof(GpuPostCompositeConstants));

    // 1. Transition HDR target (and stylized view-normal target if active) to SHADER_RESOURCE.
    //    When Bloom + MSAA are enabled, also prepare hdrResolvedTexture_ for Karis resolve.
    {
        nri::TextureBarrierDesc preBarriers[3]{};
        std::uint32_t barrierCount = 0;
        preBarriers[barrierCount++] = {
            .texture = hdrMsaaTexture_.Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        if (needResolvePass) {
            preBarriers[barrierCount++] = {
                .texture = hdrResolvedTexture_.Get(),
                .before = hdrResolvedReady_
                    ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                          nri::StageBits::FRAGMENT_SHADER}
                    : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
        }
        if (resolveOutlines) {
            preBarriers[barrierCount++] = stylizedPass_->MakeShaderReadBarrier(true);
        }
        core.CmdBarrier(commands, {.textures = preBarriers, .textureNum = barrierCount});
        hdrMsaaReady_ = true;
    }

    // 2. Karis HDR resolve (only when MSAA > 1) + 5-level Bloom pyramid (skipped when Bloom is disabled).
    if (runBloom) {
        if (needResolvePass) {
            nri::AttachmentDesc color{};
            color.descriptor = hdrResolvedRtv_.Get();
            color.loadOp = nri::LoadOp::LOAD;
            color.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

            const nri::Viewport vp{
                .width = static_cast<float>(offscreenSize_.width),
                .height = static_cast<float>(offscreenSize_.height),
                .depthMax = 1.0f,
            };
            const nri::Rect scissor{
                .width = static_cast<nri::Dim_t>(offscreenSize_.width),
                .height = static_cast<nri::Dim_t>(offscreenSize_.height),
            };
            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetDescriptorPool(commands, *pool_);
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *bloomLayout_);
            core.CmdSetPipeline(commands, *hdrResolvePipeline_);
            core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = hdrResolveSet_});
            const Vec4 dummy{0.0f, 0.0f, 0.0f, 0.0f};
            core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &dummy, .size = sizeof(dummy)});
            core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
            core.CmdEndRendering(commands);

            const nri::TextureBarrierDesc postResolve{
                .texture = hdrResolvedTexture_.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            core.CmdBarrier(commands, {.textures = &postResolve, .textureNum = 1});
            hdrResolvedReady_ = true;
        }

        core.CmdSetDescriptorPool(commands, *pool_);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *bloomLayout_);

        for (std::uint32_t i = 0; i < BloomMipCount; ++i) {
            const BloomMip& dst = bloomMips_[i];
            const std::uint32_t srcW = (i == 0) ? offscreenSize_.width : bloomMips_[i - 1].width;
            const std::uint32_t srcH = (i == 0) ? offscreenSize_.height : bloomMips_[i - 1].height;

            const nri::TextureBarrierDesc toColor{
                .texture = dst.texture.Get(),
                .before = bloomReady_
                    ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                          nri::StageBits::FRAGMENT_SHADER}
                    : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            core.CmdBarrier(commands, {.textures = &toColor, .textureNum = 1});

            nri::AttachmentDesc color{};
            color.descriptor = dst.rtv.Get();
            color.loadOp = nri::LoadOp::LOAD;
            color.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

            const nri::Viewport vp{
                .width = static_cast<float>(dst.width),
                .height = static_cast<float>(dst.height),
                .depthMax = 1.0f,
            };
            const nri::Rect scissor{
                .width = static_cast<nri::Dim_t>(dst.width),
                .height = static_cast<nri::Dim_t>(dst.height),
            };
            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetPipeline(commands, i == 0 ? *bloomPrefilterPipeline_ : *bloomDownsamplePipeline_);
            core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = bloomDownsampleSets_[i]});

            const Vec4 params{
                1.0f / static_cast<float>(srcW),
                1.0f / static_cast<float>(srcH),
                postProcess.bloomThreshold,
                postProcess.bloomSoftKnee,
            };
            core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &params, .size = sizeof(params)});
            core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
            core.CmdEndRendering(commands);

            const nri::TextureBarrierDesc toShader{
                .texture = dst.texture.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            core.CmdBarrier(commands, {.textures = &toShader, .textureNum = 1});
        }

        core.CmdSetPipeline(commands, *bloomUpsamplePipeline_);
        for (int i = static_cast<int>(BloomMipCount) - 2; i >= 0; --i) {
            const auto idx = static_cast<std::uint32_t>(i);
            const BloomMip& dst = bloomMips_[idx];
            const BloomMip& src = bloomMips_[idx + 1];

            const nri::TextureBarrierDesc toBlend{
                .texture = dst.texture.Get(),
                .before = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .after = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            core.CmdBarrier(commands, {.textures = &toBlend, .textureNum = 1});

            nri::AttachmentDesc color{};
            color.descriptor = dst.rtv.Get();
            color.loadOp = nri::LoadOp::LOAD;
            color.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

            const nri::Viewport vp{
                .width = static_cast<float>(dst.width),
                .height = static_cast<float>(dst.height),
                .depthMax = 1.0f,
            };
            const nri::Rect scissor{
                .width = static_cast<nri::Dim_t>(dst.width),
                .height = static_cast<nri::Dim_t>(dst.height),
            };
            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = bloomUpsampleSets_[idx]});

            const Vec4 params{
                1.0f / static_cast<float>(src.width),
                1.0f / static_cast<float>(src.height),
                1.0f,
                0.0f,
            };
            core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &params, .size = sizeof(params)});
            core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
            core.CmdEndRendering(commands);

            const nri::TextureBarrierDesc toShader{
                .texture = dst.texture.Get(),
                .before = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT,
                    nri::StageBits::COLOR_ATTACHMENT},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            };
            core.CmdBarrier(commands, {.textures = &toShader, .textureNum = 1});
        }

        bloomReady_ = true;
    }

    // 3. Offscreen Tone Mapping + optional Stylized 4x MSAA Sobel Outline -> LDR sRGB+Luma buffer.
    //    When Bloom is off, directly Karis-resolves hdrMsaaTexture_ inline without an intermediate pass.
    {
        const nri::TextureBarrierDesc toLdrColor{
            .texture = ldrTexture_.Get(),
            .before = ldrReady_
                ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                      nri::StageBits::FRAGMENT_SHADER}
                : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toLdrColor, .textureNum = 1});

        nri::AttachmentDesc color{};
        color.descriptor = ldrRtv_.Get();
        color.loadOp = nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, {.colors = &color, .colorNum = 1});

        const nri::Viewport vp{
            .width = static_cast<float>(offscreenSize_.width),
            .height = static_cast<float>(offscreenSize_.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(offscreenSize_.width),
            .height = static_cast<nri::Dim_t>(offscreenSize_.height),
        };
        const bool directMsaa = !runBloom;
        nri::Pipeline* activeComposite = resolveOutlines
            ? stylizedPass_->CompositePipeline(directMsaa, singleSample)
            : (singleSample
                  ? (directMsaa ? compositeSinglePipeline_.Get() : compositeSingleResolvedPipeline_.Get())
                  : (directMsaa ? compositeMsaaPipeline_.Get() : compositeResolvedPipeline_.Get()));

        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);
        core.CmdSetDescriptorPool(commands, *pool_);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *compositeLayout_);
        core.CmdSetPipeline(commands, *activeComposite);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = compositeSets_[frameSlot]});
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);

        const nri::TextureBarrierDesc toLdrShader{
            .texture = ldrTexture_.Get(),
            .before = {nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT,
                nri::StageBits::COLOR_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR,
        };
        core.CmdBarrier(commands, {.textures = &toLdrShader, .textureNum = 1});
        ldrReady_ = true;
    }

    // 4. Optional offscreen SMAA Edge Detection + Blending Weight passes.
    if (activeAaMode_ == PostAaMode::Smaa) {
        if (!smaaPass_) {
            smaaPass_ = std::make_unique<SmaaPass>(gpu_);
        }
        smaaPass_->ExecuteOffscreen(commands, offscreenSize_, ldrSrv_.Get());
    }
}

void PostProcess3D::DrawComposite(nri::CommandBuffer& commands, std::uint32_t /*frameSlot*/, nri::Format colorFormat) {
    if (activeAaMode_ == PostAaMode::Smaa && smaaPass_) {
        smaaPass_->DrawNeighborhood(commands, colorFormat);
        return;
    }

    if (colorFormat != fxaaPipelineFormat_) {
        CreateFxaaPipeline(colorFormat);
    }

    float aaParam = 0.0f;
    if (activeAaMode_ == PostAaMode::Fxaa) {
        aaParam = 1.0f;
    } else if (activeAaMode_ == PostAaMode::FxaaHigh) {
        aaParam = 2.0f;
    }

    const auto& core = gpu_.Core();
    const Vec4 fxaaParams{
        1.0f / static_cast<float>(offscreenSize_.width),
        1.0f / static_cast<float>(offscreenSize_.height),
        aaParam,
        0.0f,
    };
    core.CmdSetDescriptorPool(commands, *pool_);
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *bloomLayout_);
    core.CmdSetPipeline(commands, *fxaaPipeline_);
    core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = fxaaSet_});
    core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &fxaaParams, .size = sizeof(fxaaParams)});
    core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
}

} // namespace gck::detail3d
