#include "mid/renderer3d/ScenePipelines3D.hpp"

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

namespace gck::detail3d {

ScenePipelines3D::ScenePipelines3D(GpuContext& gpu, std::uint8_t initialMsaaSamples,
    std::uint32_t maxMaterialTextures)
    : gpu_(gpu),
      maxMaterialTextures_(std::clamp(maxMaterialTextures, MinMaterialTextures, MaxMaterialTexturesLimit)) {
    CreateLayoutsAndPool();
    CreateShadowPipelines();
    RecreateMsaaPipelines(initialMsaaSamples);
}

void ScenePipelines3D::CreateLayoutsAndPool() {
    const auto& core = gpu_.Core();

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
        {13, 2, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorRangeDesc mainSet1Range{
        0, MaxMaterialTexturesLimit, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER,
        nri::DescriptorRangeBits::ARRAY | nri::DescriptorRangeBits::PARTIALLY_BOUND |
            nri::DescriptorRangeBits::VARIABLE_SIZED_ARRAY,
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
        .descriptorSetMaxNum = 104,
        .constantBufferMaxNum = 36,
        .textureMaxNum = MaxMaterialTexturesLimit + 216u,
        .storageTextureMaxNum = 16,
        .structuredBufferMaxNum = 68,
        .storageStructuredBufferMaxNum = 12,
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
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 1, &materialTextureSet_, 1, maxMaterialTextures_),
        "Allocate 3D material texture descriptor set");
}

void ScenePipelines3D::CreateShadowPipelines() {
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

void ScenePipelines3D::RecreateMsaaPipelines(std::uint8_t msaaSamples) {
    const auto& core = gpu_.Core();
    if (depthPrepassPipeline_) gpu_.DeferRelease(std::move(depthPrepassPipeline_));
    if (mainPipeline_) gpu_.DeferRelease(std::move(mainPipeline_));
    if (translucentPipeline_) gpu_.DeferRelease(std::move(translucentPipeline_));
    if (skyboxPipeline_) gpu_.DeferRelease(std::move(skyboxPipeline_));
#ifndef NDEBUG
    if (wireframePipeline_) gpu_.DeferRelease(std::move(wireframePipeline_));
    if (overdrawPipeline_) gpu_.DeferRelease(std::move(overdrawPipeline_));
#endif

    const nri::MultisampleDesc multisampleDesc{.sampleMask = nri::ALL, .sampleNum = msaaSamples};
    const nri::MultisampleDesc* multisample = (msaaSamples > 1) ? &multisampleDesc : nullptr;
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
            {nri::StageBits::VERTEX_SHADER, Scene3DVS, sizeof(Scene3DVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DPS, sizeof(Scene3DPS)},
        };
        const nri::ColorAttachmentDesc translucentHdr{
            .format = HdrFormat,
            .colorBlend = {.srcFactor = nri::BlendFactor::SRC_ALPHA,
                .dstFactor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA, .op = nri::BlendOp::ADD},
            .alphaBlend = {.srcFactor = nri::BlendFactor::ONE,
                .dstFactor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA, .op = nri::BlendOp::ADD},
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
                .colors = &translucentHdr,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, translucentPipeline_.Out(core)),
            "Create 3D translucent HDR PBR pipeline");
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

void ScenePipelines3D::SyncFrameDescriptors(std::uint32_t frameSlot, const FrameDescriptorBindings& b) {
    if (!frameSetsDirty_[frameSlot]) {
        return;
    }

    const nri::Descriptor* sceneTextures[5] = {
        b.shadowCascadeSrvs[0],
        b.irradianceSrv,
        b.prefilteredSrv,
        b.brdfLutSrv,
        b.ssaoSrv,
    };
    const nri::Descriptor* mainBuffers[2] = {b.localLightsSrv, b.instanceIndicesSrv};
    const nri::Descriptor* localLightExtra[2] = {b.localShadowMatricesSrv, b.tileLightMasksSrv};
    const nri::Descriptor* extraShadows[5] = {
        b.shadowCascadeSrvs[1],
        b.shadowCascadeSrvs[2],
        b.shadowCascadeSrvs[FarShadowSlot],
        b.temporalShadowSrv,
        b.localShadowArraySrv,
    };

    std::array<nri::UpdateDescriptorRangeDesc, 20> updates{};
    std::uint32_t cursor = 0;
    const auto appendPair = [&](nri::DescriptorSet* shadowSet, nri::DescriptorSet* mainSet,
                                const nri::Descriptor* const* cbView) {
        updates[cursor++] = {.descriptorSet = shadowSet, .rangeIndex = 0, .descriptors = cbView, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = shadowSet, .rangeIndex = 1, .descriptors = &b.objectsSrv, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = shadowSet, .rangeIndex = 2, .descriptors = &b.instanceIndicesSrv, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = shadowSet, .rangeIndex = 3, .descriptors = &b.localShadowMatricesSrv, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 0, .descriptors = cbView, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 1, .descriptors = &b.objectsSrv, .descriptorNum = 1};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 2, .descriptors = sceneTextures, .descriptorNum = 5};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 3, .descriptors = mainBuffers, .descriptorNum = 2};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 4, .descriptors = extraShadows, .descriptorNum = 5};
        updates[cursor++] = {.descriptorSet = mainSet, .rangeIndex = 5, .descriptors = localLightExtra, .descriptorNum = 2};
    };

    appendPair(shadowSets_[frameSlot], mainSets_[frameSlot], &b.worldSceneCb);
    appendPair(viewmodelShadowSets_[frameSlot], viewmodelMainSets_[frameSlot], &b.viewmodelSceneCb);

    gpu_.Core().UpdateDescriptorRanges(updates.data(), cursor);
    frameSetsDirty_[frameSlot] = false;
}

} // namespace gck::detail3d
