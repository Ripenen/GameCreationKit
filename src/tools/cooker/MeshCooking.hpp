#pragma once

#include "core/Math3D.hpp"
#include "core/Transform3D.hpp"
#include "mid/Mesh3D.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace gck::cooker {

struct CookedLodRange {
    std::uint32_t baseIndex = 0;
    std::uint32_t indexCount = 0;
    float minScreenSize = 0.0f;
};

struct CookedMesh {
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices; // Contiguous [LOD0 | LOD1 | ... | LODk]
    std::vector<SkinVertexWeights> skinWeights;
    std::array<CookedLodRange, MaxMeshLods> lods{};
    std::uint32_t lodCount = 1;
    Vec3 localMin{0.0f, 0.0f, 0.0f};
    Vec3 localMax{0.0f, 0.0f, 0.0f};
    Vec3 boundingCenter{0.0f, 0.0f, 0.0f};
    float boundingRadius = 0.0f;
    bool hasSkinning = false;
};

Vec3 FallbackPerp(Vec3 n) noexcept;
void GenerateFlatOrSmoothNormals(Mesh3DData& mesh);
void GenerateTangents(Mesh3DData& mesh);
SkinVertexWeights QuantizeSkinWeights(const std::uint32_t joints[4], const float rawWeights[4]) noexcept;

void OptimizeMeshWithMeshoptimizer(Mesh3DData& mesh, std::vector<SkinVertexWeights>* weights = nullptr);

// Finalizes a mesh: computes AABB + bounding sphere, and generates LOD0..LOD3 using ResourceStore3D thresholds.
CookedMesh FinalizeCookedMesh(Mesh3DData mesh, std::vector<SkinVertexWeights> weights, bool generateLods);

Transform3D DecomposeColumnMajor4x4(const float m[16]) noexcept;
void ExpandBoundsWithMatrix(const float m[16], Vec3 localMin, Vec3 localMax,
    Vec3& boundsMin, Vec3& boundsMax, bool& hasBounds) noexcept;

} // namespace gck::cooker
