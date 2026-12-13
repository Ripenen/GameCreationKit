#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gck {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Vec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

// Column-major 4x4 matrix matching HLSL's default column-major float4x4 packing.
struct Mat4 {
    Vec4 cols[4]{
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    };
};

inline constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline constexpr Vec3 operator-(Vec3 v) noexcept {
    return {-v.x, -v.y, -v.z};
}

inline constexpr Vec3 operator*(Vec3 v, float s) noexcept {
    return {v.x * s, v.y * s, v.z * s};
}

inline constexpr Vec3 operator*(float s, Vec3 v) noexcept {
    return {v.x * s, v.y * s, v.z * s};
}

inline constexpr Vec3 operator/(Vec3 v, float s) noexcept {
    return {v.x / s, v.y / s, v.z / s};
}

inline constexpr Vec3& operator+=(Vec3& a, Vec3 b) noexcept {
    a.x += b.x;
    a.y += b.y;
    a.z += b.z;
    return a;
}

inline constexpr Vec3& operator-=(Vec3& a, Vec3 b) noexcept {
    a.x -= b.x;
    a.y -= b.y;
    a.z -= b.z;
    return a;
}

inline constexpr float Dot(Vec3 a, Vec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline constexpr Vec3 Cross(Vec3 a, Vec3 b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

inline constexpr float LengthSq(Vec3 v) noexcept {
    return Dot(v, v);
}

inline float Length(Vec3 v) noexcept {
    return std::sqrt(LengthSq(v));
}

inline Vec3 Normalize(Vec3 v, Vec3 fallback = {0.0f, 1.0f, 0.0f}) noexcept {
    const float lenSq = LengthSq(v);
    if (lenSq <= 1e-12f) {
        return fallback;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return v * invLen;
}

inline constexpr Vec4 operator*(const Mat4& m, Vec4 v) noexcept {
    return {
        m.cols[0].x * v.x + m.cols[1].x * v.y + m.cols[2].x * v.z + m.cols[3].x * v.w,
        m.cols[0].y * v.x + m.cols[1].y * v.y + m.cols[2].y * v.z + m.cols[3].y * v.w,
        m.cols[0].z * v.x + m.cols[1].z * v.y + m.cols[2].z * v.z + m.cols[3].z * v.w,
        m.cols[0].w * v.x + m.cols[1].w * v.y + m.cols[2].w * v.z + m.cols[3].w * v.w,
    };
}

inline constexpr Mat4 operator*(const Mat4& a, const Mat4& b) noexcept {
    return {
        a * b.cols[0],
        a * b.cols[1],
        a * b.cols[2],
        a * b.cols[3],
    };
}

inline constexpr Mat4 Mat4Identity() noexcept {
    return {};
}

inline constexpr Mat4 Mat4Translation(Vec3 t) noexcept {
    return {
        Vec4{1.0f, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, 1.0f, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, 1.0f, 0.0f},
        Vec4{t.x, t.y, t.z, 1.0f},
    };
}

inline constexpr Mat4 Mat4Scale(Vec3 s) noexcept {
    return {
        Vec4{s.x, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, s.y, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, s.z, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

inline Mat4 Mat4RotationX(float radians) noexcept {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {
        Vec4{1.0f, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, c, s, 0.0f},
        Vec4{0.0f, -s, c, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

inline Mat4 Mat4RotationY(float radians) noexcept {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {
        Vec4{c, 0.0f, -s, 0.0f},
        Vec4{0.0f, 1.0f, 0.0f, 0.0f},
        Vec4{s, 0.0f, c, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

inline Mat4 Mat4RotationZ(float radians) noexcept {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {
        Vec4{c, s, 0.0f, 0.0f},
        Vec4{-s, c, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, 1.0f, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

inline Mat4 Mat4RotationEulerYXZ(Vec3 eulerRadians) noexcept {
    if (eulerRadians.x == 0.0f && eulerRadians.y == 0.0f && eulerRadians.z == 0.0f) {
        return Mat4Identity();
    }
    return Mat4RotationY(eulerRadians.y) * Mat4RotationX(eulerRadians.x) * Mat4RotationZ(eulerRadians.z);
}

inline constexpr Quat QuatIdentity() noexcept {
    return {0.0f, 0.0f, 0.0f, 1.0f};
}

inline constexpr Quat QuatConjugate(Quat q) noexcept {
    return {-q.x, -q.y, -q.z, q.w};
}

inline Quat QuatNormalize(Quat q) noexcept {
    const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (lenSq <= 1e-12f) {
        return QuatIdentity();
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {q.x * invLen, q.y * invLen, q.z * invLen, q.w * invLen};
}

inline constexpr Quat operator*(Quat a, Quat b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline Quat QuatFromAxisAngle(Vec3 axis, float radians) noexcept {
    const Vec3 n = Normalize(axis);
    const float half = radians * 0.5f;
    const float s = std::sin(half);
    return {n.x * s, n.y * s, n.z * s, std::cos(half)};
}

inline Quat QuatFromEulerYXZ(Vec3 eulerRadians) noexcept {
    const Quat qy = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, eulerRadians.y);
    const Quat qx = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, eulerRadians.x);
    const Quat qz = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, eulerRadians.z);
    return QuatNormalize(qy * qx * qz);
}

inline Vec3 QuatRotate(Quat q, Vec3 v) noexcept {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}

// Converts orthonormal 3x3 rotation columns (c0, c1, c2) into a normalized quaternion.
inline Quat QuatFromRotationColumns(Vec3 c0, Vec3 c1, Vec3 c2) noexcept {
    const float m00 = c0.x, m01 = c1.x, m02 = c2.x;
    const float m10 = c0.y, m11 = c1.y, m12 = c2.y;
    const float m20 = c0.z, m21 = c1.z, m22 = c2.z;
    const float trace = m00 + m11 + m22;

    Quat q{};
    if (trace > 0.0f) {
        const float s = 2.0f * std::sqrt(std::max(trace + 1.0f, 1e-8f));
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        const float s = 2.0f * std::sqrt(std::max(1.0f + m00 - m11 - m22, 1e-8f));
        q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        const float s = 2.0f * std::sqrt(std::max(1.0f + m11 - m00 - m22, 1e-8f));
        q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        const float s = 2.0f * std::sqrt(std::max(1.0f + m22 - m00 - m11, 1e-8f));
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
    }
    return QuatNormalize(q);
}

inline Quat QuatFromLookDirection(Vec3 forward, Vec3 worldUp = {0.0f, 1.0f, 0.0f}) noexcept {
    const Vec3 f = Normalize(forward, {0.0f, 0.0f, -1.0f});
    Vec3 r = Cross(f, worldUp);
    if (LengthSq(r) <= 1e-8f) {
        r = Cross(f, {0.0f, 0.0f, 1.0f});
    }
    r = Normalize(r, {1.0f, 0.0f, 0.0f});
    const Vec3 u = Cross(r, f);
    return QuatFromRotationColumns(r, u, -f);
}

inline Mat4 Mat4RotationQuat(Quat q) noexcept {
    const float xx = q.x * q.x;
    const float yy = q.y * q.y;
    const float zz = q.z * q.z;
    const float xy = q.x * q.y;
    const float xz = q.x * q.z;
    const float yz = q.y * q.z;
    const float wx = q.w * q.x;
    const float wy = q.w * q.y;
    const float wz = q.w * q.z;

    return {
        Vec4{1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy), 0.0f},
        Vec4{2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx), 0.0f},
        Vec4{2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy), 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

inline Mat4 Mat4LookAtRH(Vec3 eye, Vec3 target, Vec3 worldUp) noexcept {
    const Vec3 forward = Normalize(target - eye, {0.0f, 0.0f, -1.0f});
    Vec3 right = Cross(forward, worldUp);
    if (LengthSq(right) <= 1e-8f) {
        right = Cross(forward, {0.0f, 0.0f, 1.0f});
    }
    right = Normalize(right, {1.0f, 0.0f, 0.0f});
    const Vec3 up = Cross(right, forward);

    return {
        Vec4{right.x, up.x, -forward.x, 0.0f},
        Vec4{right.y, up.y, -forward.y, 0.0f},
        Vec4{right.z, up.z, -forward.z, 0.0f},
        Vec4{-Dot(right, eye), -Dot(up, eye), Dot(forward, eye), 1.0f},
    };
}

// Right-handed perspective projection with D3D12 depth range [0, 1].
inline Mat4 Mat4PerspectiveRH_ZO(float fovYRadians, float aspect, float nearZ, float farZ) noexcept {
    const float safeFov = std::clamp(fovYRadians, 0.01f, 3.10f);
    const float safeAspect = std::max(aspect, 1e-4f);
    const float safeRange = (std::abs(nearZ - farZ) > 1e-5f) ? (nearZ - farZ) : -1e-5f;
    const float f = 1.0f / std::tan(safeFov * 0.5f);
    const float invRange = 1.0f / safeRange;
    return {
        Vec4{f / safeAspect, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, f, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, farZ * invRange, -1.0f},
        Vec4{0.0f, 0.0f, nearZ * farZ * invRange, 0.0f},
    };
}

inline float Lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline Vec3 LerpVec3(Vec3 a, Vec3 b, float t) noexcept {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

inline Quat NlerpQuat(Quat a, Quat b, float t) noexcept {
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
    }
    return QuatNormalize({
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t,
    });
}

inline Vec3 MoveTowardsXZ(Vec3 current, Vec3 target, float maxDelta) noexcept {
    const float dx = target.x - current.x;
    const float dz = target.z - current.z;
    const float distSq = dx * dx + dz * dz;
    if (distSq <= maxDelta * maxDelta || distSq <= 1e-12f) {
        return {target.x, current.y, target.z};
    }
    const float invDist = maxDelta / std::sqrt(distSq);
    return {current.x + dx * invDist, current.y, current.z + dz * invDist};
}

inline float SrgbToLinearChannel(float c) noexcept {
    const float s = std::max(c, 0.0f);
    return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
}

inline Vec3 SrgbToLinearVec3(Vec3 c) noexcept {
    return {SrgbToLinearChannel(c.x), SrgbToLinearChannel(c.y), SrgbToLinearChannel(c.z)};
}

// Right-handed orthographic projection with D3D12 depth range [0, 1].
inline Mat4 Mat4OrthoRH_ZO(float left, float right, float bottom, float top, float nearZ, float farZ) noexcept {
    const float invRL = 1.0f / (right - left);
    const float invTB = 1.0f / (top - bottom);
    const float invNF = 1.0f / (nearZ - farZ);
    return {
        Vec4{2.0f * invRL, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, 2.0f * invTB, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, invNF, 0.0f},
        Vec4{-(right + left) * invRL, -(top + bottom) * invTB, nearZ * invNF, 1.0f},
    };
}

inline Mat4 Mat4Inverse(const Mat4& m) noexcept {
    const float c00 = m.cols[2].z * m.cols[3].w - m.cols[3].z * m.cols[2].w;
    const float c02 = m.cols[1].z * m.cols[3].w - m.cols[3].z * m.cols[1].w;
    const float c03 = m.cols[1].z * m.cols[2].w - m.cols[2].z * m.cols[1].w;

    const float c04 = m.cols[2].y * m.cols[3].w - m.cols[3].y * m.cols[2].w;
    const float c06 = m.cols[1].y * m.cols[3].w - m.cols[3].y * m.cols[1].w;
    const float c07 = m.cols[1].y * m.cols[2].w - m.cols[2].y * m.cols[1].w;

    const float c08 = m.cols[2].y * m.cols[3].z - m.cols[3].y * m.cols[2].z;
    const float c10 = m.cols[1].y * m.cols[3].z - m.cols[3].y * m.cols[1].z;
    const float c11 = m.cols[1].y * m.cols[2].z - m.cols[2].y * m.cols[1].z;

    const float c12 = m.cols[2].x * m.cols[3].w - m.cols[3].x * m.cols[2].w;
    const float c14 = m.cols[1].x * m.cols[3].w - m.cols[3].x * m.cols[1].w;
    const float c15 = m.cols[1].x * m.cols[2].w - m.cols[2].x * m.cols[1].w;

    const float c16 = m.cols[2].x * m.cols[3].z - m.cols[3].x * m.cols[2].z;
    const float c18 = m.cols[1].x * m.cols[3].z - m.cols[3].x * m.cols[1].z;
    const float c19 = m.cols[1].x * m.cols[2].z - m.cols[2].x * m.cols[1].z;

    const float c20 = m.cols[2].x * m.cols[3].y - m.cols[3].x * m.cols[2].y;
    const float c22 = m.cols[1].x * m.cols[3].y - m.cols[3].x * m.cols[1].y;
    const float c23 = m.cols[1].x * m.cols[2].y - m.cols[2].x * m.cols[1].y;

    const Vec4 fac0{c00, c00, c02, c03};
    const Vec4 fac1{c04, c04, c06, c07};
    const Vec4 fac2{c08, c08, c10, c11};
    const Vec4 fac3{c12, c12, c14, c15};
    const Vec4 fac4{c16, c16, c18, c19};
    const Vec4 fac5{c20, c20, c22, c23};

    const Vec4 vec0{m.cols[1].x, m.cols[0].x, m.cols[0].x, m.cols[0].x};
    const Vec4 vec1{m.cols[1].y, m.cols[0].y, m.cols[0].y, m.cols[0].y};
    const Vec4 vec2{m.cols[1].z, m.cols[0].z, m.cols[0].z, m.cols[0].z};
    const Vec4 vec3{m.cols[1].w, m.cols[0].w, m.cols[0].w, m.cols[0].w};

    const auto mul4 = [](Vec4 a, Vec4 b) noexcept -> Vec4 { return {a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w}; };
    const auto add4 = [](Vec4 a, Vec4 b) noexcept -> Vec4 { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; };
    const auto sub4 = [](Vec4 a, Vec4 b) noexcept -> Vec4 { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; };

    const Vec4 inv0 = add4(sub4(mul4(vec1, fac0), mul4(vec2, fac1)), mul4(vec3, fac2));
    const Vec4 inv1 = add4(sub4(mul4(vec0, fac0), mul4(vec2, fac3)), mul4(vec3, fac4));
    const Vec4 inv2 = add4(sub4(mul4(vec0, fac1), mul4(vec1, fac3)), mul4(vec3, fac5));
    const Vec4 inv3 = add4(sub4(mul4(vec0, fac2), mul4(vec1, fac4)), mul4(vec2, fac5));

    const Vec4 signA{+1.0f, -1.0f, +1.0f, -1.0f};
    const Vec4 signB{-1.0f, +1.0f, -1.0f, +1.0f};

    Mat4 inv{
        mul4(inv0, signA),
        mul4(inv1, signB),
        mul4(inv2, signA),
        mul4(inv3, signB),
    };

    const float det = m.cols[0].x * inv.cols[0].x + m.cols[0].y * inv.cols[1].x +
        m.cols[0].z * inv.cols[2].x + m.cols[0].w * inv.cols[3].x;
    if (std::abs(det) <= 1e-12f) {
        return Mat4Identity();
    }
    const float invDet = 1.0f / det;
    for (auto& col : inv.cols) {
        col.x *= invDet;
        col.y *= invDet;
        col.z *= invDet;
        col.w *= invDet;
    }
    return inv;
}

struct FrustumPlanes {
    Vec4 planes[6]; // Normalized (nx, ny, nz, d) where dot(n, p) + d >= 0 is inside.
};

// Gribb-Hartmann frustum plane extraction for right-handed D3D12 [0, 1] clip space.
inline FrustumPlanes ExtractFrustumPlanes(const Mat4& vp) noexcept {
    const auto row = [&](int r) noexcept -> Vec4 {
        const auto get = [&](const Vec4& c) noexcept {
            return r == 0 ? c.x : (r == 1 ? c.y : (r == 2 ? c.z : c.w));
        };
        return {get(vp.cols[0]), get(vp.cols[1]), get(vp.cols[2]), get(vp.cols[3])};
    };
    const Vec4 r0 = row(0);
    const Vec4 r1 = row(1);
    const Vec4 r2 = row(2);
    const Vec4 r3 = row(3);

    const auto add = [](Vec4 a, Vec4 b) noexcept -> Vec4 { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; };
    const auto sub = [](Vec4 a, Vec4 b) noexcept -> Vec4 { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; };
    const auto normalizePlane = [](Vec4 p) noexcept -> Vec4 {
        const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
        if (len <= 1e-12f) {
            return {0.0f, 1.0f, 0.0f, 0.0f};
        }
        const float inv = 1.0f / len;
        return {p.x * inv, p.y * inv, p.z * inv, p.w * inv};
    };

    FrustumPlanes frustum{};
    frustum.planes[0] = normalizePlane(add(r3, r0)); // Left:   x + w >= 0
    frustum.planes[1] = normalizePlane(sub(r3, r0)); // Right:  w - x >= 0
    frustum.planes[2] = normalizePlane(add(r3, r1)); // Bottom: y + w >= 0
    frustum.planes[3] = normalizePlane(sub(r3, r1)); // Top:    w - y >= 0
    frustum.planes[4] = normalizePlane(r2);          // Near:   z >= 0 (D3D12 [0, 1])
    frustum.planes[5] = normalizePlane(sub(r3, r2)); // Far:    w - z >= 0
    return frustum;
}

inline bool SphereIntersectsFrustum(const FrustumPlanes& frustum, Vec3 center, float radius) noexcept {
    for (const Vec4& p : frustum.planes) {
        const float dist = p.x * center.x + p.y * center.y + p.z * center.z + p.w;
        if (dist < -radius) {
            return false;
        }
    }
    return true;
}

// Shadow cascade culling: skips the near plane (index 4) because with depthClamp enabled,
// casters behind the shadow near plane still project shadows forward into the cascade.
inline bool SphereIntersectsShadowFrustum(const FrustumPlanes& frustum, Vec3 center, float radius) noexcept {
    for (int i = 0; i < 6; ++i) {
        if (i == 4) {
            continue;
        }
        const Vec4& p = frustum.planes[i];
        const float dist = p.x * center.x + p.y * center.y + p.z * center.z + p.w;
        if (dist < -radius) {
            return false;
        }
    }
    return true;
}

inline bool AabbIntersectsFrustum(const FrustumPlanes& frustum, Vec3 boundsMin, Vec3 boundsMax) noexcept {
    for (const Vec4& p : frustum.planes) {
        const float px = (p.x >= 0.0f) ? boundsMax.x : boundsMin.x;
        const float py = (p.y >= 0.0f) ? boundsMax.y : boundsMin.y;
        const float pz = (p.z >= 0.0f) ? boundsMax.z : boundsMin.z;
        if (p.x * px + p.y * py + p.z * pz + p.w < 0.0f) {
            return false;
        }
    }
    return true;
}

inline bool AabbIntersectsShadowFrustum(const FrustumPlanes& frustum, Vec3 boundsMin, Vec3 boundsMax) noexcept {
    for (int i = 0; i < 6; ++i) {
        if (i == 4) {
            continue;
        }
        const Vec4& p = frustum.planes[i];
        const float px = (p.x >= 0.0f) ? boundsMax.x : boundsMin.x;
        const float py = (p.y >= 0.0f) ? boundsMax.y : boundsMin.y;
        const float pz = (p.z >= 0.0f) ? boundsMax.z : boundsMin.z;
        if (p.x * px + p.y * py + p.z * pz + p.w < 0.0f) {
            return false;
        }
    }
    return true;
}

inline bool SphereIntersectsAabb(Vec3 center, float radius, Vec3 boundsMin, Vec3 boundsMax) noexcept {
    const float cx = std::clamp(center.x, boundsMin.x, boundsMax.x);
    const float cy = std::clamp(center.y, boundsMin.y, boundsMax.y);
    const float cz = std::clamp(center.z, boundsMin.z, boundsMax.z);
    const float dx = center.x - cx;
    const float dy = center.y - cy;
    const float dz = center.z - cz;
    return (dx * dx + dy * dy + dz * dz) <= (radius * radius);
}

} // namespace gck
