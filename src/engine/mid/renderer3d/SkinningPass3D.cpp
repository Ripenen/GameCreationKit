#include "mid/renderer3d/SkinningPass3D.hpp"

#include <SkinningCS.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace gck::detail3d {
namespace {

struct SkinDispatchConstants {
    std::uint32_t srcVertexOffset = 0;
    std::uint32_t srcWeightOffset = 0;
    std::uint32_t dstVertexOffset = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t boneOffset = 0;
    std::uint32_t boneCount = 0;
};

static_assert(sizeof(SkinDispatchConstants) == 24, "SkinDispatchConstants must match Skinning.hlsl");

} // namespace

SkinningPass3D::SkinningPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool) : gpu_(gpu) {
    const auto& core = gpu_.Core();

    const nri::DescriptorRangeDesc ranges[] = {
        {0, 3, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER},
        {0, 1, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER},
    };
    const nri::DescriptorSetDesc setDesc{0, ranges, 2};
    const nri::RootConstantDesc rootConst{0, sizeof(SkinDispatchConstants), nri::StageBits::COMPUTE_SHADER};
    const nri::PipelineLayoutDesc layoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &rootConst,
        .rootConstantNum = 1,
        .descriptorSets = &setDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::COMPUTE_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, layout_.Out(core)),
        "Create compute skinning pipeline layout");

    CheckNri(core.CreateComputePipeline(gpu_.Device(), {
        .pipelineLayout = layout_.Get(),
        .shader = {nri::StageBits::COMPUTE_SHADER, SkinningCS, sizeof(SkinningCS)},
    }, pipeline_.Out(core)), "Create compute skinning pipeline");

    CheckNri(core.AllocateDescriptorSets(*sharedPool, *layout_, 0, sets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate compute skinning descriptor sets");

    dispatches_.reserve(32);
    boneUploads_.reserve(16);
    boneLookup_.reserve(32);
}

void SkinningPass3D::ResetFrame() noexcept {
    dispatches_.clear();
    boneUploads_.clear();
    boneLookup_.clear();
    totalOutputVertices_ = 0;
    totalBoneCount_ = 0;
}

std::uint32_t SkinningPass3D::QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices,
    std::uint32_t jointCount) {
    const BonePaletteKey key{skinMatrices, jointCount};
    std::uint32_t boneOffset = 0;
    if (const auto it = boneLookup_.find(key); it != boneLookup_.end()) {
        boneOffset = it->second;
    } else {
        boneOffset = totalBoneCount_;
        boneLookup_.emplace(key, boneOffset);
        boneUploads_.push_back({skinMatrices, jointCount, boneOffset});
        totalBoneCount_ += jointCount;
    }

    const std::uint32_t dstVertexOffset = totalOutputVertices_;
    totalOutputVertices_ += mesh.vertexCount;
    dispatches_.push_back({
        .srcVertexOffset = mesh.baseVertex,
        .srcWeightOffset = mesh.baseSkinWeight,
        .dstVertexOffset = dstVertexOffset,
        .vertexCount = mesh.vertexCount,
        .boneOffset = boneOffset,
        .boneCount = jointCount,
    });
    return dstVertexOffset;
}

void SkinningPass3D::EnsureBoneCapacity(std::uint32_t requiredBones) {
    if (boneRing_.EnsureCapacity(gpu_, requiredBones, 256, "Create compute skinning bone buffer")) {
        descriptorsDirty_.fill(true);
    }
}

void SkinningPass3D::EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices) {
    if (requiredVertices <= outputVertexCapacity_[frameSlot]) {
        return;
    }

    std::uint32_t newCapacity = outputVertexCapacity_[frameSlot] ? outputVertexCapacity_[frameSlot] : 4096;
    while (newCapacity < requiredVertices) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredVertices;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(Vertex3D);
    auto usage = nri::BufferUsageBits::VERTEX | nri::BufferUsageBits::SHADER_RESOURCE_STORAGE;
    const bool dxr = core.GetDeviceDesc(gpu_.Device()).tiers.rayTracing >= 2;
    if (dxr) usage |= nri::BufferUsageBits::SHADER_RESOURCE | nri::BufferUsageBits::ACCELERATION_STRUCTURE_BUILD_INPUT;
    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
        {
            .size = bytes,
            .structureStride = sizeof(Vertex3D),
            .usage = usage,
        }, newBuffer.Out(core)), "Create compute skinning output vertex buffer");

    NriDescriptor newUav;
    CheckNri(core.CreateBufferView({
        .buffer = newBuffer.Get(),
        .type = nri::BufferView::STORAGE_STRUCTURED_BUFFER,
        .offset = 0,
        .size = bytes,
        .structureStride = sizeof(Vertex3D),
    }, newUav.Out(core)), "Create compute skinning output vertex UAV");

    if (dxr) {
        NriDescriptor srv;
        CheckNri(core.CreateBufferView({newBuffer.Get(), nri::BufferView::STRUCTURED_BUFFER, 0, bytes,
            nri::Format::UNKNOWN, sizeof(Vertex3D)}, srv.Out(core)), "Create skinned DXR vertex SRV");
        if (outputVertexSrvs_[frameSlot]) gpu_.DeferRelease(std::move(outputVertexSrvs_[frameSlot]));
        outputVertexSrvs_[frameSlot] = std::move(srv);
    }
    if (outputVertexUavs_[frameSlot]) {
        gpu_.DeferRelease(std::move(outputVertexUavs_[frameSlot]));
    }
    if (outputVertexBuffers_[frameSlot]) {
        gpu_.DeferRelease(std::move(outputVertexBuffers_[frameSlot]));
    }

    outputVertexUavs_[frameSlot] = std::move(newUav);
    outputVertexBuffers_[frameSlot] = std::move(newBuffer);
    outputVertexCapacity_[frameSlot] = newCapacity;
    outputAccess_[frameSlot] = {nri::AccessBits::NONE, nri::StageBits::NONE};
    descriptorsDirty_[frameSlot] = true;
}

void SkinningPass3D::UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot,
    const ResourceStore3D& resources, bool forDxr) {
    if (dispatches_.empty() || totalOutputVertices_ == 0 || totalBoneCount_ == 0) {
        return;
    }

    EnsureBoneCapacity(totalBoneCount_);
    EnsureOutputVertexCapacity(frameSlot, totalOutputVertices_);

    Mat4* dstBones = boneRing_.FramePtr(frameSlot);
    for (const BoneUploadEntry& upload : boneUploads_) {
        std::memcpy(dstBones + upload.boneOffset, upload.srcMatrices,
            static_cast<std::size_t>(upload.jointCount) * sizeof(Mat4));
    }

    const auto& core = gpu_.Core();
    const std::uint64_t resRev = resources.BufferRevision();
    if (descriptorsDirty_[frameSlot] || boundResourceRevision_[frameSlot] != resRev) {
        const nri::Descriptor* srvs[3] = {
            resources.VertexBufferSrv(),
            resources.SkinWeightBufferSrv(),
            boneRing_.View(frameSlot),
        };
        const nri::Descriptor* uav = outputVertexUavs_[frameSlot].Get();
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 0, .descriptors = srvs, .descriptorNum = 3},
            {.descriptorSet = sets_[frameSlot], .rangeIndex = 1, .descriptors = &uav, .descriptorNum = 1},
        };
        core.UpdateDescriptorRanges(updates, 2);
        boundResourceRevision_[frameSlot] = resRev;
        descriptorsDirty_[frameSlot] = false;
    }

    const nri::BufferBarrierDesc preBarrier{
        .buffer = outputVertexBuffers_[frameSlot].Get(),
        .before = outputAccess_[frameSlot],
        .after = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
    };
    core.CmdBarrier(commands, {.buffers = &preBarrier, .bufferNum = 1});

    core.CmdSetPipelineLayout(commands, nri::BindPoint::COMPUTE, *layout_);
    core.CmdSetPipeline(commands, *pipeline_);
    core.CmdSetDescriptorSet(commands, {
        .setIndex = 0,
        .descriptorSet = sets_[frameSlot],
        .bindPoint = nri::BindPoint::COMPUTE,
    });

    for (const DispatchEntry& entry : dispatches_) {
        const SkinDispatchConstants rc{
            .srcVertexOffset = entry.srcVertexOffset,
            .srcWeightOffset = entry.srcWeightOffset,
            .dstVertexOffset = entry.dstVertexOffset,
            .vertexCount = entry.vertexCount,
            .boneOffset = entry.boneOffset,
            .boneCount = entry.boneCount,
        };
        core.CmdSetRootConstants(commands, {
            .rootConstantIndex = 0,
            .data = &rc,
            .size = sizeof(rc),
            .bindPoint = nri::BindPoint::COMPUTE,
        });
        core.CmdDispatch(commands, {(entry.vertexCount + 63u) / 64u, 1u, 1u});
    }

    outputAccess_[frameSlot] = forDxr
        ? nri::AccessStage{nri::AccessBits::SHADER_RESOURCE,
            nri::StageBits::ACCELERATION_STRUCTURE | nri::StageBits::FRAGMENT_SHADER}
        : nri::AccessStage{nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER};
    const nri::BufferBarrierDesc postBarrier{
        .buffer = outputVertexBuffers_[frameSlot].Get(),
        .before = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
        .after = outputAccess_[frameSlot],
    };
    core.CmdBarrier(commands, {.buffers = &postBarrier, .bufferNum = 1});
}

} // namespace gck::detail3d
