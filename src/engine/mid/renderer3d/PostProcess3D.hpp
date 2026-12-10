#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Illumination.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"
#include "mid/renderer3d/SmaaPass.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>

namespace gck::detail3d {

// Manages offscreen HDR MSAA color/depth targets, half-res SSAO + Bilateral Blur,
// optional Karis MSAA resolve + 5-level Bloom pyramid, LDR Tone Mapping,
// direct-to-swapchain Off-AA composite, FXAA, and SMAA presentation passes.
class PostProcess3D final {
public:
    PostProcess3D(GpuContext& gpu, nri::DescriptorPool* sharedPool);
    ~PostProcess3D() = default;

    PostProcess3D(const PostProcess3D&) = delete;
    PostProcess3D& operator=(const PostProcess3D&) = delete;

    // Ensures offscreen targets match viewport. Returns true if targets were (re)created.
    bool EnsureTargets(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv);
    // Pre-allocates offscreen targets, SMAA resources, and swapchain-format presentation PSOs.
    bool Warmup(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv, nri::Format swapChainFormat,
        const PostProcessSettings& postProcess);
    // Switches runtime sample count (1, 2, or 4), retiring old offscreen targets cleanly.
    bool SetMsaaSamples(std::uint8_t samples);
    std::uint8_t MsaaSampleCount() const noexcept { return msaaSamples_; }

    void TransitionDepthForPrepass(nri::CommandBuffer& commands);
    void ExecuteSsao(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj,
        const SsaoSettings& ssao);
    void EnsureDepthInShaderRead(nri::CommandBuffer& commands);
    void CapturePresentDepth(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, bool isViewmodel);
    void TransitionForHdrPass(nri::CommandBuffer& commands);
    void TransitionForViewmodelPrepass(nri::CommandBuffer& commands);
    void TransitionForViewmodelHdr(nri::CommandBuffer& commands, bool depthPrepassRan = true);
    void ExecuteResolveAndBloom(nri::CommandBuffer& commands, std::uint32_t frameSlot,
        const PostProcessSettings& postProcess, bool forceLdrOutput = false);
    void DrawComposite(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat);

    nri::Descriptor* HdrMsaaRtv() const noexcept { return hdrMsaaRtv_.Get(); }
    nri::Descriptor* HdrDepthMsaaDsv() const noexcept { return hdrDepthMsaaDsv_.Get(); }
    nri::Descriptor* HdrDepthMsaaSrv() const noexcept { return hdrDepthMsaaSrv_.Get(); }
    nri::Descriptor* SsaoSrv() const noexcept { return ssaoSrv_.Get(); }
    nri::Descriptor* LdrSrv() const noexcept { return ldrSrv_.Get(); }
    nri::Texture* LdrTexture() const noexcept { return ldrTexture_.Get(); }
    nri::Descriptor* PresentDepthSrv() const noexcept { return presentDepthSrv_.Get(); }
    WindowSize OffscreenSize() const noexcept { return offscreenSize_; }

private:
    struct BloomMip {
        NriTexture texture;
        NriDescriptor rtv;
        NriDescriptor srv;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };

    void DeferDestroyTargets();
    void SyncFrameDescriptors(std::uint32_t frameSlot);
    void CreateFxaaPipeline(nri::Format format);
    void CreateSwapCompositePipelines(nri::Format format);

    GpuContext& gpu_;
    nri::DescriptorPool* sharedPool_ = nullptr;
    WindowSize offscreenSize_{};
    std::uint32_t ssaoWidth_ = 0;
    std::uint32_t ssaoHeight_ = 0;
    std::uint8_t msaaSamples_ = MsaaSamples;

    bool depthReady_ = false;
    bool depthInShaderRead_ = false;
    bool hdrMsaaReady_ = false;
    bool hdrResolvedReady_ = false;
    bool ldrReady_ = false;
    bool presentDepthReady_ = false;
    bool ssaoReady_ = false;
    bool bloomReady_ = false;
    bool lastRunBloom_ = false;
    PostAaMode activeAaMode_ = PostAaMode::Smaa;
    std::chrono::steady_clock::time_point grainStartTime_ = std::chrono::steady_clock::now();

    nri::Descriptor* cachedFallbackWhiteSrv_ = nullptr;
    std::array<bool, GpuContext::FramesInFlight> setsDirty_{{true, true}};

    // Destruction order: submodules/pipelines/textures/views/buffers destroyed before layouts.
    NriPipelineLayout ssaoLayout_;
    NriPipelineLayout bloomLayout_;
    NriPipelineLayout compositeLayout_;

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

    NriPipeline compositeResolvedSwapPipeline_;
    NriPipeline compositeMsaaSwapPipeline_;
    NriPipeline compositeSingleResolvedSwapPipeline_;
    NriPipeline compositeSingleSwapPipeline_;
    nri::Format compositeSwapFormat_ = nri::Format::UNKNOWN;

    NriPipeline fxaaPipeline_;
    nri::Format fxaaPipelineFormat_ = nri::Format::UNKNOWN;
    NriPipeline depthResolveMsaaPipeline_;
    NriPipeline depthResolveSinglePipeline_;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoBlurHSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> ssaoBlurVSets_{};
    std::array<std::array<nri::DescriptorSet*, BloomMipCount>, GpuContext::FramesInFlight> bloomDownsampleSets_{};
    std::array<std::array<nri::DescriptorSet*, BloomMipCount - 1>, GpuContext::FramesInFlight> bloomUpsampleSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> compositeSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> hdrResolveSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> fxaaSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> depthResolveSets_{};

    ConstantRingBuffer<GpuSsaoConstants> ssaoConstants_;
    ConstantRingBuffer<GpuPostCompositeConstants> compositeConstants_;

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
    NriTexture presentDepthTexture_;
    NriDescriptor presentDepthRtv_;
    NriDescriptor presentDepthSrv_;
    NriTexture ssaoTexture_;
    NriDescriptor ssaoRtv_;
    NriDescriptor ssaoSrv_;
    NriTexture ssaoBlurTemp_;
    NriDescriptor ssaoBlurTempRtv_;
    NriDescriptor ssaoBlurTempSrv_;
    std::array<BloomMip, BloomMipCount> bloomMips_{};
};

} // namespace gck::detail3d
