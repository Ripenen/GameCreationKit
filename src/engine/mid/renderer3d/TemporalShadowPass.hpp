#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/renderer3d/GpuRingBuffer.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>

namespace gck::detail3d {

struct alignas(16) GpuTemporalShadowConstants {
    Mat4 invView;
    Mat4 prevView;
    Mat4 prevViewProj;
    Mat4 cascadeViewProj[ShadowMapCount];
    Vec4 cascadeSplits;
    Vec4 cascadeTexelSizes;
    Vec4 cascadeInvSizes;
    Vec4 farShadowParams;
    Vec4 lightDirAndBias;
    Vec4 screenParams;
    Vec4 projParams;
    Vec4 temporalParams;
    Vec4 cameraPosAndNormal;
};

static_assert(sizeof(GpuTemporalShadowConstants) == 592,
    "GpuTemporalShadowConstants must match TemporalShadow.hlsl");

struct TemporalShadowInput {
    Mat4 view;
    Mat4 invView;
    Mat4 proj;
    Mat4 viewProj;
    std::array<Mat4, ShadowMapCount> cascadeViewProj{};
    Vec4 cascadeSplits{};
    Vec4 cascadeTexelSizes{};
    Vec4 cascadeInvSizes{};
    Vec4 farShadowParams{};
    Vec3 toLightDir{};
    Vec3 cameraPos{};
    bool sunMoving = false;
};

// Screen-space Temporal Shadow Filtering (TSF):
// 1. Raw pass evaluates temporally rotated PCSS (Cascade 0) / PCF (Cascades 1..2 + Far Shadow)
//    from the depth pre-pass into full-res RG16_SFLOAT (shadow, linearZ).
// 2. Resolve pass performs depth-aware 3x3 variance clamping and depth-weighted bilinear
//    history reprojection into ping-pong RG16_SFLOAT history targets indexed by frameSlot.
class TemporalShadowPass final {
public:
    TemporalShadowPass(GpuContext& gpu, nri::DescriptorPool* sharedPool);
    ~TemporalShadowPass() = default;

    TemporalShadowPass(const TemporalShadowPass&) = delete;
    TemporalShadowPass& operator=(const TemporalShadowPass&) = delete;

    // Ensures targets match viewport. Returns true if targets were (re)created.
    bool EnsureTargets(WindowSize viewport, nri::Descriptor* depthSrv,
        const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs);

    // Rebinds external depth / shadow map descriptors without recreating history targets.
    void UpdateExternalDescriptors(nri::Descriptor* depthSrv,
        const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs);

    // Invalidates temporal history (e.g., on MSAA / shadow quality change).
    void InvalidateHistory() noexcept { hasPrevFrame_ = false; }

    // Ensures both ping-pong history textures are in SHADER_RESOURCE when shadows are disabled.
    void EnsureShaderReadState(nri::CommandBuffer& commands);

    // Executes Raw + Temporal Resolve into history_[frameSlot], leaving it in SHADER_RESOURCE.
    void Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, bool singleSampleDepth,
        const TemporalShadowInput& input);

    nri::Descriptor* HistorySrv(std::uint32_t frameSlot) const noexcept { return historySrvs_[frameSlot].Get(); }

private:
    void DeferDestroyTargets() noexcept;
    void SyncFrameDescriptors(std::uint32_t frameSlot);

    GpuContext& gpu_;
    WindowSize targetSize_{};
    bool rawReady_ = false;
    std::array<bool, GpuContext::FramesInFlight> historyReady_{};
    bool hasPrevFrame_ = false;
    Mat4 prevView_{};
    Mat4 prevViewProj_{};
    Vec3 prevCameraPos_{};
    std::uint32_t frameCounter_ = 0;
    std::uint64_t lastVisualResetEpoch_ = 0;
    std::uint64_t lastSimFrame_ = UINT64_MAX;

    nri::Descriptor* cachedDepthSrv_ = nullptr;
    std::array<nri::Descriptor*, ShadowMapCount> cachedShadowSrvs_{};
    std::array<bool, GpuContext::FramesInFlight> rawDirty_{{true, true}};
    std::array<bool, GpuContext::FramesInFlight> resolveDirty_{{true, true}};

    // Destruction order: pipelines/textures/views/buffers destroyed before layouts.
    NriPipelineLayout rawLayout_;
    NriPipelineLayout resolveLayout_;

    NriPipeline rawMsaaPipeline_;
    NriPipeline rawSinglePipeline_;
    NriPipeline resolvePipeline_;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> rawSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> resolveSets_{};

    ConstantRingBuffer<GpuTemporalShadowConstants> constants_;

    NriTexture rawTexture_;
    NriDescriptor rawRtv_;
    NriDescriptor rawSrv_;

    std::array<NriTexture, GpuContext::FramesInFlight> historyTextures_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> historyRtvs_{};
    std::array<NriDescriptor, GpuContext::FramesInFlight> historySrvs_{};
};

} // namespace gck::detail3d
