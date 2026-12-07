#include "mid/renderer3d/SkinningPass3D.hpp"

#include <SkinningCS.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>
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

SkinningPass3D::SkinningPass3D(GpuContext& gpu) : gpu_(gpu) {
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

    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = GpuContext::FramesInFlight,
        .structuredBufferMaxNum = GpuContext::FramesInFlight * 3,
        .storageStructuredBufferMaxNum = GpuContext::FramesInFlight,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)),
        "Create compute skinning descriptor pool");
    CheckNri(core.AllocateDescriptorSets(*pool_, *layout_, 0, sets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate compute skinning descriptor sets");

    dispatches_.reserve(32);
    boneUploads_.reserve(16);
}

SkinningPass3D::~SkinningPass3D() {
    if (boneMapped_ && boneBuffer_) {
        gpu_.Core().UnmapBuffer(*boneBuffer_);
        boneMapped_ = nullptr;
    }
}

void SkinningPass3D::ResetFrame() noexcept {
    dispatches_.clear();
    boneUploads_.clear();
    totalOutputVertices_ = 0;
    totalBoneCount_ = 0;
}

std::uint32_t SkinningPass3D::QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices,
    std::uint32_t jointCount) {
    std::uint32_t boneOffset = 0;
    bool found = false;
    for (const BoneUploadEntry& existing : boneUploads_) {
        if (existing.srcMatrices == skinMatrices && existing.jointCount == jointCount) {
            boneOffset = existing.boneOffset;
            found = true;
            break;
        }
    }
    if (!found) {
        boneOffset = totalBoneCount_;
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
    if (requiredBones <= boneCapacity_) {
        return;
    }
    if (boneBuffer_) {
        gpu_.WaitIdle();
    }

    std::uint32_t newCapacity = boneCapacity_ ? boneCapacity_ : 256;
    while (newCapacity < requiredBones) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredBones;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    const std::uint64_t srvAlign = std::max<std::uint64_t>(
        1, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.bufferShaderResourceOffset);
    const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(Mat4), srvAlign);
    const std::uint64_t newFrameStride = AlignUp(static_cast<std::uint64_t>(newCapacity) * sizeof(Mat4), frameAlign);
    const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalBytes,
            .structureStride = sizeof(Mat4),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create compute skinning bone buffer");

    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not persistently map compute skinning bone buffer");
    }

    std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
    try {
        for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
            CheckNri(core.CreateBufferView({
                .buffer = newBuffer.Get(),
                .type = nri::BufferView::STRUCTURED_BUFFER,
                .offset = newFrameStride * i,
                .size = static_cast<std::uint64_t>(newCapacity) * sizeof(Mat4),
                .structureStride = sizeof(Mat4),
            }, newViews[i].Out(core)), "Create compute skinning bone buffer view");
        }
    } catch (...) {
        core.UnmapBuffer(*newBuffer);
        throw;
    }

    if (boneMapped_ && boneBuffer_) {
        core.UnmapBuffer(*boneBuffer_);
        boneMapped_ = nullptr;
    }
    boneViews_ = std::move(newViews);
    boneBuffer_ = std::move(newBuffer);
    boneMapped_ = newMapped;
    boneCapacity_ = newCapacity;
    boneFrameStride_ = newFrameStride;
    descriptorsDirty_.fill(true);
}

void SkinningPass3D::EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices) {
    if (requiredVertices <= outputVertexCapacity_[frameSlot]) {
        return;
    }
    if (outputVertexBuffers_[frameSlot]) {
        gpu_.WaitIdle();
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
    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
        {
            .size = bytes,
            .structureStride = sizeof(Vertex3D),
            .usage = nri::BufferUsageBits::VERTEX | nri::BufferUsageBits::SHADER_RESOURCE_STORAGE,
        }, newBuffer.Out(core)), "Create compute skinning output vertex buffer");

    NriDescriptor newUav;
    CheckNri(core.CreateBufferView({
        .buffer = newBuffer.Get(),
        .type = nri::BufferView::STORAGE_STRUCTURED_BUFFER,
        .offset = 0,
        .size = bytes,
        .structureStride = sizeof(Vertex3D),
    }, newUav.Out(core)), "Create compute skinning output vertex UAV");

    outputVertexUavs_[frameSlot] = std::move(newUav);
    outputVertexBuffers_[frameSlot] = std::move(newBuffer);
    outputVertexCapacity_[frameSlot] = newCapacity;
    outputInitialized_[frameSlot] = false;
    descriptorsDirty_[frameSlot] = true;
}

void SkinningPass3D::UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot,
    const ResourceStore3D& resources) {
    if (dispatches_.empty() || totalOutputVertices_ == 0 || totalBoneCount_ == 0) {
        return;
    }

    EnsureBoneCapacity(totalBoneCount_);
    EnsureOutputVertexCapacity(frameSlot, totalOutputVertices_);

    auto* dstBones = reinterpret_cast<Mat4*>(boneMapped_ + boneFrameStride_ * frameSlot);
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
            boneViews_[frameSlot].Get(),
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

    const nri::AccessStage outputBefore = outputInitialized_[frameSlot]
        ? nri::AccessStage{nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER}
        : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
    const nri::BufferBarrierDesc preBarrier{
        .buffer = outputVertexBuffers_[frameSlot].Get(),
        .before = outputBefore,
        .after = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
    };
    core.CmdBarrier(commands, {.buffers = &preBarrier, .bufferNum = 1});

    core.CmdSetDescriptorPool(commands, *pool_);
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

    const nri::BufferBarrierDesc postBarrier{
        .buffer = outputVertexBuffers_[frameSlot].Get(),
        .before = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER},
        .after = {nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER},
    };
    core.CmdBarrier(commands, {.buffers = &postBarrier, .bufferNum = 1});
    outputInitialized_[frameSlot] = true;
}

} // namespace gck::detail3d
