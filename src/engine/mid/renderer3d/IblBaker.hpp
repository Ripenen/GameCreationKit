#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Illumination.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>

namespace gck::detail3d {

// Owns Split-Sum IBL textures (BRDF LUT, diffuse irradiance cubemap, prefiltered specular cubemap)
// and the compute pipelines used to bake them from procedural AtmosphereSettings.
class IblBaker final {
public:
    explicit IblBaker(GpuContext& gpu);
    ~IblBaker() = default;

    IblBaker(const IblBaker&) = delete;
    IblBaker& operator=(const IblBaker&) = delete;

    void Bake(const AtmosphereSettings& atmosphere, bool includeBrdfLut);
    bool IsInitialized() const noexcept { return initialized_; }

    nri::Descriptor* BrdfLutSrv() const noexcept { return brdfLutSrv_.Get(); }
    nri::Descriptor* IrradianceSrv() const noexcept { return irradianceSrv_.Get(); }
    nri::Descriptor* PrefilteredSrv() const noexcept { return prefilteredSrv_.Get(); }

private:
    GpuContext& gpu_;
    bool initialized_ = false;

    // Declared in destruction-safe order (layouts/pool destroyed after pipelines/textures/views).
    NriPipelineLayout bakeLayout_;
    NriDescriptorPool pool_;

    NriTexture brdfLutTexture_;
    NriDescriptor brdfLutUav_;
    NriDescriptor brdfLutSrv_;

    NriTexture irradianceTexture_;
    NriDescriptor irradianceUav_;
    NriDescriptor irradianceSrv_;

    NriTexture prefilteredTexture_;
    std::array<NriDescriptor, PrefilterMipCount> prefilteredUavs_{};
    NriDescriptor prefilteredSrv_;

    NriPipeline brdfLutPipeline_;
    NriPipeline irradiancePipeline_;
    NriPipeline prefilterPipeline_;

    nri::DescriptorSet* brdfBakeSet_ = nullptr;
    nri::DescriptorSet* irradianceBakeSet_ = nullptr;
    std::array<nri::DescriptorSet*, PrefilterMipCount> prefilterBakeSets_{};
};

} // namespace gck::detail3d
