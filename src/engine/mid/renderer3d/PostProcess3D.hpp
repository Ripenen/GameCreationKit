#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Illumination.hpp"
#include "mid/StylizedEffects.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"
#include "mid/renderer3d/SmaaPass.hpp"
#include "mid/renderer3d/StylizedPostPass.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace gck::detail3d {

// Manages offscreen HDR MSAA color/depth targets, half-res SSAO + Bilateral Blur,
// optional Karis MSAA resolve + 5-level Bloom pyramid, LDR Tone Mapping + Stylized Outlines,
// and final FXAA presentation pass.
class PostProcess3D final {
public:
    explicit PostProcess3D(GpuContext& gpu);
    ~PostProcess3D();

    PostProcess3D(const PostProcess3D&) = delete;
    PostProcess3D& operator=(const PostProcess3D&) = delete;

    // Ensures offscreen targets match viewport. Returns true if targets were (re)created.
    bool EnsureTargets(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv);
    // Pre-allocates offscreen targets, optional stylized/SMAA resources, and swapchain-format presentation PSOs.
    bool Warmup(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv, nri::Format swapChainFormat,
        const PostProcessSettings& postProcess, const StylizedPostEffects& stylized);
    // Lazily allocates the stylized view-normal target only when outlines are active.
    void EnsureStylizedNormalTarget();
    // Switches runtime sample count (1, 2, or 4), destroying old offscreen targets cleanly.
    bool SetMsaaSamples(std::uint8_t samples);
    std::uint8_t MsaaSampleCount() const noexcept { return msaaSamples_; }

    void TransitionDepthForPrepass(nri::CommandBuffer& commands, bool writeNormals);
    void ExecuteSsao(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, const Mat4& invProj,
        const SsaoSettings& ssao);
    void EnsureDepthInShaderRead(nri::CommandBuffer& commands);
    void TransitionForHdrPass(nri::CommandBuffer& commands);
    void TransitionForViewmodelPrepass(nri::CommandBuffer& commands);
    void TransitionForViewmodelHdr(nri::CommandBuffer& commands);
    void ExecuteResolveAndBloom(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj,
        const AtmosphereSettings& atmosphere, const PostProcessSettings& postProcess,
        const StylizedPostEffects& stylized, bool resolveOutlines);
    void DrawComposite(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat);

    nri::Descriptor* HdrMsaaRtv() const noexcept { return hdrMsaaRtv_.Get(); }
    nri::Descriptor* HdrDepthMsaaDsv() const noexcept { return hdrDepthMsaaDsv_.Get(); }
    nri::Descriptor* HdrDepthMsaaSrv() const noexcept { return hdrDepthMsaaSrv_.Get(); }
    nri::Descriptor* NormalMsaaRtv() const noexcept { return stylizedPass_->NormalMsaaRtv(); }
    nri::Descriptor* SsaoSrv() const noexcept { return ssaoSrv_.Get(); }

private:
    struct BloomMip {
        NriTexture texture;
        NriDescriptor rtv;
        NriDescriptor srv;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };

    void DestroyTargets();
    void UpdateDescriptorSets(nri::Descriptor* fallbackWhiteSrv);
    void UpdateCompositeNormalDescriptors();
    void CreateFxaaPipeline(nri::Format format);

    GpuContext& gpu_;
    WindowSize offscreenSize_{};
    std::uint32_t ssaoWidth_ = 0;
    std::uint32_t ssaoHeight_ = 0;
    std::uint8_t msaaSamples_ = MsaaSamples;

    bool depthReady_ = false;
    bool depthInShaderRead_ = false;
    bool hdrMsaaReady_ = false;
    bool hdrResolvedReady_ = false;
    bool ldrReady_ = false;
    bool ssaoReady_ = false;
    bool bloomReady_ = false;
    PostAaMode activeAaMode_ = PostAaMode::Smaa;

    // Destruction order: submodules/pipelines/textures/views/buffers destroyed before pool/layouts.
    NriPipelineLayout ssaoLayout_;
    NriPipelineLayout bloomLayout_;
    NriPipelineLayout compositeLayout_;
    NriDescriptorPool pool_;

    std::unique_ptr<StylizedPostPass> stylizedPass_;
    std::unique_ptr<SmaaPass> smaaPass_;

    NriPipeline ssaoPipeline_;
    NriPipeline ssaoBlurPipeline_;
    NriPipeline ssaoSinglePipeline_;
    NriPipeline ssaoBlurSinglePipeline_;
    NriPipeline hdrResolvePipeline_;
    NriPipeline bloomPrefilterPipeline_;
    NriPipeline bloomDownsamplePipeline_;
    NriPipeline bloomUpsamplePipeline_;
    NriPipeline compositeResolvedPipeline_;
    NriPipeline compositeMsaaPipeline_;
    NriPipeline compositeSingleResolvedPipeline_;
    NriPipeline compositeSinglePipeline_;
    NriPipeline fxaaPipeline_;
    nri::Format fxaaPipelineFormat_ = nri::Format::UNKNOWN;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoBlurHSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoBlurVSets_{};
    std::array<nri::DescriptorSet*, BloomMipCount> bloomDownsampleSets_{};
    std::array<nri::DescriptorSet*, BloomMipCount - 1> bloomUpsampleSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> compositeSets_{};
    nri::DescriptorSet* hdrResolveSet_ = nullptr;
    nri::DescriptorSet* fxaaSet_ = nullptr;

    // Persistently mapped SSAO constant buffer
    NriBuffer ssaoConstantBuffer_;
    std::uint8_t* ssaoConstantMapped_ = nullptr;
    std::uint64_t ssaoConstantStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> ssaoConstantViews_{};

    // Persistently mapped Composite constant buffer
    NriBuffer compositeConstantBuffer_;
    std::uint8_t* compositeConstantMapped_ = nullptr;
    std::uint64_t compositeConstantStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> compositeConstantViews_{};

    // Offscreen render targets
    NriTexture hdrMsaaTexture_;
    NriDescriptor hdrMsaaRtv_;
    NriDescriptor hdrMsaaSrv_;
    NriTexture hdrDepthMsaaTexture_;
    NriDescriptor hdrDepthMsaaDsv_;
    NriDescriptor hdrDepthMsaaSrv_;
    NriTexture hdrResolvedTexture_;
    NriDescriptor hdrResolvedRtv_;
    NriDescriptor hdrResolvedSrv_;
    NriTexture ldrTexture_;
    NriDescriptor ldrRtv_;
    NriDescriptor ldrSrv_;
    NriTexture ssaoTexture_;
    NriDescriptor ssaoRtv_;
    NriDescriptor ssaoSrv_;
    NriTexture ssaoBlurTemp_;
    NriDescriptor ssaoBlurTempRtv_;
    NriDescriptor ssaoBlurTempSrv_;
    std::array<BloomMip, BloomMipCount> bloomMips_{};
};

} // namespace gck::detail3d
