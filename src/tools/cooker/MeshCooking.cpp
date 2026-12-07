#include "MeshCooking.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace gck::cooker {

Vec3 FallbackPerp(Vec3 n) noexcept {
    const Vec3 ref = std::abs(n.y) < 0.99f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    return Normalize(Cross(ref, n), {1.0f, 0.0f, 0.0f});
}

void GenerateFlatOrSmoothNormals(Mesh3DData& mesh) {
    const std::size_t vertCount = mesh.vertices.size();
    std::vector<Vec3> accum(vertCount, Vec3{0.0f, 0.0f, 0.0f});
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const std::uint32_t i0 = mesh.indices[i + 0];
        const std::uint32_t i1 = mesh.indices[i + 1];
        const std::uint32_t i2 = mesh.indices[i + 2];
        if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
            continue;
        }
        const Vec3& p0 = mesh.vertices[i0].position;
        const Vec3& p1 = mesh.vertices[i1].position;
        const Vec3& p2 = mesh.vertices[i2].position;
        const Vec3 faceNormal = Cross(p1 - p0, p2 - p0);
        accum[i0] += faceNormal;
        accum[i1] += faceNormal;
        accum[i2] += faceNormal;
    }
    for (std::size_t v = 0; v < vertCount; ++v) {
        mesh.vertices[v].normal = Normalize(accum[v], {0.0f, 1.0f, 0.0f});
    }
}

void GenerateTangents(Mesh3DData& mesh) {
    const std::size_t vertCount = mesh.vertices.size();
    std::vector<Vec3> tanAccum(vertCount, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<Vec3> bitanAccum(vertCount, Vec3{0.0f, 0.0f, 0.0f});

    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const std::uint32_t i0 = mesh.indices[i + 0];
        const std::uint32_t i1 = mesh.indices[i + 1];
        const std::uint32_t i2 = mesh.indices[i + 2];
        if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
            continue;
        }

        const Vertex3D& v0 = mesh.vertices[i0];
        const Vertex3D& v1 = mesh.vertices[i1];
        const Vertex3D& v2 = mesh.vertices[i2];

        const Vec3 dp1 = v1.position - v0.position;
        const Vec3 dp2 = v2.position - v0.position;
        const float du1 = v1.u - v0.u;
        const float dv1 = v1.v - v0.v;
        const float du2 = v2.u - v0.u;
        const float dv2 = v2.v - v0.v;

        const float det = du1 * dv2 - du2 * dv1;
        if (std::abs(det) <= 1e-12f) {
            continue;
        }
        const float invDet = 1.0f / det;
        const Vec3 t = (dp1 * dv2 - dp2 * dv1) * invDet;
        const Vec3 b = (dp2 * du1 - dp1 * du2) * invDet;

        tanAccum[i0] += t;
        tanAccum[i1] += t;
        tanAccum[i2] += t;
        bitanAccum[i0] += b;
        bitanAccum[i1] += b;
        bitanAccum[i2] += b;
    }

    for (std::size_t v = 0; v < mesh.vertices.size(); ++v) {
        const Vec3 n = mesh.vertices[v].normal;
        const Vec3 tRaw = tanAccum[v];
        const Vec3 tOrtho = tRaw - n * Dot(n, tRaw);
        if (LengthSq(tOrtho) > 1e-12f) {
            const Vec3 t = Normalize(tOrtho);
            const float w = Dot(Cross(n, t), bitanAccum[v]) < 0.0f ? -1.0f : 1.0f;
            mesh.vertices[v].tangent = {t.x, t.y, t.z, w};
        } else {
            const Vec3 t = FallbackPerp(n);
            mesh.vertices[v].tangent = {t.x, t.y, t.z, 1.0f};
        }
    }
}

SkinVertexWeights QuantizeSkinWeights(const std::uint32_t joints[4], const float rawWeights[4]) noexcept {
    std::array<float, 4> w{
        std::max(0.0f, rawWeights[0]),
        std::max(0.0f, rawWeights[1]),
        std::max(0.0f, rawWeights[2]),
        std::max(0.0f, rawWeights[3]),
    };
    const float sum = w[0] + w[1] + w[2] + w[3];
    if (sum <= 1e-6f) {
        w = {1.0f, 0.0f, 0.0f, 0.0f};
    } else {
        const float inv = 1.0f / sum;
        for (float& c : w) {
            c *= inv;
        }
    }

    SkinVertexWeights out{};
    std::size_t maxIdx = 0;
    for (std::size_t k = 0; k < 4; ++k) {
        out.joints[k] = static_cast<std::uint16_t>(std::min<std::uint32_t>(joints[k], 65535u));
        out.weights[k] = static_cast<std::uint8_t>(std::clamp(w[k] * 255.0f + 0.5f, 0.0f, 255.0f));
        if (w[k] > w[maxIdx]) {
            maxIdx = k;
        }
    }
    const int otherSum = static_cast<int>(out.weights[0]) + out.weights[1] + out.weights[2] + out.weights[3] -
        out.weights[maxIdx];
    out.weights[maxIdx] = static_cast<std::uint8_t>(std::clamp(255 - otherSum, 0, 255));
    return out;
}

void OptimizeMeshWithMeshoptimizer(Mesh3DData& mesh, std::vector<SkinVertexWeights>* weights) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return;
    }

    const std::size_t indexCount = mesh.indices.size();
    const std::size_t vertexCount = mesh.vertices.size();
    const bool hasWeights = weights && weights->size() == vertexCount;

    std::vector<unsigned int> remap(vertexCount);
    std::size_t uniqueVertices = 0;
    if (hasWeights) {
        struct PackedSkinnedVertex {
            Vertex3D vertex;
            SkinVertexWeights skin;
        };
        static_assert(sizeof(PackedSkinnedVertex) == 60, "PackedSkinnedVertex must have no padding");
        std::vector<PackedSkinnedVertex> packed(vertexCount);
        for (std::size_t i = 0; i < vertexCount; ++i) {
            packed[i] = {mesh.vertices[i], (*weights)[i]};
        }
        uniqueVertices = meshopt_generateVertexRemap(
            remap.data(), mesh.indices.data(), indexCount, packed.data(), vertexCount, sizeof(PackedSkinnedVertex));
    } else {
        uniqueVertices = meshopt_generateVertexRemap(
            remap.data(), mesh.indices.data(), indexCount, mesh.vertices.data(), vertexCount, sizeof(Vertex3D));
    }

    std::vector<std::uint32_t> remappedIndices(indexCount);
    meshopt_remapIndexBuffer(remappedIndices.data(), mesh.indices.data(), indexCount, remap.data());

    std::vector<Vertex3D> remappedVertices(uniqueVertices);
    meshopt_remapVertexBuffer(
        remappedVertices.data(), mesh.vertices.data(), vertexCount, sizeof(Vertex3D), remap.data());

    std::vector<SkinVertexWeights> remappedWeights;
    if (hasWeights) {
        remappedWeights.resize(uniqueVertices);
        meshopt_remapVertexBuffer(
            remappedWeights.data(), weights->data(), vertexCount, sizeof(SkinVertexWeights), remap.data());
    }

    meshopt_optimizeVertexCache(remappedIndices.data(), remappedIndices.data(), indexCount, uniqueVertices);
    meshopt_optimizeOverdraw(remappedIndices.data(), remappedIndices.data(), indexCount,
        &remappedVertices[0].position.x, uniqueVertices, sizeof(Vertex3D), 1.05f);

    if (hasWeights) {
        std::vector<unsigned int> fetchRemap(uniqueVertices);
        const std::size_t finalVertexCount = meshopt_optimizeVertexFetchRemap(
            fetchRemap.data(), remappedIndices.data(), indexCount, uniqueVertices);
        meshopt_remapIndexBuffer(remappedIndices.data(), remappedIndices.data(), indexCount, fetchRemap.data());

        std::vector<Vertex3D> fetchedVertices(finalVertexCount);
        meshopt_remapVertexBuffer(fetchedVertices.data(), remappedVertices.data(), uniqueVertices, sizeof(Vertex3D),
            fetchRemap.data());

        std::vector<SkinVertexWeights> fetchedWeights(finalVertexCount);
        meshopt_remapVertexBuffer(fetchedWeights.data(), remappedWeights.data(), uniqueVertices,
            sizeof(SkinVertexWeights), fetchRemap.data());

        mesh.vertices = std::move(fetchedVertices);
        *weights = std::move(fetchedWeights);
    } else {
        const std::size_t finalVertexCount = meshopt_optimizeVertexFetch(
            remappedVertices.data(), remappedIndices.data(), indexCount,
            remappedVertices.data(), uniqueVertices, sizeof(Vertex3D));
        remappedVertices.resize(finalVertexCount);
        mesh.vertices = std::move(remappedVertices);
    }
    mesh.indices = std::move(remappedIndices);
}

CookedMesh FinalizeCookedMesh(Mesh3DData mesh, std::vector<SkinVertexWeights> weights, bool generateLods) {
    CookedMesh out;
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return out;
    }

    out.localMin = mesh.vertices[0].position;
    out.localMax = mesh.vertices[0].position;
    for (const Vertex3D& v : mesh.vertices) {
        out.localMin.x = std::min(out.localMin.x, v.position.x);
        out.localMin.y = std::min(out.localMin.y, v.position.y);
        out.localMin.z = std::min(out.localMin.z, v.position.z);
        out.localMax.x = std::max(out.localMax.x, v.position.x);
        out.localMax.y = std::max(out.localMax.y, v.position.y);
        out.localMax.z = std::max(out.localMax.z, v.position.z);
    }
    out.boundingCenter = (out.localMin + out.localMax) * 0.5f;
    float maxRadiusSq = 0.0f;
    for (const Vertex3D& v : mesh.vertices) {
        maxRadiusSq = std::max(maxRadiusSq, LengthSq(v.position - out.boundingCenter));
    }
    out.boundingRadius = std::sqrt(maxRadiusSq);

    out.lodCount = 1u;
    out.lods[0] = {
        .baseIndex = 0u,
        .indexCount = static_cast<std::uint32_t>(mesh.indices.size()),
        .minScreenSize = 0.0f,
    };

    if (generateLods && mesh.indices.size() >= 450u) {
        struct LodStageSpec {
            float ratio;
            float targetError;
            float minScreenSize;
        };
        constexpr std::array<LodStageSpec, 3> kStages{{
            {.ratio = 0.50f, .targetError = 0.015f, .minScreenSize = 0.075f},
            {.ratio = 0.25f, .targetError = 0.035f, .minScreenSize = 0.032f},
            {.ratio = 0.12f, .targetError = 0.070f, .minScreenSize = 0.0f},
        }};
        constexpr float kNormalAttrWeights[3]{0.5f, 0.5f, 0.5f};

        std::vector<std::uint32_t> combinedIndices = mesh.indices;
        const std::vector<std::uint32_t>* prevIndices = &mesh.indices;
        std::vector<std::uint32_t> stageStorage[MaxMeshLods - 1u];

        for (std::size_t s = 0; s < kStages.size() && out.lodCount < MaxMeshLods; ++s) {
            const LodStageSpec& spec = kStages[s];
            const std::size_t rawTarget = static_cast<std::size_t>(
                static_cast<float>(mesh.indices.size()) * spec.ratio);
            const std::size_t targetCount = std::max<std::size_t>(36u, (rawTarget / 3u) * 3u);
            if (targetCount >= prevIndices->size()) {
                continue;
            }

            std::vector<std::uint32_t>& dst = stageStorage[out.lodCount - 1u];
            dst.resize(prevIndices->size());
            const std::size_t simplifiedCount = meshopt_simplifyWithAttributes(
                dst.data(),
                prevIndices->data(),
                prevIndices->size(),
                &mesh.vertices[0].position.x,
                mesh.vertices.size(),
                sizeof(Vertex3D),
                &mesh.vertices[0].normal.x,
                sizeof(Vertex3D),
                kNormalAttrWeights,
                3u,
                nullptr,
                targetCount,
                spec.targetError,
                0u,
                nullptr);

            if (simplifiedCount < 36u || (simplifiedCount % 3u) != 0u ||
                simplifiedCount > (prevIndices->size() * 82u) / 100u) {
                break;
            }

            dst.resize(simplifiedCount);
            std::vector<std::uint32_t> optimized(simplifiedCount);
            meshopt_optimizeVertexCache(optimized.data(), dst.data(), simplifiedCount, mesh.vertices.size());
            dst = std::move(optimized);

            const auto relBase = static_cast<std::uint32_t>(combinedIndices.size());
            const auto count = static_cast<std::uint32_t>(dst.size());
            combinedIndices.insert(combinedIndices.end(), dst.begin(), dst.end());
            out.lods[out.lodCount++] = {.baseIndex = relBase, .indexCount = count, .minScreenSize = spec.minScreenSize};
            prevIndices = &dst;
        }

        if (out.lodCount > 1u) {
            out.lods[0].minScreenSize = 0.16f;
        }
        out.lods[out.lodCount - 1u].minScreenSize = 0.0f;
        out.indices = std::move(combinedIndices);
    } else {
        out.indices = std::move(mesh.indices);
    }

    out.vertices = std::move(mesh.vertices);
    out.hasSkinning = !weights.empty() && weights.size() == out.vertices.size();
    if (out.hasSkinning) {
        out.skinWeights = std::move(weights);
    }
    return out;
}

Transform3D DecomposeColumnMajor4x4(const float m[16]) noexcept {
    Vec3 c0{m[0], m[1], m[2]};
    Vec3 c1{m[4], m[5], m[6]};
    Vec3 c2{m[8], m[9], m[10]};
    float sx = Length(c0);
    float sy = Length(c1);
    float sz = Length(c2);

    if (Dot(Cross(c0, c1), c2) < 0.0f) {
        sx = -sx;
        c0 = -c0;
    }

    const Vec3 r0 = std::abs(sx) > 1e-6f ? (c0 / std::abs(sx)) : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 r1 = std::abs(sy) > 1e-6f ? (c1 / std::abs(sy)) : Vec3{0.0f, 1.0f, 0.0f};
    const Vec3 r2 = std::abs(sz) > 1e-6f ? (c2 / std::abs(sz)) : Vec3{0.0f, 0.0f, 1.0f};

    return {
        .position = {m[12], m[13], m[14]},
        .rotation = QuatFromRotationColumns(r0, r1, r2),
        .scale = {sx, sy, sz},
    };
}

void ExpandBoundsWithMatrix(const float m[16], Vec3 localMin, Vec3 localMax,
    Vec3& boundsMin, Vec3& boundsMax, bool& hasBounds) noexcept {
    const std::array<float, 2> xs{localMin.x, localMax.x};
    const std::array<float, 2> ys{localMin.y, localMax.y};
    const std::array<float, 2> zs{localMin.z, localMax.z};

    for (float x : xs) {
        for (float y : ys) {
            for (float z : zs) {
                const Vec3 p{
                    m[0] * x + m[4] * y + m[8] * z + m[12],
                    m[1] * x + m[5] * y + m[9] * z + m[13],
                    m[2] * x + m[6] * y + m[10] * z + m[14],
                };
                if (!hasBounds) {
                    boundsMin = p;
                    boundsMax = p;
                    hasBounds = true;
                } else {
                    boundsMin.x = std::min(boundsMin.x, p.x);
                    boundsMin.y = std::min(boundsMin.y, p.y);
                    boundsMin.z = std::min(boundsMin.z, p.z);
                    boundsMax.x = std::max(boundsMax.x, p.x);
                    boundsMax.y = std::max(boundsMax.y, p.y);
                    boundsMax.z = std::max(boundsMax.z, p.z);
                }
            }
        }
    }
}

} // namespace gck::cooker
