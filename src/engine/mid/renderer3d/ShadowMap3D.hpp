#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>

namespace gck::detail3d {

// Manages 4 independent single-sample D16_UNORM depth-only shadow maps:
// - Slots [0..2]: 3 CSM cascades with per-cascade resolutions (e.g. 2048 / 1024 / 512)
// - Slot  [3]:    cached Far Shadow Map beyond CSM range (e.g. 1024)
class ShadowMap3D final {
public:
    explicit ShadowMap3D(GpuContext& gpu);
    ~ShadowMap3D() = default;

    ShadowMap3D(const ShadowMap3D&) = delete;
    ShadowMap3D& operator=(const ShadowMap3D&) = delete;

    // Resizes all shadow maps (each clamped to [256, 4096]). Returns true if recreated.
    bool Resize(const std::array<std::uint32_t, ShadowMapCount>& newSizes);
    std::array<std::uint32_t, ShadowMapCount> Sizes() const noexcept { return sizes_; }
    std::uint32_t Size(std::uint32_t slotIndex) const noexcept { return sizes_[slotIndex]; }

    // Transitions any uninitialized shadow textures from UNDEFINED to SHADER_RESOURCE.
    void EnsureShaderReadState(nri::CommandBuffer& commands);

    // Batches transitions of updated slots to DEPTH_STENCIL_ATTACHMENT_WRITE (and any remaining
    // UNDEFINED slots to SHADER_RESOURCE) before shadow rendering.
    void BeginCascades(nri::CommandBuffer& commands, std::uint8_t updateMask);

    // Begins depth-only rendering into slotIndex (cleared to 1.0f) at sizes_[slotIndex].
    void BeginCascadePass(nri::CommandBuffer& commands, std::uint32_t slotIndex);

    // Ends the active shadow depth pass.
    void EndCascadePass(nri::CommandBuffer& commands);

    // Batches transitions of updated slots from DEPTH_STENCIL_ATTACHMENT_WRITE to SHADER_RESOURCE.
    void EndCascades(nri::CommandBuffer& commands, std::uint8_t updateMask);

    nri::Descriptor* CascadeSrv(std::uint32_t slotIndex) const noexcept { return sliceSrvs_[slotIndex].Get(); }

private:
    void CreateTargets(const std::array<std::uint32_t, ShadowMapCount>& sizes);
    void DestroyTargets() noexcept;

    GpuContext& gpu_;
    std::array<std::uint32_t, ShadowMapCount> sizes_ = ShadowCascadeSizes;
    std::array<bool, ShadowMapCount> sliceInShaderRead_{};

    // Destruction order: views destroyed before backing textures.
    std::array<NriTexture, ShadowMapCount> shadowTextures_{};
    std::array<NriDescriptor, ShadowMapCount> sliceDsvs_{};
    std::array<NriDescriptor, ShadowMapCount> sliceSrvs_{};
};

} // namespace gck::detail3d
