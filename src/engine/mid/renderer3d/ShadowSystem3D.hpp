#pragma once

#include "core/Math3D.hpp"
#include "mid/Camera3D.hpp"
#include "mid/Illumination.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>

namespace gck::detail3d {

struct ShadowFrameState {
    std::array<Mat4, ShadowMapCount> viewProj{};
    std::array<float, CascadeCount> splits{};
    std::array<float, ShadowMapCount> texelWorldSizes{};
    std::array<Vec3, ShadowMapCount> centers{};
    std::array<float, ShadowMapCount> radii{};
    std::array<FrustumPlanes, ShadowMapCount> frustums{};
    std::array<float, ShadowMapCount> minCasterRadius{};
    float cascade0ZSpan = 75.0f;
    float farMaxDistance = 320.0f;
    Vec3 toLightDir{0.0f, 1.0f, 0.0f};
    std::uint8_t updateMask = 0;
    bool sunMoving = false;
};

// Manages CSM + Far Shadow light-space orientation, frustum/sphere math,
// texel snapping, and time-sliced cascade scheduling.
class ShadowSystem3D final {
public:
    ShadowSystem3D() = default;

    void InvalidateAll() noexcept { cascadeValid_.fill(false); }

    ShadowFrameState UpdateFrame(const Camera3D& camera, float aspect, const GlobalLight& light,
        bool shadowsEnabled, const std::array<std::uint32_t, ShadowMapCount>& shadowSizes) noexcept;

private:
    static Mat4 BuildLightViewMatrix(Vec3 right, Vec3 up, Vec3 forward) noexcept;

    bool hasLightBasis_ = false;
    Vec3 lightDir_{0.4f, -1.0f, 0.3f};
    Vec3 lightRight_{1.0f, 0.0f, 0.0f};
    Vec3 lightUp_{0.0f, 1.0f, 0.0f};

    std::uint64_t shadowFrameIndex_ = 0;
    std::array<bool, ShadowMapCount> cascadeValid_{};
    std::array<Mat4, ShadowMapCount> cachedViewProj_{};
    std::array<float, ShadowMapCount> cachedTexelSizes_{};
    std::array<Vec3, ShadowMapCount> cachedCenters_{};
    std::array<float, ShadowMapCount> cachedRadii_{};
};

} // namespace gck::detail3d
