#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gck::detail3d {

// Lazy-initialized GPU compute skinning pass.
// Reads bind-pose Vertex3D + SkinVertexWeights + per-frame bone matrices and writes
// transformed Vertex3D into per-frame vertex buffers shared by shadow, pre-pass, and HDR passes.
class SkinningPass3D final {
public:
    SkinningPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool);
    ~SkinningPass3D() = default;

    SkinningPass3D(const SkinningPass3D&) = delete;
    SkinningPass3D& operator=(const SkinningPass3D&) = delete;

    void ResetFrame() noexcept;

    // Queues one skinned mesh draw for the current frame (deduplicates shared bone palettes)
    // and returns the output vertex offset inside OutputVertexBuffer(frameSlot).
    std::uint32_t QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices, std::uint32_t jointCount);

    void UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot, const ResourceStore3D& resources,
        bool forDxr = false);
    nri::Descriptor* OutputVertexSrv(std::uint32_t slot) const noexcept { return outputVertexSrvs_[slot].Get(); }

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

    struct BonePaletteKey {
        const Mat4* srcMatrices = nullptr;
        std::uint32_t jointCount = 0;
        bool operator==(const BonePaletteKey&) const noexcept = default;
    };

    struct BonePaletteKeyHash {
        std::size_t operator()(const BonePaletteKey& k) const noexcept {
            const std::size_t h1 = std::hash<const void*>{}(k.srcMatrices);
            const std::size_t h2 = std::hash<std::uint32_t>{}(k.jointCount);
            return h1 ^ (h2 * 0x9e3779b97f4a7c15ull + (h1 << 6) + (h1 >> 2));
        }
    };

    void EnsureBoneCapacity(std::uint32_t requiredBones);
    void EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices);

    GpuContext& gpu_;
    NriPipelineLayout layout_;
    NriPipeline pipeline_;
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> sets_{};

    // Persistently mapped bone palette buffer (FramesInFlight slices)
    MappedStructuredRingBuffer<Mat4> boneRing_;

    // Per-frame output vertex buffers written by compute and read by rasterization or DXR
    std::array<NriBuffer, GpuContext::FramesInFlight> outputVertexBuffers_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> outputVertexUavs_{};
    std::array<std::uint32_t, GpuContext::FramesInFlight> outputVertexCapacity_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> outputVertexSrvs_{};
    std::array<nri::AccessStage, GpuContext::FramesInFlight> outputAccess_{};

    std::array<std::uint64_t, GpuContext::FramesInFlight> boundResourceRevision_{};
    std::array<bool, GpuContext::FramesInFlight> descriptorsDirty_{{true, true}};

    // Reusable per-frame scratch arrays (zero heap allocations after warmup)
    std::vector<DispatchEntry> dispatches_;
    std::vector<BoneUploadEntry> boneUploads_;
    std::unordered_map<BonePaletteKey, std::uint32_t, BonePaletteKeyHash> boneLookup_;
    std::uint32_t totalOutputVertices_ = 0;
    std::uint32_t totalBoneCount_ = 0;
};

} // namespace gck::detail3d
