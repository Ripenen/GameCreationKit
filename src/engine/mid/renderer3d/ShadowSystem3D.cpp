#include "mid/renderer3d/ShadowSystem3D.hpp"

#include <algorithm>
#include <cmath>

namespace gck::detail3d {
namespace {

constexpr std::uint64_t kFarShadowRefreshPeriod = 30ull;

Quat QuatFromUnitVectors(Vec3 from, Vec3 to) noexcept {
    const float cosTheta = Dot(from, to);
    if (cosTheta >= 1.0f - 1e-7f) {
        return QuatIdentity();
    }
    if (cosTheta <= -1.0f + 1e-6f) {
        Vec3 ortho = Cross({1.0f, 0.0f, 0.0f}, from);
        if (LengthSq(ortho) <= 1e-6f) {
            ortho = Cross({0.0f, 0.0f, 1.0f}, from);
        }
        ortho = Normalize(ortho);
        return {ortho.x, ortho.y, ortho.z, 0.0f};
    }
    const Vec3 axis = Cross(from, to);
    return QuatNormalize({axis.x, axis.y, axis.z, 1.0f + cosTheta});
}

struct CascadeComputeResult {
    std::array<Mat4, ShadowMapCount> viewProj{};
    std::array<float, CascadeCount> splits{};
    std::array<float, ShadowMapCount> texelWorldSizes{};
    std::array<Vec3, ShadowMapCount> centers{};
    std::array<float, ShadowMapCount> radii{};
    float cascade0ZSpan = 75.0f;
    float farMaxDistance = 320.0f;
};

CascadeComputeResult ComputeCascades(const Camera3D& camera, float aspect, const GlobalLight& light,
    const Mat4& lightView, bool snapToTexels,
    const std::array<std::uint32_t, ShadowMapCount>& shadowMapSizes) noexcept {
    CascadeComputeResult result{};
    const float nearZ = std::max(camera.nearPlane, 0.05f);
    const float safeFarZ = std::max(camera.farPlane, nearZ + 2.0f);
    const float maxDist = std::clamp(light.shadowMaxDistance, nearZ + 2.0f, safeFarZ);
    const float lambda = std::clamp(light.cascadeSplitLambda, 0.0f, 1.0f);
    const Vec3 camForward = camera.Forward();

    const float tanHalfY = std::tan(camera.fovYRadians * 0.5f);
    const float tanHalfX = tanHalfY * aspect;
    const float frustumK = tanHalfX * tanHalfX + tanHalfY * tanHalfY;

    float prevSplit = nearZ;
    for (std::uint32_t c = 0; c < CascadeCount; ++c) {
        const float p = static_cast<float>(c + 1u) / static_cast<float>(CascadeCount);
        const float logSplit = nearZ * std::pow(maxDist / nearZ, p);
        const float uniSplit = nearZ + (maxDist - nearZ) * p;
        const float splitFar = uniSplit + (logSplit - uniSplit) * lambda;
        result.splits[c] = splitFar;

        // Exact analytical minimum bounding sphere of frustum slice [prevSplit, splitFar].
        const float sliceCenterDist = std::min(0.5f * (1.0f + frustumK) * (prevSplit + splitFar), splitFar);
        const float df = splitFar - sliceCenterDist;
        const float dn = sliceCenterDist - prevSplit;
        const float rFarSq = df * df + frustumK * splitFar * splitFar;
        const float rNearSq = dn * dn + frustumK * prevSplit * prevSplit;
        const float radius = std::sqrt(std::max(rFarSq, rNearSq)) * 1.01f;

        const Vec3 worldCenter = camera.position + camForward * sliceCenterDist;
        const Vec4 lsCenter4 = lightView * Vec4{worldCenter.x, worldCenter.y, worldCenter.z, 1.0f};
        float lsX = lsCenter4.x;
        float lsY = lsCenter4.y;
        float lsZ = lsCenter4.z;
        const float zBack = radius + 35.0f;
        const float zFront = radius + 20.0f;
        const float zSpan = zBack + zFront;
        const float texelWorld = (2.0f * radius) / static_cast<float>(shadowMapSizes[c]);
        if (snapToTexels) {
            lsX = std::round(lsX / texelWorld) * texelWorld;
            lsY = std::round(lsY / texelWorld) * texelWorld;
            const float zQuantStep = zSpan / 65535.0f;
            lsZ = std::round(lsZ / zQuantStep) * zQuantStep;
        }

        const float orthoNear = -lsZ - zBack;
        const float orthoFar = -lsZ + zFront;
        if (c == 0u) {
            result.cascade0ZSpan = zSpan;
        }
        const Mat4 lightProj = Mat4OrthoRH_ZO(lsX - radius, lsX + radius, lsY - radius, lsY + radius,
            orthoNear, orthoFar);

        result.viewProj[c] = lightProj * lightView;
        result.texelWorldSizes[c] = texelWorld;
        result.centers[c] = worldCenter;
        result.radii[c] = radius;
        prevSplit = splitFar;
    }

    const float farLo = std::min(maxDist * 1.5f, 320.0f);
    const float farRadius = std::clamp(safeFarZ * 0.62f, farLo, 320.0f);
    const Vec3 farCenter = camera.position;
    const Vec4 farLsCenter = lightView * Vec4{farCenter.x, farCenter.y, farCenter.z, 1.0f};
    float farLsX = farLsCenter.x;
    float farLsY = farLsCenter.y;
    float farLsZ = farLsCenter.z;
    const float farZBack = farRadius + 80.0f;
    const float farZFront = farRadius + 40.0f;
    const float farZSpan = farZBack + farZFront;
    const float farTexelWorld = (2.0f * farRadius) / static_cast<float>(shadowMapSizes[FarShadowSlot]);
    if (snapToTexels) {
        farLsX = std::round(farLsX / farTexelWorld) * farTexelWorld;
        farLsY = std::round(farLsY / farTexelWorld) * farTexelWorld;
        const float farZQuantStep = farZSpan / 65535.0f;
        farLsZ = std::round(farLsZ / farZQuantStep) * farZQuantStep;
    }
    const float farOrthoNear = -farLsZ - farZBack;
    const float farOrthoFar = -farLsZ + farZFront;
    const Mat4 farLightProj = Mat4OrthoRH_ZO(
        farLsX - farRadius, farLsX + farRadius, farLsY - farRadius, farLsY + farRadius,
        farOrthoNear, farOrthoFar);

    result.viewProj[FarShadowSlot] = farLightProj * lightView;
    result.texelWorldSizes[FarShadowSlot] = farTexelWorld;
    result.centers[FarShadowSlot] = farCenter;
    result.radii[FarShadowSlot] = farRadius;
    result.farMaxDistance = std::min(safeFarZ * 0.92f, farRadius * 1.45f);

    return result;
}

} // namespace

Mat4 ShadowSystem3D::BuildLightViewMatrix(Vec3 right, Vec3 up, Vec3 forward) noexcept {
    return {
        Vec4{right.x, up.x, -forward.x, 0.0f},
        Vec4{right.y, up.y, -forward.y, 0.0f},
        Vec4{right.z, up.z, -forward.z, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

ShadowFrameState ShadowSystem3D::UpdateFrame(const Camera3D& camera, float aspect, const GlobalLight& light,
    bool shadowsEnabled, const std::array<std::uint32_t, ShadowMapCount>& shadowSizes) noexcept {
    const Vec3 normLightDir = Normalize(light.direction, {0.4f, -1.0f, 0.3f});
    ShadowFrameState state{};
    state.toLightDir = -normLightDir;

    constexpr float kSunStaticEpsilonSq = 1e-12f;
    const bool sunMoving = hasLightBasis_ && (LengthSq(normLightDir - lightDir_) > kSunStaticEpsilonSq);
    const bool shadowSunChanged = !hasLightBasis_ || sunMoving;
    state.sunMoving = sunMoving;
    if (shadowSunChanged) {
        Vec3 rightVec{};
        if (!hasLightBasis_) {
            rightVec = Cross(normLightDir, {0.0f, 1.0f, 0.0f});
            if (LengthSq(rightVec) <= 1e-8f) {
                rightVec = Cross(normLightDir, {0.0f, 0.0f, 1.0f});
            }
            hasLightBasis_ = true;
        } else {
            const float dirDot = Dot(lightDir_, normLightDir);
            const Quat deltaQ = QuatFromUnitVectors(lightDir_, normLightDir);
            rightVec = QuatRotate(deltaQ, lightRight_);
            rightVec = rightVec - normLightDir * Dot(rightVec, normLightDir);
            if (dirDot < 0.7f) {
                InvalidateAll();
            }
        }
        lightDir_ = normLightDir;
        lightRight_ = Normalize(rightVec, {1.0f, 0.0f, 0.0f});
        lightUp_ = Normalize(Cross(lightRight_, lightDir_), {0.0f, 1.0f, 0.0f});
    }

    if (!shadowsEnabled) {
        return state;
    }

    ++shadowFrameIndex_;
    const Mat4 lightView = BuildLightViewMatrix(lightRight_, lightUp_, lightDir_);
    const CascadeComputeResult cascades = ComputeCascades(
        camera, aspect, light, lightView, !state.sunMoving, shadowSizes);

    state.splits = cascades.splits;
    state.cascade0ZSpan = cascades.cascade0ZSpan;
    state.farMaxDistance = cascades.farMaxDistance;
    state.updateMask |= static_cast<std::uint8_t>(1u << 0);

    for (std::uint32_t c = 1; c < CascadeCount; ++c) {
        const bool scheduleDue = (c == 1u)
            ? ((shadowFrameIndex_ & 1ull) == 0ull)
            : ((shadowFrameIndex_ & 3ull) == 1ull);
        const Vec3 dc = cascades.centers[c] - cachedCenters_[c];
        const float maxShift = 0.15f * cascades.radii[c];
        const bool centerMovedTooFar = Dot(dc, dc) > (maxShift * maxShift);
        const bool radiusChanged = std::abs(cascades.radii[c] - cachedRadii_[c]) > (0.05f * cascades.radii[c]);
        if (!cascadeValid_[c] || shadowSunChanged || scheduleDue || centerMovedTooFar || radiusChanged) {
            state.updateMask |= static_cast<std::uint8_t>(1u << c);
        }
    }

    const Vec3 farDc = cascades.centers[FarShadowSlot] - cachedCenters_[FarShadowSlot];
    const float farMaxShift = 0.25f * cascades.radii[FarShadowSlot];
    const bool farMovedTooFar = Dot(farDc, farDc) > (farMaxShift * farMaxShift);
    const bool farRadiusChanged =
        std::abs(cascades.radii[FarShadowSlot] - cachedRadii_[FarShadowSlot]) >
        (0.05f * cascades.radii[FarShadowSlot]);
    const bool farSunRefresh = shadowSunChanged && (!state.sunMoving || (shadowFrameIndex_ & 3ull) == 2ull);
    const bool farPeriodicRefresh = (shadowFrameIndex_ % kFarShadowRefreshPeriod) == 0ull;
    if (!cascadeValid_[FarShadowSlot] || farSunRefresh || farMovedTooFar || farRadiusChanged || farPeriodicRefresh) {
        state.updateMask |= static_cast<std::uint8_t>(1u << FarShadowSlot);
    }

    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        if ((state.updateMask & (1u << c)) != 0u) {
            cachedViewProj_[c] = cascades.viewProj[c];
            cachedTexelSizes_[c] = cascades.texelWorldSizes[c];
            cachedCenters_[c] = cascades.centers[c];
            cachedRadii_[c] = cascades.radii[c];
            cascadeValid_[c] = true;
            state.frustums[c] = ExtractFrustumPlanes(cachedViewProj_[c]);
        }
    }

    state.viewProj = cachedViewProj_;
    state.texelWorldSizes = cachedTexelSizes_;
    state.centers = cachedCenters_;
    state.radii = cachedRadii_;

    state.minCasterRadius[0] = 0.0f;
    state.minCasterRadius[1] = cachedTexelSizes_[1] * 2.5f;
    state.minCasterRadius[2] = cachedTexelSizes_[2] * 1.6f;
    state.minCasterRadius[FarShadowSlot] = cachedTexelSizes_[FarShadowSlot] * 2.5f;

    return state;
}

} // namespace gck::detail3d
