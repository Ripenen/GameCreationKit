#pragma once

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Camera3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/Particles.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace gck::detail3d {

// GPU-instanced 4x MSAA HDR billboard particle renderer sharing SceneRenderer3D's descriptor pool
// and material texture descriptor set (one D3D12 descriptor heap for Set 0 + Set 1).
class ParticleRenderer3D final {
public:
    ParticleRenderer3D(GpuContext& gpu, nri::DescriptorPool* sharedPool, nri::DescriptorSet* materialTextureSet);
    ~ParticleRenderer3D();

    ParticleRenderer3D(const ParticleRenderer3D&) = delete;
    ParticleRenderer3D& operator=(const ParticleRenderer3D&) = delete;

    void PrepareFrame(std::uint32_t frameSlot, const Camera3D& camera, const Mat4& viewProj,
        const AtmosphereSettings& atmosphere, const ResourceStore3D& resources,
        std::span<const ParticleRenderData> particles);
    void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot);
    void SetMsaaSamples(std::uint8_t samples);

    std::uint32_t ActiveCount() const noexcept { return alphaCount_ + additiveCount_; }

private:
    struct AlphaSortRef {
        std::uint32_t index = 0;
        float distSq = 0.0f;
    };

    void CreateLayouts(nri::DescriptorPool* sharedPool);
    void CreatePipelines();
    void CreateConstantBuffer();
    void EnsureParticleBufferCapacity(std::uint32_t requiredParticles);
    void UpdateDescriptors();

    GpuContext& gpu_;
    nri::DescriptorSet* materialTextureSet_ = nullptr;
    std::uint8_t msaaSamples_ = MsaaSamples;

    NriPipelineLayout particleLayout_;
    NriPipeline alphaPipeline_;
    NriPipeline additivePipeline_;
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> particleSets_{};

    NriBuffer constantBuffer_;
    std::uint8_t* constantMapped_ = nullptr;
    std::uint64_t constantStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> constantViews_{};

    NriBuffer particleBuffer_;
    std::uint8_t* particleMapped_ = nullptr;
    std::uint32_t particleCapacity_ = 0;
    std::uint64_t particleFrameStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> particleViews_{};

    std::vector<AlphaSortRef> alphaRefs_;
    std::vector<std::uint32_t> additiveIndices_;
    std::uint32_t alphaCount_ = 0;
    std::uint32_t additiveCount_ = 0;
};

} // namespace gck::detail3d
