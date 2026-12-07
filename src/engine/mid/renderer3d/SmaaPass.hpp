#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "platform/Window.hpp"

#include <array>
#include <cstdint>

namespace gck::detail3d {

// Official iryoku/smaa SMAA 1x (High preset, color edge detection) 3-pass screen-space AA.
// Allocated lazily when PostAaMode::Smaa is active; consumes zero VRAM otherwise.
class SmaaPass final {
public:
    static constexpr nri::Format EdgesFormat = nri::Format::RG8_UNORM;
    static constexpr nri::Format BlendFormat = nri::Format::RGBA8_UNORM;

    SmaaPass(GpuContext& gpu, nri::DescriptorPool* sharedPool);
    ~SmaaPass() = default;

    SmaaPass(const SmaaPass&) = delete;
    SmaaPass& operator=(const SmaaPass&) = delete;

    void Warmup(WindowSize size, nri::Descriptor* ldrSrv, nri::Format colorFormat);
    void ExecuteOffscreen(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize size,
        nri::Descriptor* ldrSrv);
    void DrawNeighborhood(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat);
    void InvalidateLdrBinding() noexcept {
        boundLdrSrv_ = nullptr;
        setsDirty_.fill(true);
    }

private:
    void CreateStaticResources(nri::DescriptorPool* sharedPool);
    void EnsureViewportTargets(std::uint32_t frameSlot, WindowSize size, nri::Descriptor* ldrSrv);
    void DeferDestroyViewportTargets() noexcept;
    void CreateNeighborhoodPipeline(nri::Format colorFormat);

    GpuContext& gpu_;

    NriPipelineLayout smaaLayout_;
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> edgeSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> blendWeightSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> neighborhoodSets_{};

    NriPipeline edgePipeline_;
    NriPipeline blendWeightPipeline_;
    NriPipeline neighborhoodPipeline_;
    nri::Format neighborhoodFormat_ = nri::Format::UNKNOWN;

    NriTexture areaTexture_;
    NriDescriptor areaSrv_;
    NriTexture searchTexture_;
    NriDescriptor searchSrv_;

    NriTexture edgesTexture_;
    NriDescriptor edgesRtv_;
    NriDescriptor edgesSrv_;

    NriTexture blendTexture_;
    NriDescriptor blendRtv_;
    NriDescriptor blendSrv_;

    WindowSize targetSize_{};
    nri::Descriptor* boundLdrSrv_ = nullptr;
    std::array<bool, GpuContext::FramesInFlight> setsDirty_{{true, true}};
    bool edgesReady_ = false;
    bool blendReady_ = false;
};

} // namespace gck::detail3d
