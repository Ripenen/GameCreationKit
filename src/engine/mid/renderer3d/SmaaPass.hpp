#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "platform/Window.hpp"

#include <cstdint>

namespace gck::detail3d {

// Official iryoku/smaa SMAA 1x (High preset, color edge detection) 3-pass screen-space AA.
// Allocated lazily when PostAaMode::Smaa is active; consumes zero VRAM otherwise.
class SmaaPass final {
public:
    static constexpr nri::Format EdgesFormat = nri::Format::RG8_UNORM;
    static constexpr nri::Format BlendFormat = nri::Format::RGBA8_UNORM;

    explicit SmaaPass(GpuContext& gpu);
    ~SmaaPass() = default;

    SmaaPass(const SmaaPass&) = delete;
    SmaaPass& operator=(const SmaaPass&) = delete;

    void Warmup(WindowSize size, nri::Descriptor* ldrSrv, nri::Format colorFormat);
    void ExecuteOffscreen(nri::CommandBuffer& commands, WindowSize size, nri::Descriptor* ldrSrv);
    void DrawNeighborhood(nri::CommandBuffer& commands, nri::Format colorFormat);
    void InvalidateLdrBinding() noexcept { boundLdrSrv_ = nullptr; }

private:
    void CreateStaticResources();
    void EnsureViewportTargets(WindowSize size, nri::Descriptor* ldrSrv);
    void DestroyViewportTargets() noexcept;
    void CreateNeighborhoodPipeline(nri::Format colorFormat);

    GpuContext& gpu_;

    NriDescriptorPool pool_;
    NriPipelineLayout smaaLayout_;
    nri::DescriptorSet* edgeSet_ = nullptr;
    nri::DescriptorSet* blendWeightSet_ = nullptr;
    nri::DescriptorSet* neighborhoodSet_ = nullptr;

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
    bool edgesReady_ = false;
    bool blendReady_ = false;
};

} // namespace gck::detail3d
