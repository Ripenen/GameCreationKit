#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace gck::detail3d {

// Lazy-initialized GPU compute skinning pass.
// Reads bind-pose Vertex3D + SkinVertexWeights + per-frame bone matrices and writes
// transformed Vertex3D into per-frame vertex buffers shared by shadow, pre-pass, and HDR passes.
class SkinningPass3D final {
public:
    explicit SkinningPass3D(GpuContext& gpu);
    ~SkinningPass3D();

    SkinningPass3D(const SkinningPass3D&) = delete;
    SkinningPass3D& operator=(const SkinningPass3D&) = delete;

    void ResetFrame() noexcept;

    // Queues one skinned mesh draw for the current frame (deduplicates shared bone palettes)
    // and returns the output vertex offset inside OutputVertexBuffer(frameSlot).
    std::uint32_t QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices, std::uint32_t jointCount);

    void UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot, const ResourceStore3D& resources);

    nri::Buffer* OutputVertexBuffer(std::uint32_t frameSlot) const noexcept {
        return outputVertexBuffers_[frameSlot].Get();
    }
    std::uint32_t DispatchedMeshCount() const noexcept {
        return static_cast<std::uint32_t>(dispatches_.size());
    }
    std::uint32_t DispatchedVertexCount() const noexcept { return totalOutputVertices_; }

private:
    struct DispatchEntry {
        std::uint32_t srcVertexOffset = 0;
        std::uint32_t srcWeightOffset = 0;
        std::uint32_t dstVertexOffset = 0;
        std::uint32_t vertexCount = 0;
        std::uint32_t boneOffset = 0;
        std::uint32_t boneCount = 0;
    };

    struct BoneUploadEntry {
        const Mat4* srcMatrices = nullptr;
        std::uint32_t jointCount = 0;
        std::uint32_t boneOffset = 0;
    };

    void EnsureBoneCapacity(std::uint32_t requiredBones);
    void EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices);

    GpuContext& gpu_;
    NriPipelineLayout layout_;
    NriPipeline pipeline_;
    NriDescriptorPool pool_;
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> sets_{};

    // Persistently mapped bone palette buffer (FramesInFlight slices)
    NriBuffer boneBuffer_;
    std::uint8_t* boneMapped_ = nullptr;
    std::uint32_t boneCapacity_ = 0;
    std::uint64_t boneFrameStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> boneViews_{};

    // Per-frame output vertex buffers written by compute and read as VERTEX_BUFFER
    std::array<NriBuffer, GpuContext::FramesInFlight> outputVertexBuffers_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> outputVertexUavs_{};
    std::array<std::uint32_t, GpuContext::FramesInFlight> outputVertexCapacity_{};
    std::array<bool, GpuContext::FramesInFlight> outputInitialized_{};

    std::array<std::uint64_t, GpuContext::FramesInFlight> boundResourceRevision_{};
    std::array<bool, GpuContext::FramesInFlight> descriptorsDirty_{{true, true}};

    // Reusable per-frame scratch arrays (zero heap allocations after warmup)
    std::vector<DispatchEntry> dispatches_;
    std::vector<BoneUploadEntry> boneUploads_;
    std::uint32_t totalOutputVertices_ = 0;
    std::uint32_t totalBoneCount_ = 0;
};

} // namespace gck::detail3d
