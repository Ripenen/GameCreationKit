#include "mid/renderer3d/IblBaker.hpp"

#include <BrdfLutCS.hpp>
#include <IrradianceCubeCS.hpp>
#include <PrefilterCubeCS.hpp>

#include <algorithm>
#include <vector>

namespace gck::detail3d {

IblBaker::IblBaker(GpuContext& gpu) : gpu_(gpu) {
    const auto& core = gpu_.Core();

    const nri::RootConstantDesc iblBakeConst{0, sizeof(IblBakeConstants), nri::StageBits::COMPUTE_SHADER};
    const nri::DescriptorRangeDesc storageTexRange{
        0, 1, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER};
    const nri::DescriptorSetDesc storageTexSet{0, &storageTexRange, 1};
    const nri::PipelineLayoutDesc bakeLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &iblBakeConst,
        .rootConstantNum = 1,
        .descriptorSets = &storageTexSet,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::COMPUTE_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), bakeLayoutDesc, bakeLayout_.Out(core)),
        "Create IBL bake pipeline layout");

    constexpr std::uint32_t bakeSetCount = 1 + 1 + PrefilterMipCount;
    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = bakeSetCount,
        .storageTextureMaxNum = bakeSetCount,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)),
        "Create IBL bake descriptor pool");

    CheckNri(core.AllocateDescriptorSets(*pool_, *bakeLayout_, 0, &brdfBakeSet_, 1, 0),
        "Allocate IBL BRDF bake descriptor set");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bakeLayout_, 0, &irradianceBakeSet_, 1, 0),
        "Allocate IBL irradiance bake descriptor set");
    CheckNri(core.AllocateDescriptorSets(*pool_, *bakeLayout_, 0, prefilterBakeSets_.data(), PrefilterMipCount, 0),
        "Allocate IBL prefilter bake descriptor sets");

    // 1. BRDF LUT
    {
        nri::TextureDesc brdfDesc{};
        brdfDesc.type = nri::TextureType::TEXTURE_2D;
        brdfDesc.usage = nri::TextureUsageBits::SHADER_RESOURCE | nri::TextureUsageBits::SHADER_RESOURCE_STORAGE;
        brdfDesc.format = nri::Format::RG16_SFLOAT;
        brdfDesc.width = static_cast<nri::Dim_t>(BrdfLutSize);
        brdfDesc.height = static_cast<nri::Dim_t>(BrdfLutSize);
        brdfDesc.mipNum = 1;
        brdfDesc.layerNum = 1;
        brdfDesc.sampleNum = 1;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, brdfDesc,
            brdfLutTexture_.Out(core)), "Create IBL BRDF LUT texture");
        CheckNri(core.CreateTextureView({
            .texture = brdfLutTexture_.Get(),
            .type = nri::TextureView::STORAGE_TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, brdfLutUav_.Out(core)), "Create IBL BRDF LUT UAV");
        CheckNri(core.CreateTextureView({
            .texture = brdfLutTexture_.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, brdfLutSrv_.Out(core)), "Create IBL BRDF LUT SRV");
    }

    // 2. Diffuse irradiance cubemap
    {
        nri::TextureDesc irrDesc{};
        irrDesc.type = nri::TextureType::TEXTURE_2D;
        irrDesc.usage = nri::TextureUsageBits::SHADER_RESOURCE | nri::TextureUsageBits::SHADER_RESOURCE_STORAGE;
        irrDesc.format = HdrFormat;
        irrDesc.width = static_cast<nri::Dim_t>(IrradianceCubeSize);
        irrDesc.height = static_cast<nri::Dim_t>(IrradianceCubeSize);
        irrDesc.mipNum = 1;
        irrDesc.layerNum = 6;
        irrDesc.sampleNum = 1;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, irrDesc,
            irradianceTexture_.Out(core)), "Create IBL irradiance cubemap");
        CheckNri(core.CreateTextureView({
            .texture = irradianceTexture_.Get(),
            .type = nri::TextureView::STORAGE_TEXTURE_ARRAY,
            .mipNum = 1,
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        }, irradianceUav_.Out(core)), "Create IBL irradiance UAV");
        CheckNri(core.CreateTextureView({
            .texture = irradianceTexture_.Get(),
            .type = nri::TextureView::TEXTURE_CUBE,
            .mipNum = 1,
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        }, irradianceSrv_.Out(core)), "Create IBL irradiance cubemap SRV");
    }

    // 3. Prefiltered specular cubemap (5 roughness mip levels)
    {
        nri::TextureDesc preDesc{};
        preDesc.type = nri::TextureType::TEXTURE_2D;
        preDesc.usage = nri::TextureUsageBits::SHADER_RESOURCE | nri::TextureUsageBits::SHADER_RESOURCE_STORAGE;
        preDesc.format = HdrFormat;
        preDesc.width = static_cast<nri::Dim_t>(PrefilterCubeSize);
        preDesc.height = static_cast<nri::Dim_t>(PrefilterCubeSize);
        preDesc.mipNum = static_cast<nri::Dim_t>(PrefilterMipCount);
        preDesc.layerNum = 6;
        preDesc.sampleNum = 1;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, preDesc,
            prefilteredTexture_.Out(core)), "Create IBL prefiltered cubemap");
        for (std::uint32_t m = 0; m < PrefilterMipCount; ++m) {
            CheckNri(core.CreateTextureView({
                .texture = prefilteredTexture_.Get(),
                .type = nri::TextureView::STORAGE_TEXTURE_ARRAY,
                .mipOffset = static_cast<nri::Dim_t>(m),
                .mipNum = 1,
                .layerNum = 6,
                .planes = nri::PlaneBits::COLOR,
            }, prefilteredUavs_[m].Out(core)), "Create IBL prefiltered cubemap mip UAV");
        }
        CheckNri(core.CreateTextureView({
            .texture = prefilteredTexture_.Get(),
            .type = nri::TextureView::TEXTURE_CUBE,
            .mipNum = static_cast<nri::Dim_t>(PrefilterMipCount),
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        }, prefilteredSrv_.Out(core)), "Create IBL prefiltered cubemap SRV");
    }

    // Bind bake UAV descriptors
    const nri::Descriptor* brdfUav = brdfLutUav_.Get();
    const nri::Descriptor* irrUav = irradianceUav_.Get();
    std::array<const nri::Descriptor*, PrefilterMipCount> preUavs{};
    for (std::uint32_t m = 0; m < PrefilterMipCount; ++m) {
        preUavs[m] = prefilteredUavs_[m].Get();
    }

    std::vector<nri::UpdateDescriptorRangeDesc> updates;
    updates.reserve(bakeSetCount);
    updates.push_back({.descriptorSet = brdfBakeSet_, .rangeIndex = 0, .descriptors = &brdfUav, .descriptorNum = 1});
    updates.push_back({.descriptorSet = irradianceBakeSet_, .rangeIndex = 0, .descriptors = &irrUav, .descriptorNum = 1});
    for (std::uint32_t m = 0; m < PrefilterMipCount; ++m) {
        updates.push_back({
            .descriptorSet = prefilterBakeSets_[m],
            .rangeIndex = 0,
            .descriptors = &preUavs[m],
            .descriptorNum = 1,
        });
    }
    core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));

    // Compute pipelines
    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = bakeLayout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, BrdfLutCS, sizeof(BrdfLutCS)},
    }, brdfLutPipeline_.Out(core)), "Create IBL BRDF LUT compute pipeline");

    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = bakeLayout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, IrradianceCubeCS, sizeof(IrradianceCubeCS)},
    }, irradiancePipeline_.Out(core)), "Create IBL irradiance compute pipeline");

    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = bakeLayout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, PrefilterCubeCS, sizeof(PrefilterCubeCS)},
    }, prefilterPipeline_.Out(core)), "Create IBL prefilter compute pipeline");
}

void IblBaker::Bake(const AtmosphereSettings& atmosphere, bool includeBrdfLut) {
    const auto& core = gpu_.Core();
    gpu_.ExecuteImmediate([&](nri::CommandBuffer& cmd) {
        const nri::AccessLayoutStage beforeState = initialized_
            ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                  nri::StageBits::FRAGMENT_SHADER}
            : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE};
        constexpr nri::AccessLayoutStage uavState{
            nri::AccessBits::SHADER_RESOURCE_STORAGE,
            nri::Layout::SHADER_RESOURCE_STORAGE,
            nri::StageBits::COMPUTE_SHADER,
        };
        constexpr nri::AccessLayoutStage srvState{
            nri::AccessBits::SHADER_RESOURCE,
            nri::Layout::SHADER_RESOURCE,
            nri::StageBits::FRAGMENT_SHADER,
        };

        std::vector<nri::TextureBarrierDesc> preBarriers;
        preBarriers.reserve(3);
        if (includeBrdfLut) {
            preBarriers.push_back({
                .texture = brdfLutTexture_.Get(),
                .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = uavState,
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            });
        }
        preBarriers.push_back({
            .texture = irradianceTexture_.Get(),
            .before = beforeState,
            .after = uavState,
            .mipNum = 1,
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        });
        preBarriers.push_back({
            .texture = prefilteredTexture_.Get(),
            .before = beforeState,
            .after = uavState,
            .mipNum = static_cast<nri::Dim_t>(PrefilterMipCount),
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        });
        core.CmdBarrier(cmd, {
            .textures = preBarriers.data(),
            .textureNum = static_cast<std::uint32_t>(preBarriers.size()),
        });

        core.CmdSetDescriptorPool(cmd, *pool_);
        core.CmdSetPipelineLayout(cmd, nri::BindPoint::COMPUTE, *bakeLayout_);

        if (includeBrdfLut) {
            const IblBakeConstants c{
                .skyZenithAndSize = {atmosphere.skyZenithColor.r, atmosphere.skyZenithColor.g,
                    atmosphere.skyZenithColor.b, static_cast<float>(BrdfLutSize)},
                .skyHorizonAndRoughness = {atmosphere.skyHorizonColor.r, atmosphere.skyHorizonColor.g,
                    atmosphere.skyHorizonColor.b, 0.0f},
                .groundHorizonColor = {atmosphere.groundHorizonColor.r, atmosphere.groundHorizonColor.g,
                    atmosphere.groundHorizonColor.b, 0.0f},
            };
            core.CmdSetPipeline(cmd, *brdfLutPipeline_);
            core.CmdSetDescriptorSet(cmd, {.setIndex = 0, .descriptorSet = brdfBakeSet_, .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdSetRootConstants(cmd, {.rootConstantIndex = 0, .data = &c, .size = sizeof(c), .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdDispatch(cmd, {(BrdfLutSize + 7) / 8, (BrdfLutSize + 7) / 8, 1});
        }

        {
            const IblBakeConstants c{
                .skyZenithAndSize = {atmosphere.skyZenithColor.r, atmosphere.skyZenithColor.g,
                    atmosphere.skyZenithColor.b, static_cast<float>(IrradianceCubeSize)},
                .skyHorizonAndRoughness = {atmosphere.skyHorizonColor.r, atmosphere.skyHorizonColor.g,
                    atmosphere.skyHorizonColor.b, 0.0f},
                .groundHorizonColor = {atmosphere.groundHorizonColor.r, atmosphere.groundHorizonColor.g,
                    atmosphere.groundHorizonColor.b, 0.0f},
            };
            core.CmdSetPipeline(cmd, *irradiancePipeline_);
            core.CmdSetDescriptorSet(cmd, {.setIndex = 0, .descriptorSet = irradianceBakeSet_, .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdSetRootConstants(cmd, {.rootConstantIndex = 0, .data = &c, .size = sizeof(c), .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdDispatch(cmd, {(IrradianceCubeSize + 7) / 8, (IrradianceCubeSize + 7) / 8, 6});
        }

        core.CmdSetPipeline(cmd, *prefilterPipeline_);
        for (std::uint32_t m = 0; m < PrefilterMipCount; ++m) {
            const std::uint32_t mipSize = std::max<std::uint32_t>(PrefilterCubeSize >> m, 1u);
            const float roughness = static_cast<float>(m) / static_cast<float>(PrefilterMipCount - 1u);
            const IblBakeConstants c{
                .skyZenithAndSize = {atmosphere.skyZenithColor.r, atmosphere.skyZenithColor.g,
                    atmosphere.skyZenithColor.b, static_cast<float>(mipSize)},
                .skyHorizonAndRoughness = {atmosphere.skyHorizonColor.r, atmosphere.skyHorizonColor.g,
                    atmosphere.skyHorizonColor.b, roughness},
                .groundHorizonColor = {atmosphere.groundHorizonColor.r, atmosphere.groundHorizonColor.g,
                    atmosphere.groundHorizonColor.b, 0.0f},
            };
            core.CmdSetDescriptorSet(cmd, {.setIndex = 0, .descriptorSet = prefilterBakeSets_[m], .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdSetRootConstants(cmd, {.rootConstantIndex = 0, .data = &c, .size = sizeof(c), .bindPoint = nri::BindPoint::COMPUTE});
            core.CmdDispatch(cmd, {(mipSize + 7) / 8, (mipSize + 7) / 8, 6});
        }

        std::vector<nri::TextureBarrierDesc> postBarriers;
        postBarriers.reserve(3);
        if (includeBrdfLut) {
            postBarriers.push_back({
                .texture = brdfLutTexture_.Get(),
                .before = uavState,
                .after = srvState,
                .mipNum = 1,
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            });
        }
        postBarriers.push_back({
            .texture = irradianceTexture_.Get(),
            .before = uavState,
            .after = srvState,
            .mipNum = 1,
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        });
        postBarriers.push_back({
            .texture = prefilteredTexture_.Get(),
            .before = uavState,
            .after = srvState,
            .mipNum = static_cast<nri::Dim_t>(PrefilterMipCount),
            .layerNum = 6,
            .planes = nri::PlaneBits::COLOR,
        });
        core.CmdBarrier(cmd, {
            .textures = postBarriers.data(),
            .textureNum = static_cast<std::uint32_t>(postBarriers.size()),
        });
    });

    initialized_ = true;
}

} // namespace gck::detail3d
