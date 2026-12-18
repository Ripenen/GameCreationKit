#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <NRI.h>

#include <array>
#include <cstdint>

namespace gck::detail3d {

struct FrameDescriptorBindings {
    const nri::Descriptor* worldSceneCb = nullptr;
    const nri::Descriptor* viewmodelSceneCb = nullptr;
    const nri::Descriptor* objectsSrv = nullptr;
    const nri::Descriptor* localLightsSrv = nullptr;
    const nri::Descriptor* instanceIndicesSrv = nullptr;
    const nri::Descriptor* localShadowMatricesSrv = nullptr;
    std::array<const nri::Descriptor*, ShadowMapCount> shadowCascadeSrvs{};
    const nri::Descriptor* irradianceSrv = nullptr;
    const nri::Descriptor* prefilteredSrv = nullptr;
    const nri::Descriptor* brdfLutSrv = nullptr;
    const nri::Descriptor* ssaoSrv = nullptr;
    const nri::Descriptor* temporalShadowSrv = nullptr;
    const nri::Descriptor* localShadowArraySrv = nullptr;
    const nri::Descriptor* tileLightMasksSrv = nullptr;
};

// Owns SceneRenderer3D's shared descriptor pool, pipeline layouts, frame descriptor sets, and graphics PSOs.
class ScenePipelines3D final {
public:
    ScenePipelines3D(GpuContext& gpu, std::uint8_t initialMsaaSamples,
        std::uint32_t maxMaterialTextures = DefaultMaxMaterialTextures);
    ~ScenePipelines3D() = default;

    ScenePipelines3D(const ScenePipelines3D&) = delete;
    ScenePipelines3D& operator=(const ScenePipelines3D&) = delete;

    void RecreateMsaaPipelines(std::uint8_t msaaSamples);
    void MarkDescriptorsDirty() noexcept { frameSetsDirty_.fill(true); }
    void SyncFrameDescriptors(std::uint32_t frameSlot, const FrameDescriptorBindings& bindings);

    [[nodiscard]] nri::DescriptorPool* DescriptorPool() const noexcept { return pool_.Get(); }
    [[nodiscard]] nri::DescriptorSet* MaterialTextureSet() const noexcept { return materialTextureSet_; }

    [[nodiscard]] nri::PipelineLayout* ShadowLayout() const noexcept { return shadowLayout_.Get(); }
    [[nodiscard]] nri::PipelineLayout* MainLayout() const noexcept { return mainLayout_.Get(); }

    [[nodiscard]] nri::DescriptorSet* ShadowSet(std::uint32_t slot) const noexcept { return shadowSets_[slot]; }
    [[nodiscard]] nri::DescriptorSet* MainSet(std::uint32_t slot) const noexcept { return mainSets_[slot]; }
    [[nodiscard]] nri::DescriptorSet* ViewmodelShadowSet(std::uint32_t slot) const noexcept {
        return viewmodelShadowSets_[slot];
    }
    [[nodiscard]] nri::DescriptorSet* ViewmodelMainSet(std::uint32_t slot) const noexcept {
        return viewmodelMainSets_[slot];
    }

    [[nodiscard]] nri::Pipeline* ShadowPipeline() const noexcept { return shadowPipeline_.Get(); }
    [[nodiscard]] nri::Pipeline* LocalShadowPipeline() const noexcept { return localShadowPipeline_.Get(); }
    [[nodiscard]] nri::Pipeline* DepthPrepassPipeline() const noexcept { return depthPrepassPipeline_.Get(); }
    [[nodiscard]] nri::Pipeline* MainGeometryPipeline(bool useOverdraw) const noexcept {
#ifndef NDEBUG
        return useOverdraw ? overdrawPipeline_.Get() : mainPipeline_.Get();
#else
        (void)useOverdraw;
        return mainPipeline_.Get();
#endif
    }
    [[nodiscard]] nri::Pipeline* TranslucentPipeline() const noexcept { return translucentPipeline_.Get(); }
    [[nodiscard]] nri::Pipeline* SkyboxPipeline() const noexcept { return skyboxPipeline_.Get(); }
    [[nodiscard]] nri::Pipeline* WireframePipeline() const noexcept {
#ifndef NDEBUG
        return wireframePipeline_.Get();
#else
        return nullptr;
#endif
    }

private:
    void CreateLayoutsAndPool();
    void CreateShadowPipelines();

    GpuContext& gpu_;
    std::uint32_t maxMaterialTextures_ = DefaultMaxMaterialTextures;
    std::array<bool, GpuContext::FramesInFlight> frameSetsDirty_{{true, true}};

    // Destruction order: pipelines destroyed before layouts and descriptor pool.
    NriPipelineLayout shadowLayout_;
    NriPipelineLayout mainLayout_;
    NriDescriptorPool pool_;

    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> shadowSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> mainSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> viewmodelShadowSets_{};
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> viewmodelMainSets_{};
    nri::DescriptorSet* materialTextureSet_ = nullptr;

    NriPipeline shadowPipeline_;
    NriPipeline localShadowPipeline_;
    NriPipeline depthPrepassPipeline_;
    NriPipeline mainPipeline_;
    NriPipeline translucentPipeline_;
    NriPipeline skyboxPipeline_;
#ifndef NDEBUG
    NriPipeline wireframePipeline_;
    NriPipeline overdrawPipeline_;
#endif
};

} // namespace gck::detail3d
