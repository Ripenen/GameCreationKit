#pragma once

#include "core/Math3D.hpp"

#include <cmath>

namespace gck {

struct Transform3D {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};

    void SetRotationEuler(Vec3 eulerRadians) noexcept {
        rotation = QuatFromEulerYXZ(eulerRadians);
    }

    Mat4 WorldMatrix() const noexcept {
        return Mat4Translation(position) * Mat4RotationQuat(rotation) * Mat4Scale(scale);
    }

    // Analytical inverse-transpose of the upper-left 3x3 (R * S)^(-T) = R * S^(-1).
    Mat4 NormalMatrix() const noexcept {
        const auto safeInv = [](float v) noexcept {
            return std::abs(v) > 1e-6f ? (1.0f / v) : 0.0f;
        };
        return Mat4RotationQuat(rotation) *
            Mat4Scale({safeInv(scale.x), safeInv(scale.y), safeInv(scale.z)});
    }
};

inline Transform3D CombineTransform3D(const Transform3D& parent, const Transform3D& local) noexcept {
    const Vec3 scaledLocalPos{
        local.position.x * parent.scale.x,
        local.position.y * parent.scale.y,
        local.position.z * parent.scale.z,
    };
    return {
        .position = parent.position + QuatRotate(parent.rotation, scaledLocalPos),
        .rotation = QuatNormalize(parent.rotation * local.rotation),
        .scale = {
            parent.scale.x * local.scale.x,
            parent.scale.y * local.scale.y,
            parent.scale.z * local.scale.z,
        },
    };
}

} // namespace gck
