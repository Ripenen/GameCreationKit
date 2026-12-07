#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"
#include "mid/Material.hpp"
#include "mid/Object3D.hpp"
#include "mid/Physics.hpp"
#include "mid/SceneRenderer3D.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace gck {

namespace ecs {
class EcsWorld;
}

struct TerrainDesc {
    std::uint32_t resolution = 257;       // Vertex grid side N (N x N samples, N >= 4).
    std::uint32_t chunkQuads = 64;        // Quads per render chunk side (4x4 chunks for 257x257).
    float worldSizeX = 300.0f;            // Total world extent along X in meters.
    float worldSizeZ = 300.0f;            // Total world extent along Z in meters.
    Vec3 origin{-150.0f, 0.0f, -150.0f};  // World position of grid sample (0, 0).
    float uvWorldScale = 1.0f;            // UV units per meter (1.0 -> material uvScale = 1/tileMeters).
    std::vector<float> heights;           // Row-major (x + z * resolution) heights in meters.
    std::shared_ptr<Material> material;   // Material assigned to all terrain chunks.
    float friction = 0.85f;
    float restitution = 0.05f;
};

// CPU-only terrain normals and chunked LOD mesh data prepared safely on a worker thread.
struct PreparedTerrain final {
    GCK_ENGINE_API PreparedTerrain() noexcept;
    GCK_ENGINE_API ~PreparedTerrain();
    PreparedTerrain(const PreparedTerrain&) = delete;
    PreparedTerrain& operator=(const PreparedTerrain&) = delete;
    GCK_ENGINE_API PreparedTerrain(PreparedTerrain&& other) noexcept;
    GCK_ENGINE_API PreparedTerrain& operator=(PreparedTerrain&& other) noexcept;

    bool IsValid() const noexcept { return data_ != nullptr; }
    GCK_ENGINE_API void SetMaterial(std::shared_ptr<Material> material) noexcept;

    struct Data;
    std::unique_ptr<Data> data_;
};

// Owns chunked render meshes and a single Jolt HeightFieldShape static collider for a terrain grid.
// Must not outlive the SceneRenderer3D and Physics instances used to create it.
class Terrain final {
public:
    Terrain() = default;
    GCK_ENGINE_API static PreparedTerrain PrepareCpu(TerrainDesc desc);
    GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects,
        TerrainDesc desc);
    GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, ecs::EcsWorld& world,
        TerrainDesc desc, std::uint64_t parentEntityId = 0);
    GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, ecs::EcsWorld& world,
        PreparedTerrain&& prepared, std::uint64_t parentEntityId = 0);
    GCK_ENGINE_API ~Terrain();

    Terrain(const Terrain&) = delete;
    Terrain& operator=(const Terrain&) = delete;
    GCK_ENGINE_API Terrain(Terrain&& other) noexcept;
    GCK_ENGINE_API Terrain& operator=(Terrain&& other) noexcept;

    GCK_ENGINE_API float SampleHeight(float worldX, float worldZ) const noexcept;
    GCK_ENGINE_API Vec3 SampleNormal(float worldX, float worldZ) const noexcept;

    std::uint32_t Resolution() const noexcept { return resolution_; }
    float WorldSizeX() const noexcept { return worldSizeX_; }
    float WorldSizeZ() const noexcept { return worldSizeZ_; }
    Vec3 Origin() const noexcept { return origin_; }
    std::span<const float> Heights() const noexcept { return heights_; }
    BodyId ColliderBody() const noexcept { return colliderBody_; }
    std::uint64_t RootEntityId() const noexcept { return rootEntityId_; }

private:
    void BuildFromPrepared(PreparedTerrain&& prepared, std::vector<Object3D>* outObjects, ecs::EcsWorld* outWorld,
        std::uint64_t parentEntityId);
    void ReleaseResources() noexcept;

    SceneRenderer3D* renderer_ = nullptr;
    Physics* physics_ = nullptr;
    ecs::EcsWorld* ecsWorld_ = nullptr;
    std::uint64_t rootEntityId_ = 0;
    BodyId colliderBody_{};
    std::vector<MeshHandle> chunkMeshes_;
    std::uint32_t resolution_ = 0;
    float worldSizeX_ = 0.0f;
    float worldSizeZ_ = 0.0f;
    float cellX_ = 1.0f;
    float cellZ_ = 1.0f;
    Vec3 origin_{};
    std::vector<float> heights_;
};

} // namespace gck
