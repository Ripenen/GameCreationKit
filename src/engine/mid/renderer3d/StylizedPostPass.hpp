#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/StylizedEffects.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

namespace gck::detail3d {

// Dedicated stylized post-effect pass owning the lazily-allocated 4x MSAA view-normal
// outline buffer and stylized composite pipelines (4x MSAA Sobel comic ink outlines).
class StylizedPostPass final {
public:
    StylizedPostPass(GpuContext& gpu, nri::PipelineLayout& compositeLayout);
    ~StylizedPostPass() = default;

    StylizedPostPass(const StylizedPostPass&) = delete;
    StylizedPostPass& operator=(const StylizedPostPass&) = delete;

    // Lazily allocates the 4x MSAA view-normal target only when outlines are requested.
    // Returns true if the target was created or recreated (caller should refresh t2 SRV).
    bool EnsureNormalTarget(WindowSize viewport);
    void SetMsaaSamples(std::uint8_t samples);
    void DestroyTarget();

    nri::TextureBarrierDesc MakePrepassBarrier() noexcept;
    nri::TextureBarrierDesc MakeShaderReadBarrier(bool writtenThisFrame) noexcept;

    static void FillOutlineConstants(const StylizedPostEffects& stylized, bool active,
        GpuPostCompositeConstants& out) noexcept;

    nri::Pipeline* CompositePipeline(bool directHdr, bool singleSample) const noexcept {
        if (singleSample) {
            return directHdr ? compositeSinglePipeline_.Get() : compositeSingleResolvedPipeline_.Get();
        }
        return directHdr ? compositeMsaaPipeline_.Get() : compositeResolvedPipeline_.Get();
    }
    nri::Descriptor* NormalMsaaRtv() const noexcept { return normalMsaaRtv_.Get(); }
    nri::Descriptor* NormalMsaaSrv() const noexcept { return normalMsaaSrv_.Get(); }
    bool HasTarget() const noexcept { return static_cast<bool>(normalMsaaTexture_); }

private:
    GpuContext& gpu_;
    WindowSize targetSize_{};
    std::uint8_t msaaSamples_ = MsaaSamples;
    bool normalReady_ = false;

    NriPipeline compositeResolvedPipeline_;
    NriPipeline compositeMsaaPipeline_;
    NriPipeline compositeSingleResolvedPipeline_;
    NriPipeline compositeSinglePipeline_;

    NriTexture normalMsaaTexture_;
    NriDescriptor normalMsaaRtv_;
    NriDescriptor normalMsaaSrv_;
};

} // namespace gck::detail3d
