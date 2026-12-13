#include "mid/renderer3d/LightCullingPass3D.hpp"

#include <LightCullMsaaCS.hpp>
#include <LightCullSingleCS.hpp>

#include <algorithm>

namespace gck::detail3d {

LightCullingPass3D::LightCullingPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool)
    : gpu_(gpu) {
    const auto& core = gpu_.Core();

    const nri::DescriptorRangeDesc ranges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER},
        {0, 1, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER},
        {1, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER},
        {0, 1, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER},
    };
    const nri::DescriptorSetDesc setDesc{0, ranges, 4};
    const nri::PipelineLayoutDesc layoutDesc{
        .descriptorSets = &setDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::COMPUTE_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, layout_.Out(core)),
        "Create Forward+ light culling pipeline layout");

    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = layout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, LightCullMsaaCS, sizeof(LightCullMsaaCS)},
    }, msaaPipeline_.Out(core)), "Create Forward+ MSAA light culling pipeline");

    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = layout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, LightCullSingleCS, sizeof(LightCullSingleCS)},
    }, singlePipeline_.Out(core)), "Create Forward+ single-sample light culling pipeline");

    CheckNri(core.AllocateDescriptorSets(*sharedPool, *layout_, 0, sets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate Forward+ light culling descriptor sets");

    constants_.Init(gpu_, "Forward+ light culling constant buffer");
    EnsureTargets({LightCullTileSize, LightCullTileSize});
}

bool LightCullingPass3D::EnsureTargets(WindowSize viewport) {
    const std::uint32_t tileCountX =
        std::max<std::uint32_t>((viewport.width + LightCullTileSize - 1u) / LightCullTileSize, 1u);
    const std::uint32_t tileCountY =
        std::max<std::uint32_t>((viewport.height + LightCullTileSize - 1u) / LightCullTileSize, 1u);
    const std::uint32_t requiredTiles = tileCountX * tileCountY;
    if (requiredTiles <= allocatedTileCount_ && tileMaskBuffers_[0]) {
        return false;
    }

    const auto& core = gpu_.Core();
    const std::uint64_t totalWords = static_cast<std::uint64_t>(requiredTiles) * LightCullTileWords;
    const std::uint64_t bytes = totalWords * sizeof(std::uint32_t);

    for (std::uint32_t f = 0; f < GpuContext::FramesInFlight; ++f) {
        NriBuffer newBuffer;
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {
                .size = bytes,
                .structureStride = sizeof(std::uint32_t),
                .usage = nri::BufferUsageBits::SHADER_RESOURCE | nri::BufferUsageBits::SHADER_RESOURCE_STORAGE,
            }, newBuffer.Out(core)), "Create Forward+ tile light mask buffer");

        NriDescriptor newUav;
        CheckNri(core.CreateBufferView({
            .buffer = newBuffer.Get(),
            .type = nri::BufferView::STORAGE_STRUCTURED_BUFFER,
            .offset = 0,
            .size = bytes,
            .structureStride = sizeof(std::uint32_t),
        }, newUav.Out(core)), "Create Forward+ tile light mask UAV");

        NriDescriptor newSrv;
        CheckNri(core.CreateBufferView({
            .buffer = newBuffer.Get(),
            .type = nri::BufferView::STRUCTURED_BUFFER,
            .offset = 0,
            .size = bytes,
            .structureStride = sizeof(std::uint32_t),
        }, newSrv.Out(core)), "Create Forward+ tile light mask SRV");

        if (tileMaskUavs_[f]) gpu_.DeferRelease(std::move(tileMaskUavs_[f]));
        if (tileMaskSrvs_[f]) gpu_.DeferRelease(std::move(tileMaskSrvs_[f]));
        if (tileMaskBuffers_[f]) gpu_.DeferRelease(std::move(tileMaskBuffers_[f]));

        tileMaskUavs_[f] = std::move(newUav);
        tileMaskSrvs_[f] = std::move(newSrv);
        tileMaskBuffers_[f] = std::move(newBuffer);
        bufferInitialized_[f] = false;
    }

    allocatedTileCount_ = requiredTiles;
    descriptorsDirty_.fill(true);
    return true;
}

void LightCullingPass3D::Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize viewport,
    const Mat4& view, const Mat4& proj, std::uint32_t lightCount, bool singleSample,
    const nri::Descriptor* depthSrv, const nri::Descriptor* localLightsSrv) {
    if (lightCount == 0u || viewport.width == 0u || viewport.height == 0u || !depthSrv || !localLightsSrv) {
        return;
    }

    const std::uint32_t tileCountX = (viewport.width + LightCullTileSize - 1u) / LightCullTileSize;
    const std::uint32_t tileCountY = (viewport.height + LightCullTileSize - 1u) / LightCullTileSize;
    if (tileCountX == 0u || tileCountY == 0u) {
        return;
    }

    const auto& core = gpu_.Core();
    if (descriptorsDirty_[frameSlot] || boundDepthSrvs_[frameSlot] != depthSrv ||
        boundLightSrvs_[frameSlot] != localLightsSrv) {
        const nri::Descriptor* cbView = constants_.View(frameSlot);
        const nri::Descriptor* uav = tileMaskUavs_[frameSlot].Get();
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 1, .descriptors = &depthSrv, .descriptorNum = 1},
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 2, .descriptors = &localLightsSrv, .descriptorNum = 1},
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 3, .descriptors = &uav, .descriptorNum = 1},
        };
        core.UpdateDescriptorRanges(updates, 4);
        boundDepthSrvs_[frameSlot] = depthSrv;
        boundLightSrvs_[frameSlot] = localLightsSrv;
        descriptorsDirty_[frameSlot] = false;
    }

    const float invProj00 = (std::abs(proj.cols[0].x) > 1e-6f) ? (1.0f / proj.cols[0].x) : 1.0f;
    const float invProj11 = (std::abs(proj.cols[1].y) > 1e-6f) ? (1.0f / proj.cols[1].y) : 1.0f;
    const GpuLightCullConstants cb{
        .view = view,
        .projParams = {invProj00, invProj11, proj.cols[2].z, proj.cols[3].z},
        .screenParams = {viewport.width, viewport.height, tileCountX, tileCountY},
        .lightParams = {std::min(lightCount, MaxLocalLights), LightCullTileWords, 0u, 0u},
    };
    constants_.Write(frameSlot, cb);

    const nri::AccessStage beforeWrite = bufferInitialized_[frameSlot]
        ? nri::AccessStage{nri::AccessBits::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER}
        : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
    const nri::BufferBarrierDesc preBarrier{
        .buffer = tileMaskBuffers_[frameSlot].Get(),
        .before = beforeWrite,
        .after = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
    };
    core.CmdBarrier(commands, {.buffers = &preBarrier, .bufferNum = 1});

    core.CmdSetPipelineLayout(commands, nri::BindPoint::COMPUTE, *layout_);
    core.CmdSetPipeline(commands, singleSample ? *singlePipeline_ : *msaaPipeline_);
    core.CmdSetDescriptorSet(commands, {
        .setIndex = 0,
        .descriptorSet = sets_[frameSlot],
        .bindPoint = nri::BindPoint::COMPUTE,
    });
    core.CmdDispatch(commands, {tileCountX, tileCountY, 1u});

    const nri::BufferBarrierDesc postBarrier{
        .buffer = tileMaskBuffers_[frameSlot].Get(),
        .before = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
        .after = {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
    };
    core.CmdBarrier(commands, {.buffers = &postBarrier, .bufferNum = 1});
    bufferInitialized_[frameSlot] = true;
}

} // namespace gck::detail3d
