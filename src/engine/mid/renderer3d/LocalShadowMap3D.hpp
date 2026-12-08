#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>

namespace gck::detail3d {

// Owns a D16_UNORM Texture2DArray for dynamic Spot (1 slice) and Point (6 cube faces)
// local light shadow maps.
class LocalShadowMap3D final {
public:
    static constexpr std::uint32_t MaxSlices = MaxLocalShadowSlices;

    explicit LocalShadowMap3D(GpuContext& gpu, std::uint32_t resolution = 512);
    ~LocalShadowMap3D() = default;

    LocalShadowMap3D(const LocalShadowMap3D&) = delete;
    LocalShadowMap3D& operator=(const LocalShadowMap3D&) = delete;

    // Resizes all slices to newResolution, retiring previous targets cleanly via DeferRelease.
    bool Resize(std::uint32_t newResolution);
    std::uint32_t Resolution() const noexcept { return resolution_; }

    void EnsureShaderReadState(nri::CommandBuffer& commands);
    void BeginSlices(nri::CommandBuffer& commands, std::uint32_t activeSliceCount);
    void BeginSlicePass(nri::CommandBuffer& commands, std::uint32_t sliceIndex);
    void EndSlicePass(nri::CommandBuffer& commands);
    void EndSlices(nri::CommandBuffer& commands, std::uint32_t activeSliceCount);

    nri::Descriptor* ArraySrv() const noexcept { return arraySrv_.Get(); }

private:
    void CreateTarget(std::uint32_t resolution);
    void DeferDestroyTarget() noexcept;

    GpuContext& gpu_;
    std::uint32_t resolution_ = 512;
    NriTexture texture_;
    NriDescriptor arraySrv_;
    std::array<NriDescriptor, MaxSlices> sliceDsvs_{};
    bool initialized_ = false;
};

} // namespace gck::detail3d
