#include "mid/SceneRenderer3D.hpp"

#include "core/Math3D.hpp"
#include "mid/renderer3d/ObjectGeometry.hpp"
#include "mid/mcp/McpProfiler.hpp"
#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpSceneInspector.hpp"
#endif
#include "mid/Shadow.hpp"
#ifndef NDEBUG
#include "mid/Physics.hpp"
#include "mid/renderer3d/DebugDraw3D.hpp"
#endif
#include "mid/renderer3d/IblBaker.hpp"
#include "mid/renderer3d/LocalShadowMap3D.hpp"
#include "mid/renderer3d/ParticleRenderer3D.hpp"
#include "mid/renderer3d/PostProcess3D.hpp"
#include "mid/renderer3d/ShadowMap3D.hpp"
#include "mid/renderer3d/ShadowSystem3D.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"
#include "mid/renderer3d/TemporalShadowPass.hpp"

#include <Scene3DDepthVS.hpp>
#include <Scene3DLocalShadowVS.hpp>
#include <Scene3DPS.hpp>
#include <Scene3DShadowVS.hpp>
#include <Scene3DSkyboxPS.hpp>
#include <Scene3DSkyboxVS.hpp>
#include <Scene3DVS.hpp>
#ifndef NDEBUG
#include <Scene3DOverdrawPS.hpp>
#include <Scene3DWireframePS.hpp>
#include <Scene3DWireframeVS.hpp>
#endif

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>

namespace gck {
using namespace detail3d;

SceneRenderer3D::SceneRenderer3D(GpuContext& gpu, std::uint32_t initialObjectCapacity)
    : gpu_(gpu), initialObjectCapacity_(initialObjectCapacity) {}

std::unique_ptr<SceneRenderer3D> SceneRenderer3D::Create(GpuContext& gpu, std::uint32_t initialObjectCapacity) {
    auto renderer = std::unique_ptr<SceneRenderer3D>(new SceneRenderer3D(gpu, initialObjectCapacity));
    renderer->Initialize();
    return renderer;
}

SceneRenderer3D::~SceneRenderer3D() {
#ifdef GCK_ENABLE_MCP
    if (auto* inspector = McpSceneInspector::current) {
        inspector->Detach(*this);
    }
#endif
    gpu_.WaitIdle();
}

void SceneRenderer3D::Initialize() {
    const auto& core = gpu_.Core();
    const std::uint32_t commonMsaaSupport =
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu_.Device(), HdrFormat)) &
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu_.Device(), GpuContext::DepthFormat));
    if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_8X)) != 0u) {
        maxMsaaSamples_ = 8;
    } else if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_4X)) != 0u) {
        maxMsaaSamples_ = 4;
    } else if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_2X)) != 0u) {
        maxMsaaSamples_ = 2;
    } else {
        maxMsaaSamples_ = 1;
    }
    msaaSamples_ = std::min(msaaSamples_, maxMsaaSamples_);

    const std::uint32_t reserveCap = std::max<std::uint32_t>(initialObjectCapacity_, 64);
    cameraRefs_.reserve(reserveCap);
    cameraBatches_.reserve(16);
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].reserve(reserveCap);
        cascadeBatches_[c].reserve(16);
    }

    // Shadow & Depth Pre-pass pipeline layout:
    // Set 0 (space0): b0 SceneConstants CBV, t0 objects, t7 instanceIndices, t13 localShadowViewProj
    // Root (space1): b0 DrawRootConstants
    const nri::DescriptorRangeDesc shadowRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
        {7, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
        {13, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
    };
    const nri::DescriptorSetDesc shadowSet{0, shadowRanges, 4};
    const nri::RootConstantDesc shadowRootConst{0, sizeof(DrawRootConstants), nri::StageBits::VERTEX_SHADER};
    const nri::PipelineLayoutDesc shadowLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &shadowRootConst,
        .rootConstantNum = 1,
        .descriptorSets = &shadowSet,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), shadowLayoutDesc, shadowLayout_.Out(core)),
        "Create 3D shadow/depth pipeline layout");

    // Main HDR PBR + Skybox pipeline layout:
    const nri::DescriptorRangeDesc mainSet0Ranges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {1, 5, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
        {6, 2, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {8, 5, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
        {13, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorRangeDesc mainSet1Range{
        0, MaxMaterialTextures, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER,
        nri::DescriptorRangeBits::ARRAY,
    };
    const nri::DescriptorSetDesc mainSetsDesc[] = {
        {0, mainSet0Ranges, 6},
        {2, &mainSet1Range, 1},
    };
    const nri::RootConstantDesc mainRootConst{
        0, sizeof(DrawRootConstants), nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER};

    nri::RootSamplerDesc mainSamplers[4]{};
    mainSamplers[0].registerIndex = 0;
    mainSamplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[0].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::NEAREST};
    mainSamplers[0].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
    };
    mainSamplers[0].desc.compareOp = nri::CompareOp::LESS_EQUAL;
    mainSamplers[0].desc.borderColor.f = {1.0f, 1.0f, 1.0f, 1.0f};
    mainSamplers[0].desc.mipMax = 1.0f;

    mainSamplers[1].registerIndex = 1;
    mainSamplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[1].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    mainSamplers[1].desc.anisotropy = 8;
    mainSamplers[1].desc.addressModes = {
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
    };
    mainSamplers[1].desc.mipMax = 32.0f;

    mainSamplers[2].registerIndex = 2;
    mainSamplers[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[2].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    mainSamplers[2].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    mainSamplers[2].desc.mipMax = 32.0f;

    mainSamplers[3].registerIndex = 3;
    mainSamplers[3].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[3].desc.filters = {nri::Filter::NEAREST, nri::Filter::NEAREST, nri::Filter::NEAREST};
    mainSamplers[3].desc.addressModes = {
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
    };
    mainSamplers[3].desc.mipMax = 32.0f;

    const nri::PipelineLayoutDesc mainLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &mainRootConst,
        .rootConstantNum = 1,
        .rootSamplers = mainSamplers,
        .rootSamplerNum = 4,
        .descriptorSets = mainSetsDesc,
        .descriptorSetNum = 2,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), mainLayoutDesc, mainLayout_.Out(core)),
        "Create 3D main PBR pipeline layout");

    // Single shared descriptor pool for SceneRenderer3D and all 3D sub-passes
    // (eliminates per-pass D3D12 SetDescriptorHeaps pipeline stalls).
    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = 96,
        .constantBufferMaxNum = 32,
        .textureMaxNum = 464,
        .storageTextureMaxNum = 16,
        .structuredBufferMaxNum = 56,
        .storageStructuredBufferMaxNum = 8,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)), "Create shared 3D descriptor pool");

    CheckNri(core.AllocateDescriptorSets(*pool_, *shadowLayout_, 0, shadowSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate 3D shadow descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 0, mainSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate 3D main descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *shadowLayout_, 0, viewmodelShadowSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate 3D viewmodel shadow descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 0, viewmodelMainSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate 3D viewmodel main descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 1, &materialTextureSet_, 1, 0),
        "Allocate 3D material texture descriptor set");

    shadowMap_ = std::make_unique<ShadowMap3D>(gpu_);
    localShadowMap_ = std::make_unique<LocalShadowMap3D>(gpu_, 512u);
    shadowSystem_ = std::make_unique<ShadowSystem3D>();
    temporalShadowPass_ = std::make_unique<TemporalShadowPass>(gpu_, pool_.Get());
    ibl_ = std::make_unique<IblBaker>(gpu_, pool_.Get());
    iblDirty_ = true;
    resources_ = std::make_unique<ResourceStore3D>(gpu_, materialTextureSet_);
    postProcessPass_ = std::make_unique<PostProcess3D>(gpu_, pool_.Get());
    particlePass_ = std::make_unique<ParticleRenderer3D>(gpu_, pool_.Get(), materialTextureSet_);
    viewmodelParticlePass_ = std::make_unique<ParticleRenderer3D>(gpu_, pool_.Get(), materialTextureSet_);
    if (msaaSamples_ != MsaaSamples) {
        postProcessPass_->SetMsaaSamples(msaaSamples_);
        particlePass_->SetMsaaSamples(msaaSamples_);
        viewmodelParticlePass_->SetMsaaSamples(msaaSamples_);
    }

    sceneConstants_.Init(gpu_, "3D scene constant buffer");
    localLights_.EnsureCapacity(gpu_, MaxLocalLights, MaxLocalLights, "Create 3D local light structured buffer");
    localShadowMatrices_.EnsureCapacity(gpu_, MaxLocalShadowSlices, MaxLocalShadowSlices,
        "Create 3D local shadow matrix structured buffer");
    objects_.EnsureCapacity(gpu_, reserveCap, 64, "Create 3D object structured buffer");
    instanceIndices_.EnsureCapacity(gpu_, reserveCap * (ShadowMapCount + 1), 256,
        "Create 3D instance index structured buffer");
    frameSetsDirty_.fill(true);

    CreateShadowPipeline();
    CreateMsaaPipelines();
}

void SceneRenderer3D::SyncFrameDescriptorSet(std::uint32_t frameSlot) {
    if (!frameSetsDirty_[frameSlot]) {
        return;
    }
    const auto& core = gpu_.Core();
    const nri::Descriptor* ssaoDescriptor = postProcessPass_->SsaoSrv()
        ? postProcessPass_->SsaoSrv()
        : resources_->DefaultWhiteLinearSrv();
    const nri::Descriptor* sceneTextures[5] = {
        shadowMap_->CascadeSrv(0),
        ibl_->IrradianceSrv(),
        ibl_->PrefilteredSrv(),
        ibl_->BrdfLutSrv(),
        ssaoDescriptor,
    };

    const nri::Descriptor* cbView = sceneConstants_.View(frameSlot, 0);
    const nri::Descriptor* vmCbView = sceneConstants_.View(frameSlot, 1);
    const nri::Descriptor* objView = objects_.View(frameSlot);
    const nri::Descriptor* idxView = instanceIndices_.View(frameSlot);
    const nri::Descriptor* localShadowMatView = localShadowMatrices_.View(frameSlot);
    const nri::Descriptor* mainBuffers[2] = {localLights_.View(frameSlot), idxView};
    const nri::Descriptor* temporalSrv = (temporalShadowPass_ && temporalShadowPass_->HistorySrv(frameSlot))
        ? temporalShadowPass_->HistorySrv(frameSlot)
        : resources_->DefaultWhiteLinearSrv();
    const nri::Descriptor* extraShadows[5] = {
        shadowMap_->CascadeSrv(1),
        shadowMap_->CascadeSrv(2),
        shadowMap_->CascadeSrv(FarShadowSlot),
        temporalSrv,
        localShadowMap_->ArraySrv(),
    };

    const nri::UpdateDescriptorRangeDesc updates[] = {
        {.descriptorSet = shadowSets_[frameSlot], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
        {.descriptorSet = shadowSets_[frameSlot], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
        {.descriptorSet = shadowSets_[frameSlot], .rangeIndex = 2, .descriptors = &idxView, .descriptorNum = 1},
        {.descriptorSet = shadowSets_[frameSlot], .rangeIndex = 3, .descriptors = &localShadowMatView, .descriptorNum = 1},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 2, .descriptors = sceneTextures, .descriptorNum = 5},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 3, .descriptors = mainBuffers, .descriptorNum = 2},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 4, .descriptors = extraShadows, .descriptorNum = 5},
        {.descriptorSet = mainSets_[frameSlot], .rangeIndex = 5, .descriptors = &localShadowMatView, .descriptorNum = 1},
        {.descriptorSet = viewmodelShadowSets_[frameSlot], .rangeIndex = 0, .descriptors = &vmCbView, .descriptorNum = 1},
        {.descriptorSet = viewmodelShadowSets_[frameSlot], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
        {.descriptorSet = viewmodelShadowSets_[frameSlot], .rangeIndex = 2, .descriptors = &idxView, .descriptorNum = 1},
        {.descriptorSet = viewmodelShadowSets_[frameSlot], .rangeIndex = 3, .descriptors = &localShadowMatView, .descriptorNum = 1},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 0, .descriptors = &vmCbView, .descriptorNum = 1},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 2, .descriptors = sceneTextures, .descriptorNum = 5},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 3, .descriptors = mainBuffers, .descriptorNum = 2},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 4, .descriptors = extraShadows, .descriptorNum = 5},
        {.descriptorSet = viewmodelMainSets_[frameSlot], .rangeIndex = 5, .descriptors = &localShadowMatView, .descriptorNum = 1},
    };
    core.UpdateDescriptorRanges(updates, 20);
    frameSetsDirty_[frameSlot] = false;
}

void SceneRenderer3D::CreateShadowPipeline() {
    const auto& core = gpu_.Core();

    const nri::ShaderDesc shader{nri::StageBits::VERTEX_SHADER, Scene3DShadowVS, sizeof(Scene3DShadowVS)};
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = shadowLayout_.Get(),
        .vertexInput = &Vertex3DInput,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {
            .depthBias = {.constant = 2.0f, .clamp = 0.0f, .slope = 2.0f},
            .fillMode = nri::FillMode::SOLID,
            .cullMode = nri::CullMode::BACK,
            .frontCounterClockwise = true,
            .depthClamp = true,
        },
        .multisample = nullptr,
        .outputMerger = {
            .colors = nullptr,
            .colorNum = 0,
            .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = true},
            .depthStencilFormat = ShadowFormat,
        },
        .shaders = &shader,
        .shaderNum = 1,
    };
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, shadowPipeline_.Out(core)),
        "Create CSM shadow pipeline");

    nri::GraphicsPipelineDesc localDesc = desc;
    localDesc.rasterization.depthClamp = false;
    const nri::ShaderDesc localShader{
        nri::StageBits::VERTEX_SHADER, Scene3DLocalShadowVS, sizeof(Scene3DLocalShadowVS)};
    localDesc.shaders = &localShader;
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), localDesc, localShadowPipeline_.Out(core)),
        "Create local light shadow pipeline");
}

void SceneRenderer3D::CreateMsaaPipelines() {
    const auto& core = gpu_.Core();
    if (depthPrepassPipeline_) gpu_.DeferRelease(std::move(depthPrepassPipeline_));
    if (mainPipeline_) gpu_.DeferRelease(std::move(mainPipeline_));
    if (skyboxPipeline_) gpu_.DeferRelease(std::move(skyboxPipeline_));
#ifndef NDEBUG
    if (wireframePipeline_) gpu_.DeferRelease(std::move(wireframePipeline_));
#endif

    const nri::MultisampleDesc multisampleDesc{.sampleMask = nri::ALL, .sampleNum = msaaSamples_};
    const nri::MultisampleDesc* multisample = (msaaSamples_ > 1) ? &multisampleDesc : nullptr;
    const nri::ColorAttachmentDesc hdrColor{
        .format = HdrFormat,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };

    {
        const nri::ShaderDesc shader{nri::StageBits::VERTEX_SHADER, Scene3DDepthVS, sizeof(Scene3DDepthVS)};
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = shadowLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = nullptr,
                .colorNum = 0,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = true},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = &shader,
            .shaderNum = 1,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, depthPrepassPipeline_.Out(core)),
            "Create depth pre-pass pipeline");
    }

    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DVS, sizeof(Scene3DVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DPS, sizeof(Scene3DPS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, mainPipeline_.Out(core)),
            "Create 3D HDR PBR pipeline");
    }

    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DSkyboxVS, sizeof(Scene3DSkyboxVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DSkyboxPS, sizeof(Scene3DSkyboxPS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, skyboxPipeline_.Out(core)),
            "Create 3D skybox HDR pipeline");
    }

#ifndef NDEBUG
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DWireframeVS, sizeof(Scene3DWireframeVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DWireframePS, sizeof(Scene3DWireframePS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::WIREFRAME,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, wireframePipeline_.Out(core)),
            "Create 3D wireframe HDR pipeline");
    }
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DDepthVS, sizeof(Scene3DDepthVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DOverdrawPS, sizeof(Scene3DOverdrawPS)},
        };
        const nri::ColorAttachmentDesc additiveHdr{
            .format = HdrFormat,
            .colorBlend = {.srcFactor = nri::BlendFactor::ONE, .dstFactor = nri::BlendFactor::ONE,
                .op = nri::BlendOp::ADD},
            .alphaBlend = {.srcFactor = nri::BlendFactor::ONE, .dstFactor = nri::BlendFactor::ONE,
                .op = nri::BlendOp::ADD},
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = true,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &additiveHdr,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::ALWAYS, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, overdrawPipeline_.Out(core)),
            "Create 3D overdraw HDR pipeline");
    }
#endif
}

void SceneRenderer3D::SetMsaaMode(MsaaMode mode) {
    const std::uint8_t samples = std::min(MsaaSampleCount(mode), maxMsaaSamples_);
    if (samples == msaaSamples_) {
        return;
    }
    msaaSamples_ = samples;
    CreateMsaaPipelines();
    postProcessPass_->SetMsaaSamples(samples);
    particlePass_->SetMsaaSamples(samples);
    viewmodelParticlePass_->SetMsaaSamples(samples);
#ifndef NDEBUG
    if (debugDraw_) {
        debugDraw_->SetMsaaSamples(samples);
    }
    if (viewmodelDebugDraw_) {
        viewmodelDebugDraw_->SetMsaaSamples(samples);
    }
#endif
    for (IHdrRenderPass3D* pass : customHdrPasses_) {
        pass->OnMsaaChanged(samples);
    }
    temporalShadowPass_->InvalidateHistory();
    frameSetsDirty_.fill(true);
    frameRendered_ = false;
}

void SceneRenderer3D::AddHdrPass(IHdrRenderPass3D* pass) {
    if (!pass) {
        return;
    }
    if (std::find(customHdrPasses_.begin(), customHdrPasses_.end(), pass) != customHdrPasses_.end()) {
        return;
    }
    customHdrPasses_.push_back(pass);
    pass->OnMsaaChanged(msaaSamples_);
}

void SceneRenderer3D::RemoveHdrPass(IHdrRenderPass3D* pass) noexcept {
    std::erase(customHdrPasses_, pass);
}

void SceneRenderer3D::SetShadowQuality(ShadowQuality quality) {
    if (quality == shadowQuality_) {
        return;
    }
    shadowQuality_ = quality;
    shadowSystem_->InvalidateAll();
    temporalShadowPass_->InvalidateHistory();
    if (quality != ShadowQuality::Off) {
        bool anyResized = false;
        if (shadowMap_->Resize(ShadowCascadeResolutions(quality))) {
            const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
                shadowMap_->CascadeSrv(0),
                shadowMap_->CascadeSrv(1),
                shadowMap_->CascadeSrv(2),
                shadowMap_->CascadeSrv(FarShadowSlot),
            };
            temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
            anyResized = true;
        }
        const std::uint32_t localRes = (quality == ShadowQuality::Low) ? 256u : 512u;
        if (localShadowMap_ && localShadowMap_->Resize(localRes)) {
            anyResized = true;
        }
        if (anyResized) {
            frameSetsDirty_.fill(true);
        }
    }
}

MeshHandle SceneRenderer3D::RegisterMesh(const Mesh3DData& data, bool generateLods) {
    return resources_->RegisterMesh(data, generateLods);
}

MeshHandle SceneRenderer3D::RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
    float baseMinScreenSize) {
    return resources_->RegisterMeshWithLods(baseMesh, extraLods, baseMinScreenSize);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    bool generateLods) {
    return resources_->RegisterSkinnedMesh(data, weights, generateLods);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
    std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize) {
    return resources_->RegisterSkinnedMeshWithLods(baseMesh, weights, extraLods, baseMinScreenSize);
}

std::vector<MeshHandle> SceneRenderer3D::RegisterMeshesWithLods(std::span<const MeshUploadRequest3D> requests) {
    return resources_->RegisterMeshesWithLods(requests);
}

bool SceneRenderer3D::UnregisterMesh(MeshHandle handle) {
    return resources_->UnregisterMesh(handle);
}

std::uint32_t SceneRenderer3D::UnregisterMeshes(std::span<const MeshHandle> handles) {
    return resources_->UnregisterMeshes(handles);
}

TextureHandle SceneRenderer3D::LoadTexture(std::string_view assetPath, bool srgb) {
    return resources_->LoadTexture(assetPath, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::LoadTextures(std::span<const std::string_view> assetPaths) {
    return resources_->LoadTextures(assetPaths);
}

std::vector<TextureHandle> SceneRenderer3D::UploadPreparedTextures(std::span<const PreparedTextureUpload> items) {
    return resources_->UploadPreparedTextures(items);
}

TextureHandle SceneRenderer3D::CreateTexture(std::uint16_t width, std::uint16_t height,
    std::span<const std::uint8_t> rgba, bool srgb) {
    return resources_->CreateTexture(width, height, rgba, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::CreateTextures(std::span<const TextureCreateRequest3D> requests) {
    return resources_->CreateTextures(requests);
}

bool SceneRenderer3D::UnloadTexture(TextureHandle handle) {
    return resources_->UnloadTexture(handle);
}

std::uint32_t SceneRenderer3D::UnloadTextures(std::span<const TextureHandle> handles) {
    return resources_->UnloadTextures(handles);
}

void SceneRenderer3D::Warmup(WindowSize renderViewport, nri::Format swapChainFormat) {
    if (iblDirty_ || !ibl_->IsInitialized()) {
        const bool alreadyInitialized = ibl_->IsInitialized();
        if (alreadyInitialized) {
            gpu_.WaitIdle();
        }
        ibl_->Bake(atmosphere_, !alreadyInitialized);
        iblDirty_ = false;
    }

    if (renderViewport.width == 0 || renderViewport.height == 0) {
        return;
    }

    const bool postTargetsRecreated = postProcessPass_->Warmup(
        renderViewport, resources_->DefaultWhiteLinearSrv(), swapChainFormat, postProcess_);
    const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
        shadowMap_->CascadeSrv(0),
        shadowMap_->CascadeSrv(1),
        shadowMap_->CascadeSrv(2),
        shadowMap_->CascadeSrv(FarShadowSlot),
    };
    const bool temporalTargetsRecreated =
        temporalShadowPass_->EnsureTargets(renderViewport, postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    if (postTargetsRecreated && !temporalTargetsRecreated) {
        temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    }
    if (postTargetsRecreated || temporalTargetsRecreated) {
        frameSetsDirty_.fill(true);
    }
    SyncFrameDescriptorSet(gpu_.FrameSlot());
}

void SceneRenderer3D::RenderOffscreenPasses(nri::CommandBuffer& commands, const Camera3D& inputCamera, WindowSize viewport,
    const GlobalLight& inputLight, std::span<const Object3D> objects, std::span<const LocalLight> localLights,
    std::span<const ParticleRenderData> particles, std::span<const Object3D> viewmodelObjects,
    const ViewmodelRenderSettings& viewmodelSettings, std::span<const ParticleRenderData> viewmodelParticles) {
#ifdef GCK_ENABLE_MCP
    auto* inspector = McpSceneInspector::current;
    if (inspector && !inspector->Begin(*this, *resources_, inputCamera, inputLight, viewport, objects, localLights)) {
        inspector = nullptr;
    }
    const auto& camera = inspector ? inspector->camera : inputCamera;
    const auto& light = inspector ? inspector->light : inputLight;
#else
    const auto& camera = inputCamera;
    const auto& light = inputLight;
#endif
    cameraRefs_.clear();
    cameraBatches_.clear();
    viewmodelRefs_.clear();
    viewmodelBatches_.clear();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].clear();
        cascadeBatches_[c].clear();
    }
    for (std::uint32_t s = 0; s < MaxLocalShadowSlices; ++s) {
        localShadowRefs_[s].clear();
        localShadowBatches_[s].clear();
    }
    if (skinningPass_) {
        skinningPass_->ResetFrame();
    }
#ifndef NDEBUG
    if (debugDraw_) {
        debugDraw_->BeginFrame();
    }
    if (viewmodelDebugDraw_) {
        viewmodelDebugDraw_->BeginFrame();
    }
    const bool collectBounds = (debugView_ == DebugViewMode::BoundingBoxes);
    const bool collectCollision = (debugView_ == DebugViewMode::Collision);
    const bool collectSkeleton = (debugView_ == DebugViewMode::Skeleton);
    if ((collectBounds || collectCollision || collectSkeleton) && !debugDraw_) {
        debugDraw_ = std::make_unique<DebugDraw3D>(gpu_, msaaSamples_);
    }
    if (collectSkeleton) {
        seenDebugAnimators_.clear();
    }
    const auto packDebugObjectMeta = [](GpuObjectData& dst, const Object3D& obj, std::uint32_t objIdx,
        std::uint32_t lodIdx, std::uint32_t lodCount) noexcept {
        dst.textureIndices[3] = (lodIdx & 0xFFu) | ((lodCount & 0xFFu) << 8u);
#ifdef GCK_ENABLE_MCP
        const std::uint32_t debugObjId = static_cast<std::uint32_t>(
            obj.mcpId.value ? (obj.mcpId.value ^ (obj.mcpId.value >> 32u)) : (objIdx + 1u));
#else
        (void)obj;
        const std::uint32_t debugObjId = objIdx + 1u;
#endif
        dst.slopeTextureIndices[2] = debugObjId;
    };
    const auto emitDebugSkeleton = [&](DebugDraw3D& targetDraw, const SkinnedPose& skin, const Transform3D& xform,
        float rootSize, float jointSize) {
        if (!skin.debugAnimator) {
            return;
        }
        if (std::find(seenDebugAnimators_.begin(), seenDebugAnimators_.end(), skin.debugAnimator) !=
            seenDebugAnimators_.end()) {
            return;
        }
        seenDebugAnimators_.push_back(skin.debugAnimator);
        debugBones_.clear();
        skin.debugAnimator->CollectDebugSkeleton(xform, debugBones_);
        for (const DebugBoneSegment& bone : debugBones_) {
            if (bone.isRoot) {
                targetDraw.AddJointMarker(bone.childPos, rootSize, {1.25f, 0.25f, 1.25f, 1.0f});
            } else {
                targetDraw.AddBone(bone.parentPos, bone.childPos, {0.20f, 1.15f, 1.25f, 1.0f});
                targetDraw.AddJointMarker(bone.childPos, jointSize, {1.30f, 1.10f, 0.20f, 1.0f});
            }
        }
    };
#endif
    frameRendered_ = false;
    lastStats_ = {};
    preparedFrameSlot_ = gpu_.FrameSlot();
    if (viewport.width == 0 || viewport.height == 0) {
        return;
    }

    const auto& core = gpu_.Core();
    core.CmdSetDescriptorPool(commands, *pool_);

    if (iblDirty_ || !ibl_->IsInitialized()) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "IBL Bake");
        const bool alreadyInitialized = ibl_->IsInitialized();
        ibl_->RecordBake(commands, atmosphere_, !alreadyInitialized);
        iblDirty_ = false;
    }

    const bool postTargetsRecreated = postProcessPass_->EnsureTargets(viewport, resources_->DefaultWhiteLinearSrv());
    const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
        shadowMap_->CascadeSrv(0),
        shadowMap_->CascadeSrv(1),
        shadowMap_->CascadeSrv(2),
        shadowMap_->CascadeSrv(FarShadowSlot),
    };
    const bool temporalTargetsRecreated =
        temporalShadowPass_->EnsureTargets(viewport, postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    if (postTargetsRecreated && !temporalTargetsRecreated) {
        temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    }
    if (postTargetsRecreated || temporalTargetsRecreated) {
        frameSetsDirty_.fill(true);
    }

    const float aspect = static_cast<float>(viewport.width) / static_cast<float>(viewport.height);
    const Mat4 view = camera.ViewMatrix();
    const Mat4 proj = camera.ProjectionMatrix(aspect);
    const Mat4 viewProj = proj * view;
    const Mat4 invViewProj = Mat4Inverse(viewProj);
    const FrustumPlanes cameraFrustum = ExtractFrustumPlanes(viewProj);

    const bool shadowsEnabled = (shadowQuality_ != ShadowQuality::Off);
    const std::array<std::uint32_t, ShadowMapCount> shadowSizes = shadowMap_->Sizes();
    const ShadowFrameState shadowState =
        shadowSystem_->UpdateFrame(camera, aspect, light, shadowsEnabled, shadowSizes);

    // 0. Frustum-cull and upload visible LocalLights, allocating shadow slices (Spot=1, Point=6).
    struct LocalShadowSliceInfo {
        Vec3 lightPos{};
        float range = 0.0f;
        FrustumPlanes frustum{};
    };
    std::array<LocalShadowSliceInfo, MaxLocalShadowSlices> localShadowSlices{};
    std::uint32_t activeLocalShadowSlices = 0;
    std::uint32_t lightCount = 0;
    if (!localLights.empty()) {
        GpuLocalLight* mappedLights = localLights_.FramePtr(preparedFrameSlot_);
        Mat4* mappedShadowMats = localShadowMatrices_.FramePtr(preparedFrameSlot_);
        // 92-degree cube-face FOV gives a clean ~2% border guard band for seamless PCF across cube edges.
        constexpr float kCubeFaceFov = 1.60570291f;
        static constexpr std::array<Vec3, 6> kCubeDirs{{
            { 1.0f,  0.0f,  0.0f},
            {-1.0f,  0.0f,  0.0f},
            { 0.0f,  1.0f,  0.0f},
            { 0.0f, -1.0f,  0.0f},
            { 0.0f,  0.0f,  1.0f},
            { 0.0f,  0.0f, -1.0f},
        }};
        static constexpr std::array<Vec3, 6> kCubeUps{{
            {0.0f, 1.0f,  0.0f},
            {0.0f, 1.0f,  0.0f},
            {0.0f, 0.0f,  1.0f},
            {0.0f, 0.0f, -1.0f},
            {0.0f, 1.0f,  0.0f},
            {0.0f, 1.0f,  0.0f},
        }};

        for (const LocalLight& l : localLights) {
            if (lightCount >= MaxLocalLights) {
                break;
            }
            if (l.range <= 0.0f || l.intensity <= 0.0f ||
                !SphereIntersectsFrustum(cameraFrustum, l.position, l.range)) {
                continue;
            }
            const Vec3 dir = Normalize(l.direction, {0.0f, -1.0f, 0.0f});
            const float outerRad = std::max(l.innerConeRadians, l.outerConeRadians);
            const float cosInner = std::cos(std::min(l.innerConeRadians, l.outerConeRadians));
            const float cosOuter = std::cos(outerRad);
            const Vec3 linCol = SrgbToLinearVec3({l.color.r, l.color.g, l.color.b});

            float shadowBaseSlice = -1.0f;
            if (shadowsEnabled && l.castShadows) {
                const std::uint32_t neededSlices = (l.type == LightType::Spot) ? 1u : 6u;
                if (activeLocalShadowSlices + neededSlices <= MaxLocalShadowSlices) {
                    const std::uint32_t baseSlice = activeLocalShadowSlices;
                    shadowBaseSlice = static_cast<float>(baseSlice);
                    const float nearZ = std::clamp(l.range * 0.005f, 0.04f, 0.10f);
                    const float farZ = std::max(l.range, nearZ + 0.5f);
                    if (l.type == LightType::Spot) {
                        const float spotFov = std::clamp(outerRad * 2.05f, 0.20f, 2.85f);
                        const Vec3 up = (std::abs(dir.y) < 0.98f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
                        const Mat4 vp = Mat4PerspectiveRH_ZO(spotFov, 1.0f, nearZ, farZ) *
                            Mat4LookAtRH(l.position, l.position + dir, up);
                        mappedShadowMats[baseSlice] = vp;
                        localShadowSlices[baseSlice] = {l.position, farZ, ExtractFrustumPlanes(vp)};
                    } else {
                        const Mat4 cubeProj = Mat4PerspectiveRH_ZO(kCubeFaceFov, 1.0f, nearZ, farZ);
                        for (std::uint32_t face = 0; face < 6u; ++face) {
                            const Mat4 vp = cubeProj *
                                Mat4LookAtRH(l.position, l.position + kCubeDirs[face], kCubeUps[face]);
                            const std::uint32_t sliceIdx = baseSlice + face;
                            mappedShadowMats[sliceIdx] = vp;
                            localShadowSlices[sliceIdx] = {l.position, farZ, ExtractFrustumPlanes(vp)};
                        }
                    }
                    activeLocalShadowSlices += neededSlices;
                }
            }

            mappedLights[lightCount++] = {
                .positionAndRange = {l.position.x, l.position.y, l.position.z, l.range},
                .colorAndPower = {linCol.x, linCol.y, linCol.z, l.intensity},
                .dirAndType = {dir.x, dir.y, dir.z, l.type == LightType::Spot ? 1.0f : 0.0f},
                .coneParams = {cosInner, cosOuter, shadowBaseSlice, std::max(l.shadowBias, 0.0f)},
            };
        }
    }

    // 1. Camera + per-cascade CSM + local light frustum culling & upload into mapped object buffer.
    const std::size_t maxTotalObjects = objects.size() + viewmodelObjects.size();
    if (maxTotalObjects > 0) {
        if (objects_.EnsureCapacity(gpu_, static_cast<std::uint32_t>(maxTotalObjects), 64,
            "Create 3D object structured buffer")) {
            frameSetsDirty_.fill(true);
        }
    }
    GpuObjectData* mappedObjects = objects_.FramePtr(preparedFrameSlot_);

    const auto packObjectData = [&](const Object3D& obj, const Mat4& world, const Mat4& normalMat,
        const Material* mat, const Shadow* shadow) noexcept -> GpuObjectData {
        const Illumination* illum = obj.GetExtension<Illumination>();
        if (!illum && mat) {
            illum = mat->GetExtension<Illumination>();
        }
        const Color3f matColor = mat ? mat->baseColor : Color3f{1.0f, 1.0f, 1.0f};
        const Vec3 linearBase = SrgbToLinearVec3({
            matColor.r * obj.colorTint.r,
            matColor.g * obj.colorTint.g,
            matColor.b * obj.colorTint.b,
        });

        const bool litEnabled = illum ? illum->enabled : true;
        const float metallic = illum ? illum->metallic : 0.0f;
        const float roughness = illum ? illum->roughness : 0.5f;
        const float ao = illum ? illum->ao : 1.0f;
        const float normalStrength = illum ? illum->normalStrength : 1.0f;
        const float emissive = illum ? illum->emissive : 0.0f;
        const float uvScale = illum ? illum->uvScale : 1.0f;
        const float slopeNormalStrength = illum ? illum->slopeNormalStrength : 1.0f;

        const std::uint32_t albedoIdx =
            illum ? resources_->ResolveTextureSlot(illum->albedoMap, DefaultAlbedoSlot) : DefaultAlbedoSlot;
        const std::uint32_t normalIdx =
            illum ? resources_->ResolveTextureSlot(illum->normalMap, DefaultNormalSlot) : DefaultNormalSlot;
        const std::uint32_t ormIdx =
            illum ? resources_->ResolveTextureSlot(illum->metallicRoughnessMap, DefaultOrmSlot) : DefaultOrmSlot;

        const bool slopeBlendEnabled = illum ? illum->slopeBlendEnabled : false;
        const std::uint32_t slopeAlbedoIdx =
            (illum && slopeBlendEnabled)
                ? resources_->ResolveTextureSlot(illum->slopeAlbedoMap, albedoIdx)
                : albedoIdx;
        const std::uint32_t slopeNormalIdx =
            (illum && slopeBlendEnabled)
                ? resources_->ResolveTextureSlot(illum->slopeNormalMap, normalIdx)
                : normalIdx;

        const bool receiveShadow = shadow ? shadow->receive : false;
        const float bias = shadow ? shadow->bias : 0.0008f;
        const float normalBias = shadow ? shadow->normalBias : 0.02f;
        const float strength = shadow ? shadow->strength : 0.85f;

        return {
            .world = world,
            .normalMatrix = normalMat,
            .baseColorAndLit = {linearBase.x, linearBase.y, linearBase.z, litEnabled ? 1.0f : 0.0f},
            .pbrParams = {metallic, roughness, ao, normalStrength},
            .shadowParams = {receiveShadow ? 1.0f : 0.0f, bias, normalBias, strength},
            .materialExtra = {emissive, uvScale, slopeNormalStrength, 0.0f},
            .textureIndices = {albedoIdx, normalIdx, ormIdx, 0u},
            .slopeBlendParams = {
                slopeBlendEnabled ? 1.0f : 0.0f,
                illum ? illum->slopeUvScale : 1.0f,
                illum ? illum->slopeStartCos : 0.965f,
                illum ? illum->slopeEndCos : 0.86f,
            },
            .slopeTextureIndices = {slopeAlbedoIdx, slopeNormalIdx, 0u, 0u},
        };
    };

    const float projScaleY = proj.cols[1].y * lodBias_;
    std::uint32_t activeObjectCount = 0;
    std::uint32_t visibleCount = 0;
    std::uint32_t renderedTriangles = 0;
    std::uint32_t shadowTriangles = 0;
    for (const Object3D& obj : objects) {
        const GpuMesh* mesh = resources_->FindMesh(obj.Mesh());
        if (!mesh) {
            assert(false && "3D object references an invalid or unregistered MeshHandle");
            continue;
        }

#ifdef GCK_ENABLE_MCP
        const auto* edit = inspector ? inspector->Find(obj.mcpId.value) : nullptr;
        if (edit && !edit->visible) {
            continue;
        }
        const auto& transform = edit && edit->transform ? *edit->transform : obj.transform;
#else
        const auto& transform = obj.transform;
#endif
        ObjectGeometry geometry;
        if (!BuildObjectGeometry(obj, *mesh, transform, geometry)) {
            continue;
        }
        const auto& [world, normalMat, worldCenter, worldRadius, skin] = geometry;
        const bool useSkinning = skin != nullptr;

        const bool visible = SphereIntersectsFrustum(cameraFrustum, worldCenter, worldRadius);

        const Material* mat = obj.material.get();
        const Shadow* shadow = obj.GetExtension<Shadow>();
        if (!shadow && mat) {
            shadow = mat->GetExtension<Shadow>();
        }
        const bool castShadow = shadowsEnabled && shadow && shadow->cast;

        std::uint8_t cascadeMask = 0;
        std::uint32_t localShadowMask = 0;
        if (castShadow) {
            for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
                if ((shadowState.updateMask & (1u << c)) != 0u &&
                    worldRadius >= shadowState.minCasterRadius[c] &&
                    SphereIntersectsShadowFrustum(shadowState.frustums[c], worldCenter, worldRadius)) {
                    cascadeMask |= static_cast<std::uint8_t>(1u << c);
                }
            }
            for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
                const LocalShadowSliceInfo& sl = localShadowSlices[s];
                const float maxDist = sl.range + worldRadius;
                if (LengthSq(worldCenter - sl.lightPos) <= maxDist * maxDist &&
                    SphereIntersectsFrustum(sl.frustum, worldCenter, worldRadius)) {
                    localShadowMask |= (1u << s);
                }
            }
        }

        if (!visible && cascadeMask == 0 && localShadowMask == 0) {
            continue;
        }

        std::uint32_t drawBaseVertex = mesh->baseVertex;
        if (useSkinning) {
            if (!skinningPass_) {
                skinningPass_ = std::make_unique<SkinningPass3D>(gpu_, pool_.Get());
            }
            drawBaseVertex = skinningPass_->QueueSkinning(*mesh, skin->skinMatrices, skin->jointCount);
        }

        const std::uint32_t objIdx = activeObjectCount++;
        mappedObjects[objIdx] = packObjectData(obj, world, normalMat, mat, shadow);
#ifdef GCK_ENABLE_MCP
        if (edit && edit->highlight) {
            auto& data = mappedObjects[objIdx];
            data.baseColorAndLit = {1.0f, 0.14f, 0.01f, 0.0f};
            data.textureIndices[0] = DefaultAlbedoSlot;
            data.textureIndices[1] = DefaultNormalSlot;
            data.textureIndices[2] = DefaultOrmSlot;
            data.materialExtra.x = 2.0f;
            data.slopeBlendParams.x = 0.0f;
        }
#endif

        const float centerDistSq = LengthSq(worldCenter - camera.position);
        std::uint32_t lodIdx = 0u;
        if (mesh->lodCount > 1u) {
            const float dist = std::max(std::sqrt(centerDistSq) - worldRadius * 0.5f, 0.01f);
            const float screenSize = (worldRadius * projScaleY) / dist;
            while (lodIdx + 1u < mesh->lodCount && screenSize < mesh->lods[lodIdx].minScreenSize) {
                ++lodIdx;
            }
        }

        if (visible) {
            ++visibleCount;
            const detail3d::MeshLodRange& camLod = mesh->lods[lodIdx];
            cameraRefs_.push_back(
                {drawBaseVertex, camLod.baseIndex, camLod.indexCount, objIdx, centerDistSq, useSkinning});
            renderedTriangles += camLod.indexCount / 3u;

#ifndef NDEBUG
            packDebugObjectMeta(mappedObjects[objIdx], obj, objIdx, lodIdx, mesh->lodCount);
            if (collectBounds) {
                debugDraw_->AddBox(world, mesh->boundsMin, mesh->boundsMax, {0.15f, 1.05f, 0.30f, 1.0f}, true);
                debugDraw_->AddSphere(worldCenter, worldRadius, {0.15f, 0.85f, 1.10f, 0.70f}, 16, true);
            }
            if (collectSkeleton && skin) {
                emitDebugSkeleton(*debugDraw_, *skin, transform, 0.06f, 0.025f);
            }
#endif
        }
        const bool receiveShadow = shadow ? shadow->receive : false;
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((cascadeMask & (1u << c)) != 0u) {
                std::uint32_t shadowLodIdx = lodIdx;
                if (!receiveShadow && mesh->lodCount > 1u) {
                    if (c == FarShadowSlot) {
                        shadowLodIdx = mesh->lodCount - 1u;
                    } else if (c > 0u) {
                        shadowLodIdx = std::min(lodIdx + c, mesh->lodCount - 1u);
                    }
                }
                const detail3d::MeshLodRange& shadowLod = mesh->lods[shadowLodIdx];
                cascadeRefs_[c].push_back(
                    {drawBaseVertex, shadowLod.baseIndex, shadowLod.indexCount, objIdx, 0.0f, useSkinning});
                shadowTriangles += shadowLod.indexCount / 3u;
            }
        }
        if (localShadowMask != 0u) {
            const detail3d::MeshLodRange& localShadowLod = mesh->lods[lodIdx];
            for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
                if ((localShadowMask & (1u << s)) != 0u) {
                    localShadowRefs_[s].push_back({drawBaseVertex, localShadowLod.baseIndex,
                        localShadowLod.indexCount, objIdx, 0.0f, useSkinning});
                    shadowTriangles += localShadowLod.indexCount / 3u;
                }
            }
        }
    }

    const bool hasAnyViewmodelInput = !viewmodelObjects.empty() || !viewmodelParticles.empty();
    const float vmNear = std::max(viewmodelSettings.nearPlane, 0.005f);
    const float vmFar = std::max(viewmodelSettings.farPlane, vmNear + 0.5f);
    const float vmFov = std::clamp(viewmodelSettings.fovYRadians, 0.25f, 2.2f);
    Mat4 vmProj = proj;
    Mat4 vmViewProj = viewProj;
    Mat4 vmInvViewProj = invViewProj;
    if (hasAnyViewmodelInput) {
        vmProj = Mat4PerspectiveRH_ZO(vmFov, aspect, vmNear, vmFar);
        vmViewProj = vmProj * view;
        vmInvViewProj = Mat4Inverse(vmViewProj);
    }

    lastView_ = view;
    lastInvView_ = Mat4Inverse(view);
    lastProj_ = proj;
    lastVmProj_ = vmProj;
    lastLight_ = light;

    if (!viewmodelObjects.empty()) {
        const FrustumPlanes vmFrustum = ExtractFrustumPlanes(vmViewProj);

        for (const Object3D& obj : viewmodelObjects) {
            const GpuMesh* mesh = resources_->FindMesh(obj.Mesh());
            if (!mesh) {
                assert(false && "3D viewmodel object references an invalid or unregistered MeshHandle");
                continue;
            }

            ObjectGeometry geometry;
            if (!BuildObjectGeometry(obj, *mesh, obj.transform, geometry)) {
                continue;
            }
            const auto& [world, normalMat, worldCenter, worldRadius, skin] = geometry;
            const bool useSkinning = skin != nullptr;

            if (!SphereIntersectsFrustum(vmFrustum, worldCenter, worldRadius)) {
                continue;
            }

            std::uint32_t drawBaseVertex = mesh->baseVertex;
            if (useSkinning) {
                if (!skinningPass_) {
                    skinningPass_ = std::make_unique<SkinningPass3D>(gpu_, pool_.Get());
                }
                drawBaseVertex = skinningPass_->QueueSkinning(*mesh, skin->skinMatrices, skin->jointCount);
            }

            const Material* mat = obj.material.get();
            const Shadow* shadow = obj.GetExtension<Shadow>();
            if (!shadow && mat) {
                shadow = mat->GetExtension<Shadow>();
            }
            const std::uint32_t objIdx = activeObjectCount++;
            mappedObjects[objIdx] = packObjectData(obj, world, normalMat, mat, shadow);
#ifndef NDEBUG
            packDebugObjectMeta(mappedObjects[objIdx], obj, objIdx, 0u, mesh->lodCount);
            if (collectSkeleton && skin) {
                if (!viewmodelDebugDraw_) {
                    viewmodelDebugDraw_ = std::make_unique<DebugDraw3D>(gpu_, msaaSamples_);
                }
                emitDebugSkeleton(*viewmodelDebugDraw_, *skin, obj.transform, 0.03f, 0.015f);
            }
#endif

            ++visibleCount;
            const detail3d::MeshLodRange& vmLod = mesh->lods[0];
            viewmodelRefs_.push_back(
                {drawBaseVertex, vmLod.baseIndex, vmLod.indexCount, objIdx,
                 LengthSq(worldCenter - camera.position), useSkinning});
            renderedTriangles += vmLod.indexCount / 3u;
        }
    }

    // 2. Group per-pass refs by vertex source/mesh and write compact 4-byte instance indirection indices.
    std::size_t totalInstanceEntries = cameraRefs_.size() + viewmodelRefs_.size();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        totalInstanceEntries += cascadeRefs_[c].size();
    }
    for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
        totalInstanceEntries += localShadowRefs_[s].size();
    }
    if (totalInstanceEntries > 0) {
        if (instanceIndices_.EnsureCapacity(gpu_, static_cast<std::uint32_t>(totalInstanceEntries), 256,
            "Create 3D instance index structured buffer")) {
            frameSetsDirty_.fill(true);
        }
    }
    std::uint32_t* mappedIndices = instanceIndices_.FramePtr(preparedFrameSlot_);
    std::uint32_t writeCursor = 0;

    const auto buildBatches = [&](std::vector<InstanceRef>& refs, std::vector<InstanceBatch>& outBatches,
        bool sortFrontToBack) {
        if (refs.empty()) {
            return;
        }
        std::sort(refs.begin(), refs.end(), [](const InstanceRef& a, const InstanceRef& b) noexcept {
            if (a.isSkinned != b.isSkinned) {
                return !a.isSkinned;
            }
            if (a.baseIndex != b.baseIndex) {
                return a.baseIndex < b.baseIndex;
            }
            if (a.baseVertex != b.baseVertex) {
                return a.baseVertex < b.baseVertex;
            }
            return a.indexCount < b.indexCount;
        });
        std::size_t i = 0;
        while (i < refs.size()) {
            const InstanceRef& key = refs[i];
            const std::uint32_t batchStart = writeCursor;
            float minDistSq = refs[i].distSq;
            while (i < refs.size() && refs[i].isSkinned == key.isSkinned && refs[i].baseVertex == key.baseVertex &&
                refs[i].baseIndex == key.baseIndex && refs[i].indexCount == key.indexCount) {
                minDistSq = std::min(minDistSq, refs[i].distSq);
                mappedIndices[writeCursor++] = refs[i].objectIndex;
                ++i;
            }
            outBatches.push_back({
                key.baseVertex,
                key.baseIndex,
                key.indexCount,
                batchStart,
                writeCursor - batchStart,
                minDistSq,
                key.isSkinned,
            });
        }
        if (sortFrontToBack && outBatches.size() > 1u) {
            std::sort(outBatches.begin(), outBatches.end(),
                [](const InstanceBatch& a, const InstanceBatch& b) noexcept {
                    return a.minDistSq < b.minDistSq;
                });
        }
    };

    buildBatches(cameraRefs_, cameraBatches_, true);
    buildBatches(viewmodelRefs_, viewmodelBatches_, true);
    std::uint32_t totalShadowDraws = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        buildBatches(cascadeRefs_[c], cascadeBatches_[c], false);
        totalShadowDraws += static_cast<std::uint32_t>(cascadeBatches_[c].size());
    }
    for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
        buildBatches(localShadowRefs_[s], localShadowBatches_[s], false);
        totalShadowDraws += static_cast<std::uint32_t>(localShadowBatches_[s].size());
    }

    // 4. Upload SceneConstants with pre-linearized colors & sun disc cosines.
    const Vec3 linLightCol = SrgbToLinearVec3({light.color.r, light.color.g, light.color.b});
    const Vec3 linSkyZenith = SrgbToLinearVec3(
        {atmosphere_.skyZenithColor.r, atmosphere_.skyZenithColor.g, atmosphere_.skyZenithColor.b});
    const Vec3 linSkyHorizon = SrgbToLinearVec3(
        {atmosphere_.skyHorizonColor.r, atmosphere_.skyHorizonColor.g, atmosphere_.skyHorizonColor.b});
    const Vec3 linGroundHorizon = SrgbToLinearVec3(
        {atmosphere_.groundHorizonColor.r, atmosphere_.groundHorizonColor.g, atmosphere_.groundHorizonColor.b});
    const Vec3 linCloudCol = SrgbToLinearVec3(
        {atmosphere_.cloudColor.r, atmosphere_.cloudColor.g, atmosphere_.cloudColor.b});
    const Vec3 linCloudShadowCol = SrgbToLinearVec3(
        {atmosphere_.cloudShadowColor.r, atmosphere_.cloudShadowColor.g, atmosphere_.cloudShadowColor.b});
    const Vec3 linFogCol = SrgbToLinearVec3(
        {atmosphere_.fogColor.r, atmosphere_.fogColor.g, atmosphere_.fogColor.b});

    const float sunRadiusRad = std::max(atmosphere_.sunDiscRadius, 0.004f);
    const float sunDiscCosInner = std::cos(sunRadiusRad);
    const float sunDiscCosOuter = std::cos(sunRadiusRad * 1.45f);

    GpuSceneConstants sceneData{};
    {
        sceneData.view = view;
        sceneData.viewProj = viewProj;
        sceneData.invViewProj = invViewProj;
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            sceneData.cascadeViewProj[c] = shadowState.viewProj[c];
        }
        if (shadowsEnabled) {
            sceneData.cascadeSplits = {
                shadowState.splits[0],
                shadowState.splits[1],
                shadowState.splits[2],
                0.0f,
            };
            sceneData.cascadeTexelSizes = {
                shadowState.texelWorldSizes[0],
                shadowState.texelWorldSizes[1],
                shadowState.texelWorldSizes[2],
                0.0f,
            };
            sceneData.cascadeInvSizes = {
                1.0f / static_cast<float>(shadowSizes[0]),
                1.0f / static_cast<float>(shadowSizes[1]),
                1.0f / static_cast<float>(shadowSizes[2]),
                shadowState.cascade0ZSpan,
            };
            sceneData.farShadowParams = {
                shadowState.texelWorldSizes[FarShadowSlot],
                1.0f / static_cast<float>(shadowSizes[FarShadowSlot]),
                shadowState.farMaxDistance,
                1.0f,
            };
        }
        sceneData.cascadeTexelSizes.w = (textureFilter_ == TextureFilter3D::Nearest) ? 1.0f : 0.0f;
        sceneData.cameraPosAndLightCount = {
            camera.position.x, camera.position.y, camera.position.z, static_cast<float>(lightCount)};
        sceneData.lightDirAndPower = {
            shadowState.toLightDir.x, shadowState.toLightDir.y, shadowState.toLightDir.z, light.intensity};
        sceneData.lightColorAndSunPower = {
            linLightCol.x, linLightCol.y, linLightCol.z, atmosphere_.sunDiscIntensity};
        sceneData.iblParams = {
            light.iblIntensity,
            static_cast<float>(PrefilterMipCount - 1u),
            sunDiscCosOuter,
            atmosphere_.fogStart,
        };
        sceneData.skyZenithAndFogDensity = {
            linSkyZenith.x, linSkyZenith.y, linSkyZenith.z, atmosphere_.fogDensity};
        sceneData.skyHorizonAndInvW = {
            linSkyHorizon.x, linSkyHorizon.y, linSkyHorizon.z, 1.0f / static_cast<float>(viewport.width)};
        sceneData.groundHorizonAndInvH = {
            linGroundHorizon.x, linGroundHorizon.y, linGroundHorizon.z, 1.0f / static_cast<float>(viewport.height)};
        sceneData.featureFlags = {
            ssao_.enabled ? 1.0f : 0.0f,
            sunDiscCosInner,
            atmosphere_.cloudCoverage,
            atmosphere_.cloudScale,
        };
#ifndef NDEBUG
        const bool isOverlayDebugMode =
            debugView_ == DebugViewMode::Collision ||
            debugView_ == DebugViewMode::BoundingBoxes ||
            debugView_ == DebugViewMode::Skeleton;
        const bool isOverdrawMode = (debugView_ == DebugViewMode::Overdraw);
        const float debugViewFloat = (isOverlayDebugMode || isOverdrawMode)
            ? 0.0f
            : static_cast<float>(debugView_);

        if (collectCollision) {
            if (const Physics* phys = debugPhysics_ ? debugPhysics_ : Physics::ActiveDebugInstance()) {
                phys->CollectDebugColliders(debugColliders_, camera.position, 120.0f);
                for (const DebugColliderShape& col : debugColliders_) {
                    Vec4 color{0.18f, 1.05f, 0.32f, 1.0f}; // Static default: green
                    if (col.isCharacter) {
                        color = {0.10f, 1.05f, 1.25f, 1.0f}; // Character virtual capsule: cyan
                    } else if (col.layer == ColliderLayer::Sensor) {
                        color = {1.15f, 0.20f, 1.15f, 1.0f}; // Sensor: magenta
                    } else if (col.layer == ColliderLayer::Ragdoll) {
                        color = {1.20f, 0.28f, 0.22f, 1.0f}; // Ragdoll: coral red
                    } else if (col.layer == ColliderLayer::CharacterOnly) {
                        color = {1.20f, 0.55f, 0.12f, 1.0f}; // CharacterOnly: orange
                    } else if (col.motionType == MotionType::Dynamic) {
                        color = col.isActive
                            ? Vec4{1.20f, 1.00f, 0.12f, 1.0f}   // Dynamic active: yellow
                            : Vec4{0.68f, 0.58f, 0.28f, 1.0f};  // Dynamic sleeping: muted amber
                    } else if (col.motionType == MotionType::Kinematic) {
                        color = {0.18f, 0.90f, 1.15f, 1.0f};    // Kinematic: cyan
                    }

                    switch (col.type) {
                    case DebugColliderShape::Type::Box:
                        debugDraw_->AddOrientedBox(col.position, col.params, col.rotation, color, true);
                        break;
                    case DebugColliderShape::Type::Sphere:
                        debugDraw_->AddSphere(col.position, col.params.x, color, 16, true);
                        break;
                    case DebugColliderShape::Type::Capsule:
                        debugDraw_->AddCapsule(col.position, col.params.y, col.params.x, col.rotation, color, 12, true);
                        break;
                    case DebugColliderShape::Type::WireSegment:
                        debugDraw_->AddDualDepthLine(col.position, col.params, color, 0.12f);
                        break;
                    }
                }
            }
        }
#else
        constexpr float debugViewFloat = 0.0f;
#endif
        sceneData.cloudColorAndPad = {linCloudCol.x, linCloudCol.y, linCloudCol.z, debugViewFloat};
        sceneData.cloudShadowColorAndPad = {linCloudShadowCol.x, linCloudShadowCol.y, linCloudShadowCol.z,
            vertexSnapGridX_};
        sceneData.fogColorAndWeight = {linFogCol.x, linFogCol.y, linFogCol.z, atmosphere_.fogColorWeight};
        sceneData.fogRangeAndHeight = {
            atmosphere_.fogEnd,
            atmosphere_.fogMaxOpacity,
            atmosphere_.fogHeightBase,
            atmosphere_.fogHeightFalloff,
        };
        sceneData.fogExtraParams = {
            atmosphere_.fogHeightDensity,
            atmosphere_.fogSunScatter,
            atmosphere_.fogHorizonHeight,
            vertexSnapGridY_,
        };

        sceneConstants_.Write(preparedFrameSlot_, sceneData, 0);
    }

    if (!viewmodelParticles.empty()) {
        Camera3D vmCamera = camera;
        vmCamera.fovYRadians = vmFov;
        vmCamera.nearPlane = vmNear;
        vmCamera.farPlane = vmFar;
        AtmosphereSettings vmAtmo = atmosphere_;
        vmAtmo.fogDensity = 0.0f;
        vmAtmo.fogMaxOpacity = 0.0f;
        viewmodelParticlePass_->PrepareFrame(preparedFrameSlot_, vmCamera, vmViewProj, vmAtmo, *resources_,
            viewmodelParticles);
    } else {
        viewmodelParticlePass_->PrepareFrame(preparedFrameSlot_, camera, vmViewProj, atmosphere_, *resources_, {});
    }

    const bool hasViewmodelParticles = (viewmodelParticlePass_->ActiveCount() > 0u);
    const bool hasViewmodelRender = !viewmodelBatches_.empty() || hasViewmodelParticles;
    if (hasViewmodelRender) {
        GpuSceneConstants vmSceneData = sceneData;
        vmSceneData.viewProj = vmViewProj;
        vmSceneData.invViewProj = vmInvViewProj;
        vmSceneData.featureFlags.x = 0.0f; // Disable world-depth SSAO on viewmodel.
        vmSceneData.cascadeSplits.w = 1.0f; // Bypass world-depth temporal shadow buffer.
        vmSceneData.skyZenithAndFogDensity.w = 0.0f;
        vmSceneData.fogRangeAndHeight.y = 0.0f;
        sceneConstants_.Write(preparedFrameSlot_, vmSceneData, 1);
    }

    SyncFrameDescriptorSet(preparedFrameSlot_);

    const HdrPassContext hdrCtx{
        .frameSlot = preparedFrameSlot_,
        .viewport = viewport,
        .camera = &camera,
        .view = view,
        .proj = proj,
        .viewProj = viewProj,
        .viewmodelProj = vmProj,
        .viewmodelViewProj = vmViewProj,
        .light = &light,
        .atmosphere = &atmosphere_,
        .hasViewmodel = hasViewmodelRender,
    };
    for (IHdrRenderPass3D* pass : customHdrPasses_) {
        pass->PrepareFrame(hdrCtx);
    }
    particlePass_->PrepareFrame(preparedFrameSlot_, camera, viewProj, atmosphere_, *resources_, particles);

    lastStats_ = {
        .totalObjects = static_cast<std::uint32_t>(objects.size() + viewmodelObjects.size()),
        .visibleObjects = visibleCount,
        .instancedDrawCalls = static_cast<std::uint32_t>(cameraBatches_.size() + viewmodelBatches_.size()),
        .shadowDrawCalls = totalShadowDraws,
        .renderedTriangles = renderedTriangles,
        .shadowTriangles = shadowTriangles,
        .localLightCount = lightCount,
        .particleCount = particlePass_->ActiveCount() + viewmodelParticlePass_->ActiveCount(),
        .skinnedDispatches = skinningPass_ ? skinningPass_->DispatchedMeshCount() : 0u,
        .skinnedVertices = skinningPass_ ? skinningPass_->DispatchedVertexCount() : 0u,
    };

    // =========================================================================
    // Pass 0: GPU Compute Skinning (runs once per frame for all geometry passes)
    // =========================================================================
    if (skinningPass_) {
        if (skinningPass_->DispatchedMeshCount() > 0u) {
            const ScopedGpuProfileScope gpuScope(gpu_, commands, "Compute Skinning");
            skinningPass_->UploadAndDispatch(commands, preparedFrameSlot_, *resources_);
        } else {
            skinningPass_->UploadAndDispatch(commands, preparedFrameSlot_, *resources_);
        }
    }

    const nri::VertexBufferDesc staticVb{.buffer = resources_->VertexBuffer(), .offset = 0, .stride = sizeof(Vertex3D)};
    const nri::VertexBufferDesc skinnedVb{
        .buffer = skinningPass_ ? skinningPass_->OutputVertexBuffer(preparedFrameSlot_) : nullptr,
        .offset = 0,
        .stride = sizeof(Vertex3D),
    };
    nri::Buffer* ib = resources_->IndexBuffer();

    const auto drawBatches = [&](std::span<const InstanceBatch> batches, std::uint32_t cascadeIndex) {
        core.CmdSetIndexBuffer(commands, *ib, 0, nri::IndexType::UINT32);
        bool vbBound = false;
        bool currentSkinned = false;
        for (const InstanceBatch& batch : batches) {
            if (!vbBound || batch.isSkinned != currentSkinned) {
                const nri::VertexBufferDesc& vbDesc = batch.isSkinned ? skinnedVb : staticVb;
                core.CmdSetVertexBuffers(commands, 0, &vbDesc, 1);
                vbBound = true;
                currentSkinned = batch.isSkinned;
            }
            const DrawRootConstants rc{batch.baseInstance, cascadeIndex};
            core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rc, .size = sizeof(rc)});
            core.CmdDrawIndexed(commands, {
                .indexNum = batch.indexCount,
                .instanceNum = batch.instanceCount,
                .baseIndex = batch.baseIndex,
                .baseVertex = static_cast<std::int32_t>(batch.baseVertex),
            });
        }
    };

    // =========================================================================
    // Pass 1: 3-Cascade CSM + Cached Far Shadow Map (D16_UNORM Depth-Only)
    // =========================================================================
    if (shadowsEnabled && shadowState.updateMask != 0u) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "Shadow Maps");
        shadowMap_->BeginCascades(commands, shadowState.updateMask);
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((shadowState.updateMask & (1u << c)) == 0u) {
                continue;
            }
            shadowMap_->BeginCascadePass(commands, c);
            if (!cascadeBatches_[c].empty()) {
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
                core.CmdSetPipeline(commands, *shadowPipeline_);
                core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = shadowSets_[preparedFrameSlot_]});
                drawBatches(cascadeBatches_[c], c);
            }
            shadowMap_->EndCascadePass(commands);
        }
        shadowMap_->EndCascades(commands, shadowState.updateMask);
    } else {
        shadowMap_->EnsureShaderReadState(commands);
    }

    // =========================================================================
    // Pass 1b: Dynamic Local Light Shadow Maps (Spot 1 slice / Point 6 faces)
    // =========================================================================
    if (shadowsEnabled && activeLocalShadowSlices > 0u) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "Local Shadows");
        localShadowMap_->BeginSlices(commands, activeLocalShadowSlices);
        for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
            localShadowMap_->BeginSlicePass(commands, s);
            if (!localShadowBatches_[s].empty()) {
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
                core.CmdSetPipeline(commands, *localShadowPipeline_);
                core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = shadowSets_[preparedFrameSlot_]});
                drawBatches(localShadowBatches_[s], s);
            }
            localShadowMap_->EndSlicePass(commands);
        }
        localShadowMap_->EndSlices(commands, activeLocalShadowSlices);
    } else {
        localShadowMap_->EnsureShaderReadState(commands);
    }

    // =========================================================================
    // Pass 2: MSAA Depth Pre-pass (Early-Z + SSAO)
    // =========================================================================
    {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "Depth Pre-pass");
        postProcessPass_->TransitionDepthForPrepass(commands);

        nri::RenderingDesc depthPass{};
        depthPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
        depthPass.depth.clearValue.depthStencil.depth = 1.0f;
        depthPass.depth.loadOp = nri::LoadOp::CLEAR;
        depthPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, depthPass);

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

        if (!cameraBatches_.empty()) {
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
            core.CmdSetPipeline(commands, *depthPrepassPipeline_);
            core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = shadowSets_[preparedFrameSlot_]});
            drawBatches(cameraBatches_, 0u);
        }

        core.CmdEndRendering(commands);
    }

    // =========================================================================
    // Pass 3: Half-Res SSAO + Separable Bilateral Blur (skipped when disabled)
    // =========================================================================
    if (ssao_.enabled) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "SSAO");
        postProcessPass_->ExecuteSsao(commands, preparedFrameSlot_, proj, ssao_);
    }

    // =========================================================================
    // Pass 3b: Full-Res Screen-Space Temporal Shadow Filtering (Raw + Resolve)
    // =========================================================================
    if (shadowsEnabled) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "Temporal Shadows");
        postProcessPass_->EnsureDepthInShaderRead(commands);
        TemporalShadowInput tsInput{};
        tsInput.view = view;
        tsInput.invView = lastInvView_;
        tsInput.proj = proj;
        tsInput.viewProj = viewProj;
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
            1.0f / static_cast<float>(shadowSizes[0]),
            1.0f / static_cast<float>(shadowSizes[1]),
            1.0f / static_cast<float>(shadowSizes[2]),
            shadowState.cascade0ZSpan,
        };
        tsInput.farShadowParams = {
            shadowState.texelWorldSizes[FarShadowSlot],
            1.0f / static_cast<float>(shadowSizes[FarShadowSlot]),
            shadowState.farMaxDistance,
            1.0f,
        };
        tsInput.toLightDir = shadowState.toLightDir;
        tsInput.cameraPos = camera.position;
        tsInput.sunMoving = shadowState.sunMoving;
        temporalShadowPass_->Execute(commands, preparedFrameSlot_, msaaSamples_ == 1, tsInput);
    } else {
        temporalShadowPass_->EnsureShaderReadState(commands);
    }

    if (presentPass_) {
        const ScopedGpuProfileScope gpuScope(gpu_, commands, "Post-processing");
        postProcessPass_->CapturePresentDepth(commands, preparedFrameSlot_, proj, false);
    }

    // =========================================================================
    // Pass 4: HDR MSAA PBR + LocalLights + SSAO + Skybox (+ Debug Wireframe)
    // =========================================================================
    {
        const ScopedGpuProfileScope geometryScope(gpu_, commands, "Geometry");
        postProcessPass_->TransitionForHdrPass(commands);

        nri::AttachmentDesc hdrColor{};
        hdrColor.descriptor = postProcessPass_->HdrMsaaRtv();
        hdrColor.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
        hdrColor.loadOp = nri::LoadOp::CLEAR;
        hdrColor.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc hdrPass{};
        hdrPass.colors = &hdrColor;
        hdrPass.colorNum = 1;
        hdrPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
        hdrPass.depth.loadOp = nri::LoadOp::LOAD;
        hdrPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, hdrPass);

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

        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *mainLayout_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = mainSets_[preparedFrameSlot_]});
        core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = materialTextureSet_});

        if (!cameraBatches_.empty()) {
#ifndef NDEBUG
            core.CmdSetPipeline(commands,
                debugView_ == DebugViewMode::Overdraw ? *overdrawPipeline_ : *mainPipeline_);
#else
            core.CmdSetPipeline(commands, *mainPipeline_);
#endif
            drawBatches(cameraBatches_, 0u);
        }

#ifndef NDEBUG
        const bool drawSkybox = (debugView_ != DebugViewMode::Overdraw && debugView_ != DebugViewMode::ObjectId);
        if (drawSkybox)
#endif
        {
            core.CmdSetPipeline(commands, *skyboxPipeline_);
            core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        }

#ifndef NDEBUG
        if (debugWireframe_ && !cameraBatches_.empty()) {
            const ScopedGpuProfileScope dbgScope(gpu_, commands, "Debug Overlay");
            core.CmdSetPipeline(commands, *wireframePipeline_);
            drawBatches(cameraBatches_, 0u);
        }
#endif

        if (!customHdrPasses_.empty()) {
            for (IHdrRenderPass3D* pass : customHdrPasses_) {
                const ScopedGpuProfileScope customScope(gpu_, commands, pass->DebugName());
                pass->DrawHdr(commands, hdrCtx);
            }
            core.CmdSetDescriptorPool(commands, *pool_);
        }
#ifndef NDEBUG
        const bool drawParticles = (debugView_ != DebugViewMode::Overdraw && debugView_ != DebugViewMode::ObjectId);
        if (drawParticles)
#endif
        {
            if (particlePass_->ActiveCount() > 0u) {
                const ScopedGpuProfileScope partScope(gpu_, commands, "Particles");
                particlePass_->Draw(commands, preparedFrameSlot_);
            } else {
                particlePass_->Draw(commands, preparedFrameSlot_);
            }
        }

#ifndef NDEBUG
        if (debugDraw_ && !debugDraw_->Empty()) {
            const ScopedGpuProfileScope dbgScope(gpu_, commands, "Debug Overlay");
            debugDraw_->Draw(commands, preparedFrameSlot_, viewProj);
        }
#endif

        core.CmdEndRendering(commands);
    }

    // =========================================================================
    // Pass 4b & 4c: Dedicated First-Person Viewmodel Depth Pre-pass + HDR Pass
    // =========================================================================
    if (hasViewmodelRender) {
        const ScopedGpuProfileScope vmScope(gpu_, commands, "Viewmodel");
        const nri::Viewport vp{
            .width = static_cast<float>(viewport.width),
            .height = static_cast<float>(viewport.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(viewport.width),
            .height = static_cast<nri::Dim_t>(viewport.height),
        };

        const bool hasVmBatches = !viewmodelBatches_.empty();
        if (hasVmBatches) {
            postProcessPass_->TransitionForViewmodelPrepass(commands);

            nri::RenderingDesc vmDepthPass{};
            vmDepthPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
            vmDepthPass.depth.clearValue.depthStencil.depth = 1.0f;
            vmDepthPass.depth.loadOp = nri::LoadOp::CLEAR;
            vmDepthPass.depth.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, vmDepthPass);

            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
            core.CmdSetPipeline(commands, *depthPrepassPipeline_);
            core.CmdSetDescriptorSet(commands,
                {.setIndex = 0, .descriptorSet = viewmodelShadowSets_[preparedFrameSlot_]});
            drawBatches(viewmodelBatches_, 0u);

            core.CmdEndRendering(commands);
        }

        // Pass 4c: Viewmodel HDR PBR (+ Debug Wireframe) + Viewmodel Particles
        {
            postProcessPass_->TransitionForViewmodelHdr(commands, hasVmBatches);

            nri::AttachmentDesc hdrColor{};
            hdrColor.descriptor = postProcessPass_->HdrMsaaRtv();
            hdrColor.loadOp = nri::LoadOp::LOAD;
            hdrColor.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc vmHdrPass{};
            vmHdrPass.colors = &hdrColor;
            vmHdrPass.colorNum = 1;
            vmHdrPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
            if (hasVmBatches) {
                vmHdrPass.depth.loadOp = nri::LoadOp::LOAD;
            } else {
                vmHdrPass.depth.clearValue.depthStencil.depth = 1.0f;
                vmHdrPass.depth.loadOp = nri::LoadOp::CLEAR;
            }
            vmHdrPass.depth.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, vmHdrPass);

            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);

            if (hasVmBatches) {
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *mainLayout_);
                core.CmdSetDescriptorSet(commands,
                    {.setIndex = 0, .descriptorSet = viewmodelMainSets_[preparedFrameSlot_]});
                core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = materialTextureSet_});
#ifndef NDEBUG
                core.CmdSetPipeline(commands,
                    debugView_ == DebugViewMode::Overdraw ? *overdrawPipeline_ : *mainPipeline_);
#else
                core.CmdSetPipeline(commands, *mainPipeline_);
#endif
                drawBatches(viewmodelBatches_, 0u);

#ifndef NDEBUG
                if (debugWireframe_) {
                    core.CmdSetPipeline(commands, *wireframePipeline_);
                    drawBatches(viewmodelBatches_, 0u);
                }
#endif
            }

            if (!customHdrPasses_.empty()) {
                HdrPassContext vmHdrCtx = hdrCtx;
                vmHdrCtx.proj = vmProj;
                vmHdrCtx.viewProj = vmViewProj;
                for (IHdrRenderPass3D* pass : customHdrPasses_) {
                    const ScopedGpuProfileScope customScope(gpu_, commands, pass->DebugName());
                    pass->DrawViewmodelHdr(commands, vmHdrCtx);
                }
                core.CmdSetDescriptorPool(commands, *pool_);
            }
            if (viewmodelParticlePass_->ActiveCount() > 0u) {
                const ScopedGpuProfileScope partScope(gpu_, commands, "Particles");
                viewmodelParticlePass_->Draw(commands, preparedFrameSlot_);
            } else {
                viewmodelParticlePass_->Draw(commands, preparedFrameSlot_);
            }
#ifndef NDEBUG
            if (viewmodelDebugDraw_ && !viewmodelDebugDraw_->Empty()) {
                const ScopedGpuProfileScope dbgScope(gpu_, commands, "Debug Overlay");
                viewmodelDebugDraw_->Draw(commands, preparedFrameSlot_, vmViewProj);
            }
#endif

            core.CmdEndRendering(commands);
        }

        if (presentPass_ && hasVmBatches) {
            const ScopedGpuProfileScope postScope(gpu_, commands, "Post-processing");
            postProcessPass_->CapturePresentDepth(commands, preparedFrameSlot_, vmProj, true);
        }
    }

    // =========================================================================
    // Pass 5, 6, 7: Optional Karis Resolve + Bloom + ToneMap
    // =========================================================================
    {
        const ScopedGpuProfileScope postScope(gpu_, commands, "Post-processing");
        postProcessPass_->ExecuteResolveAndBloom(commands, preparedFrameSlot_, postProcess_, presentPass_ != nullptr);
    }
    frameRendered_ = true;
}

void SceneRenderer3D::Draw(nri::CommandBuffer& commands, nri::Format colorFormat) {
    if (!frameRendered_) {
        return;
    }
    if (presentPass_) {
        const ScopedGpuProfileScope presentScope(gpu_, commands, presentPass_->DebugName());
        const PresentPassContext presentCtx{
            .frameSlot = preparedFrameSlot_,
            .offscreenSize = postProcessPass_->OffscreenSize(),
            .colorFormat = colorFormat,
            .ldrSrv = postProcessPass_->LdrSrv(),
            .ldrTexture = postProcessPass_->LdrTexture(),
            .linearDepthSrv = postProcessPass_->PresentDepthSrv(),
            .view = lastView_,
            .invView = lastInvView_,
            .proj = lastProj_,
            .viewmodelProj = lastVmProj_,
            .light = lastLight_,
            .atmosphere = atmosphere_,
        };
        presentPass_->DrawPresent(commands, presentCtx);
        return;
    }
    const ScopedGpuProfileScope postScope(gpu_, commands, "Post-processing");
    gpu_.Core().CmdSetDescriptorPool(commands, *pool_);
    postProcessPass_->DrawComposite(commands, preparedFrameSlot_, colorFormat);
}

} // namespace gck
