#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"

#include <cstdint>
#include <vector>

namespace gck {

struct Vertex3D {
    Vec3 position;
    Vec3 normal;
    Vec4 tangent; // xyz = unit tangent (+U), w = bitangent handedness (+1 or -1)
    float u = 0.0f;
    float v = 0.0f;
};

static_assert(sizeof(Vertex3D) == 48, "Vertex3D must have no padding bytes for meshoptimizer hashing");

struct SkinVertexWeights {
    std::uint16_t joints[4]{0, 0, 0, 0};
    std::uint8_t weights[4]{255, 0, 0, 0}; // normalized [0..255], sum == 255
};

static_assert(sizeof(SkinVertexWeights) == 12, "SkinVertexWeights must be tightly packed (12 bytes)");

inline constexpr std::uint32_t MaxMeshLods = 4;

struct MeshLodLevel {
    std::vector<std::uint32_t> indices; // References the shared LOD0 vertex buffer
    float minScreenSize = 0.0f;         // Minimum projected bounding-sphere size / viewport height (0..1+)
};

struct Mesh3DData {
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices;
};

GCK_ENGINE_API Mesh3DData BuildCubeMesh(float size = 1.0f);
GCK_ENGINE_API Mesh3DData BuildPlaneMesh(float width = 1.0f, float depth = 1.0f, std::uint32_t subdivisions = 1);
GCK_ENGINE_API Mesh3DData BuildSphereMesh(float radius = 0.5f, std::uint32_t slices = 20, std::uint32_t stacks = 12);
GCK_ENGINE_API Mesh3DData BuildCylinderMesh(float radius = 0.5f, float height = 1.0f, std::uint32_t slices = 24);

} // namespace gck
