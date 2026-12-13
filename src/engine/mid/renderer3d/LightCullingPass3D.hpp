#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <NRI.h>

#include <array>
#include <cstdint>

namespace gck::detail3d {

// Tiled 2.5D Forward+ compute light-culling pass (16x16 screen tiles, 256-bit light bitmask per tile).
// Reads the Depth Pre-pass buffer (MSAA or single-sample) and produces per-tile light masks consumed by Scene3D.hlsl.
class LightCullingPass3D final {
public:
    LightCullingPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool);
    ~LightCullingPass3D() = default;

    LightCullingPass3D(const LightCullingPass3D&) = delete;
    LightCullingPass3D& operator=(const LightCullingPass3D&) = delete;

    // Ensures per-tile light mask buffers cover viewport. Returns true if buffers/SRVs were (re)allocated.
    bool EnsureTargets(WindowSize viewport);
    void InvalidateDescriptors() noexcept { descriptorsDirty_.fill(true); }

    void Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize viewport, const Mat4& view,
        const Mat4& proj, std::uint32_t lightCount, bool singleSample, const nri::Descriptor* depthSrv,
        const nri::Descriptor* localLightsSrv);

    [[nodiscard]] const nri::Descriptor* TileLightMasksSrv(std::uint32_t frameSlot) const noexcept {
        return tileMaskSrvs_[frameSlot].Get();
    }

private:
    GpuContext& gpu_;
    std::uint32_t allocatedTileCount_ = 0;

    // Destruction order: pipelines/views/buffers destroyed before layout.
    NriPipelineLayout layout_;
    NriPipeline msaaPipeline_;
    NriPipeline singlePipeline_;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> sets_{};
    ConstantRingBuffer<GpuLightCullConstants> constants_;

    std::array<NriBuffer, GpuContext::FramesInFlight> tileMaskBuffers_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> tileMaskUavs_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> tileMaskSrvs_{};
    std::array<bool, GpuContext::FramesInFlight> bufferInitialized_{{false, false}};
    std::array<bool, GpuContext::FramesInFlight> descriptorsDirty_{{true, true}};
    std::array<const nri::Descriptor*, GpuContext::FramesInFlight> boundDepthSrvs_{};
    std::array<const nri::Descriptor*, GpuContext::FramesInFlight> boundLightSrvs_{};
};

} // namespace gck::detail3d
