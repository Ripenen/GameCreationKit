#pragma once

#include "core/Math3D.hpp"

#include <algorithm>
#include <cmath>

namespace gck {

struct Camera3D {
    Vec3 position{0.0f, 3.8f, 6.8f};
    float yawRadians = 0.0f;    // 0 faces -Z; positive turns right (+X).
    float pitchRadians = -0.45f; // Negative tilts downward.
    float rollRadians = 0.0f;   // Positive tilts horizon clockwise (right side down).
    float fovYRadians = 0.95f;   // ~54 degrees.
    float nearPlane = 0.1f;
    float farPlane = 100.0f;

    Vec3 Forward() const noexcept {
        const float cosPitch = std::cos(pitchRadians);
        return {
            std::sin(yawRadians) * cosPitch,
            std::sin(pitchRadians),
            -std::cos(yawRadians) * cosPitch,
        };
    }

    Vec3 Right() const noexcept {
        const Vec3 baseRight{std::cos(yawRadians), 0.0f, std::sin(yawRadians)};
        if (std::abs(rollRadians) <= 1e-6f) {
            return baseRight;
        }
        const Vec3 baseUp = Cross(baseRight, Forward());
        return baseRight * std::cos(rollRadians) - baseUp * std::sin(rollRadians);
    }

    Vec3 Up() const noexcept {
        const Vec3 baseRight{std::cos(yawRadians), 0.0f, std::sin(yawRadians)};
        const Vec3 baseUp = Cross(baseRight, Forward());
        if (std::abs(rollRadians) <= 1e-6f) {
            return baseUp;
        }
        return baseUp * std::cos(rollRadians) + baseRight * std::sin(rollRadians);
    }

    void LookAt(Vec3 target) noexcept {
        const Vec3 dir = Normalize(target - position, {0.0f, 0.0f, -1.0f});
        pitchRadians = std::clamp(std::asin(std::clamp(dir.y, -1.0f, 1.0f)), -1.45f, 1.45f);
        yawRadians = std::atan2(dir.x, -dir.z);
    }

    Mat4 ViewMatrix() const noexcept {
        const Vec3 fwd = Forward();
        if (std::abs(rollRadians) <= 1e-6f) {
            return Mat4LookAtRH(position, position + fwd, {0.0f, 1.0f, 0.0f});
        }
        return Mat4LookAtRH(position, position + fwd, Up());
    }

    Mat4 ProjectionMatrix(float aspect) const noexcept {
        return Mat4PerspectiveRH_ZO(fovYRadians, aspect, nearPlane, farPlane);
    }

    Mat4 ViewProjectionMatrix(float aspect) const noexcept {
        return ProjectionMatrix(aspect) * ViewMatrix();
    }
};

} // namespace gck
