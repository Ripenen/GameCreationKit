#include "mid/Mesh3D.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace gck {
namespace {

Vec4 ComputeTangent(Vec3 normal, Vec3 tangentDir, Vec3 expectedBitangent) noexcept {
    // Gram-Schmidt orthogonalize tangent against normal and compute bitangent sign.
    const Vec3 t = Normalize(tangentDir - normal * Dot(normal, tangentDir), {1.0f, 0.0f, 0.0f});
    const float w = Dot(Cross(normal, t), expectedBitangent) < 0.0f ? -1.0f : 1.0f;
    return {t.x, t.y, t.z, w};
}

} // namespace

Mesh3DData BuildCubeMesh(float size) {
    const float h = size * 0.5f;
    Mesh3DData mesh;
    mesh.vertices.reserve(24);
    mesh.indices.reserve(36);

    const auto addFace = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, Vec3 normal) {
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        // p0=(u=0,v=1), p1=(u=1,v=1), p2=(u=1,v=0), p3=(u=0,v=0)
        const Vec4 tangent = ComputeTangent(normal, p1 - p0, p0 - p3);
        mesh.vertices.push_back({p0, normal, tangent, 0.0f, 1.0f});
        mesh.vertices.push_back({p1, normal, tangent, 1.0f, 1.0f});
        mesh.vertices.push_back({p2, normal, tangent, 1.0f, 0.0f});
        mesh.vertices.push_back({p3, normal, tangent, 0.0f, 0.0f});

        mesh.indices.push_back(base + 0);
        mesh.indices.push_back(base + 1);
        mesh.indices.push_back(base + 2);
        mesh.indices.push_back(base + 0);
        mesh.indices.push_back(base + 2);
        mesh.indices.push_back(base + 3);
    };

    // +Z (front)
    addFace({-h, -h, +h}, {+h, -h, +h}, {+h, +h, +h}, {-h, +h, +h}, {0.0f, 0.0f, 1.0f});
    // -Z (back)
    addFace({+h, -h, -h}, {-h, -h, -h}, {-h, +h, -h}, {+h, +h, -h}, {0.0f, 0.0f, -1.0f});
    // +X (right)
    addFace({+h, -h, +h}, {+h, -h, -h}, {+h, +h, -h}, {+h, +h, +h}, {1.0f, 0.0f, 0.0f});
    // -X (left)
    addFace({-h, -h, -h}, {-h, -h, +h}, {-h, +h, +h}, {-h, +h, -h}, {-1.0f, 0.0f, 0.0f});
    // +Y (top)
    addFace({-h, +h, +h}, {+h, +h, +h}, {+h, +h, -h}, {-h, +h, -h}, {0.0f, 1.0f, 0.0f});
    // -Y (bottom)
    addFace({-h, -h, -h}, {+h, -h, -h}, {+h, -h, +h}, {-h, -h, +h}, {0.0f, -1.0f, 0.0f});

    return mesh;
}

Mesh3DData BuildPlaneMesh(float width, float depth, std::uint32_t subdivisions) {
    const std::uint32_t segs = std::max<std::uint32_t>(subdivisions, 1);
    const std::uint32_t stride = segs + 1;

    Mesh3DData mesh;
    mesh.vertices.reserve(static_cast<std::size_t>(stride) * stride);
    mesh.indices.reserve(static_cast<std::size_t>(segs) * segs * 6);

    const float halfW = width * 0.5f;
    const float halfD = depth * 0.5f;
    const float invSegs = 1.0f / static_cast<float>(segs);
    const Vec3 normal{0.0f, 1.0f, 0.0f};
    const Vec4 tangent = ComputeTangent(normal, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f});

    for (std::uint32_t iz = 0; iz <= segs; ++iz) {
        const float v = static_cast<float>(iz) * invSegs;
        const float z = -halfD + v * depth;
        for (std::uint32_t ix = 0; ix <= segs; ++ix) {
            const float u = static_cast<float>(ix) * invSegs;
            const float x = -halfW + u * width;
            mesh.vertices.push_back({{x, 0.0f, z}, normal, tangent, u, v});
        }
    }

    for (std::uint32_t iz = 0; iz < segs; ++iz) {
        for (std::uint32_t ix = 0; ix < segs; ++ix) {
            const std::uint32_t i00 = iz * stride + ix;
            const std::uint32_t i10 = i00 + 1;
            const std::uint32_t i01 = i00 + stride;
            const std::uint32_t i11 = i01 + 1;
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i01);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i10);
        }
    }

    return mesh;
}

Mesh3DData BuildSphereMesh(float radius, std::uint32_t slices, std::uint32_t stacks) {
    const std::uint32_t segU = std::max<std::uint32_t>(slices, 4);
    const std::uint32_t segV = std::max<std::uint32_t>(stacks, 3);
    const std::uint32_t stride = segU + 1;

    Mesh3DData mesh;
    mesh.vertices.reserve(static_cast<std::size_t>(stride) * (segV + 1));
    mesh.indices.reserve(static_cast<std::size_t>(segU) * segV * 6);

    constexpr float kPi = std::numbers::pi_v<float>;
    constexpr float kTwoPi = 2.0f * kPi;

    for (std::uint32_t iv = 0; iv <= segV; ++iv) {
        const float v = static_cast<float>(iv) / static_cast<float>(segV);
        const float phi = kPi * v;
        const float sinPhi = std::sin(phi);
        const float cosPhi = std::cos(phi);
        for (std::uint32_t iu = 0; iu <= segU; ++iu) {
            const float u = static_cast<float>(iu) / static_cast<float>(segU);
            const float theta = kTwoPi * u;
            const float cosTheta = std::cos(theta);
            const float sinTheta = std::sin(theta);
            const Vec3 normal{sinPhi * cosTheta, cosPhi, sinPhi * sinTheta};
            const Vec3 dPdU{-sinTheta, 0.0f, cosTheta};
            const Vec3 dPdV{cosPhi * cosTheta, -sinPhi, cosPhi * sinTheta};
            const Vec4 tangent = ComputeTangent(normal, dPdU, dPdV);
            mesh.vertices.push_back({normal * radius, normal, tangent, u, v});
        }
    }

    for (std::uint32_t iv = 0; iv < segV; ++iv) {
        for (std::uint32_t iu = 0; iu < segU; ++iu) {
            const std::uint32_t i00 = iv * stride + iu;
            const std::uint32_t i10 = i00 + 1;
            const std::uint32_t i01 = i00 + stride;
            const std::uint32_t i11 = i01 + 1;
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i10);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i01);
        }
    }

    return mesh;
}

Mesh3DData BuildCylinderMesh(float radius, float height, std::uint32_t slices) {
    const std::uint32_t segU = std::max<std::uint32_t>(slices, 6);
    const float halfH = height * 0.5f;
    constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;

    Mesh3DData mesh;
    const std::uint32_t sideVertCount = (segU + 1u) * 2u;
    const std::uint32_t capVertCount = (segU + 2u) * 2u;
    mesh.vertices.reserve(sideVertCount + capVertCount);
    mesh.indices.reserve(static_cast<std::size_t>(segU) * 12u);

    // Side barrel (two rings: iu=0..segU bottom, iu=0..segU top)
    for (std::uint32_t ring = 0; ring < 2u; ++ring) {
        const float y = (ring == 0u) ? -halfH : halfH;
        const float v = (ring == 0u) ? 1.0f : 0.0f;
        for (std::uint32_t iu = 0; iu <= segU; ++iu) {
            const float u = static_cast<float>(iu) / static_cast<float>(segU);
            const float theta = kTwoPi * u;
            const float c = std::cos(theta);
            const float s = std::sin(theta);
            const Vec3 normal{c, 0.0f, s};
            const Vec3 tangentDir{-s, 0.0f, c};
            const Vec4 tangent = ComputeTangent(normal, tangentDir, {0.0f, -1.0f, 0.0f});
            mesh.vertices.push_back({{radius * c, y, radius * s}, normal, tangent, u, v});
        }
    }

    const std::uint32_t ringStride = segU + 1u;
    for (std::uint32_t iu = 0; iu < segU; ++iu) {
        const std::uint32_t b0 = iu;
        const std::uint32_t b1 = iu + 1u;
        const std::uint32_t t0 = ringStride + iu;
        const std::uint32_t t1 = ringStride + iu + 1u;
        mesh.indices.push_back(b0);
        mesh.indices.push_back(t0);
        mesh.indices.push_back(t1);
        mesh.indices.push_back(b0);
        mesh.indices.push_back(t1);
        mesh.indices.push_back(b1);
    }

    // Top (+Y) and Bottom (-Y) caps
    const auto addCap = [&](float y, Vec3 normal, bool flipWinding) {
        const auto centerIdx = static_cast<std::uint32_t>(mesh.vertices.size());
        const Vec4 tangent = ComputeTangent(normal, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, flipWinding ? 1.0f : -1.0f});
        mesh.vertices.push_back({{0.0f, y, 0.0f}, normal, tangent, 0.5f, 0.5f});

        const auto rimStart = static_cast<std::uint32_t>(mesh.vertices.size());
        for (std::uint32_t iu = 0; iu <= segU; ++iu) {
            const float theta = kTwoPi * (static_cast<float>(iu) / static_cast<float>(segU));
            const float c = std::cos(theta);
            const float s = std::sin(theta);
            mesh.vertices.push_back({
                {radius * c, y, radius * s},
                normal,
                tangent,
                0.5f + 0.5f * c,
                0.5f + 0.5f * s,
            });
        }

        for (std::uint32_t iu = 0; iu < segU; ++iu) {
            const std::uint32_t r0 = rimStart + iu;
            const std::uint32_t r1 = rimStart + iu + 1u;
            mesh.indices.push_back(centerIdx);
            if (flipWinding) {
                mesh.indices.push_back(r0);
                mesh.indices.push_back(r1);
            } else {
                mesh.indices.push_back(r1);
                mesh.indices.push_back(r0);
            }
        }
    };

    addCap(+halfH, {0.0f, 1.0f, 0.0f}, false);
    addCap(-halfH, {0.0f, -1.0f, 0.0f}, true);

    return mesh;
}

} // namespace gck
