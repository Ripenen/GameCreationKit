#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "mid/Terrain.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace gck {

struct NavMeshBuildSettings {
    float cellSize = 0.50f;             // XZ voxel size in meters.
    float cellHeight = 0.25f;           // Y voxel height in meters.
    float agentHeight = 1.85f;          // Agent standing height in meters.
    float agentRadius = 0.42f;          // Agent horizontal radius in meters.
    float agentMaxClimb = 0.48f;        // Maximum traversable step height in meters.
    float agentMaxSlopeDegrees = 42.0f; // Maximum walkable slope angle in degrees.
    int tileSizeCells = 64;             // Tile side in XZ cells (64 * 0.5m = 32m).
    int maxObstacles = 64;              // Dynamic obstacle budget for DetourTileCache.
    int maxCrowdAgents = 64;            // Agent budget for DetourCrowd.
};

struct NavObstacleId {
    std::uint32_t value = 0;

    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const NavObstacleId&) const noexcept = default;
};

struct NavAgentId {
    static constexpr std::int32_t Invalid = -1;
    std::int32_t value = Invalid;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return value >= 0 && generation != 0; }
    constexpr bool operator==(const NavAgentId&) const noexcept = default;
};

struct NavAgentDesc {
    Vec3 position{0.0f, 0.0f, 0.0f};
    float radius = 0.42f;
    float height = 1.85f;
    float maxAcceleration = 20.0f;
    float maxSpeed = 4.6f;
    float separationWeight = 2.4f;
};

struct NavAgentState {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    bool active = false;
    bool hasTarget = false;
};

// Accumulates static world triangle geometry (terrain heightfields, walls, buildings, props)
// before baking a tiled Recast & Detour NavMesh.
class NavMeshGeometry final {
public:
    GCK_ENGINE_API NavMeshGeometry() = default;
    GCK_ENGINE_API ~NavMeshGeometry() = default;

    // Appends a Terrain heightfield sampled every `sampleStride` vertices (1 = full grid, 2 = half grid).
    GCK_ENGINE_API void AddTerrain(const Terrain& terrain, std::uint32_t sampleStride = 2);
    // Thread-safe heightfield overload for building NavMesh geometry off the main thread.
    GCK_ENGINE_API void AddHeightfield(std::span<const float> heights, std::uint32_t resolution,
        float worldSizeX, float worldSizeZ, Vec3 origin, std::uint32_t sampleStride = 2);
    // Appends an oriented solid box (walls, buildings, target stands) into the bake geometry.
    GCK_ENGINE_API void AddBox(Vec3 center, Vec3 halfExtents, Quat rotation = QuatIdentity());
    // Appends an indexed triangle mesh transformed by `worldTransform`.
    GCK_ENGINE_API void AddMesh(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices,
        const Mat4& worldTransform = Mat4Identity());
    GCK_ENGINE_API void Clear() noexcept;

    std::span<const float> Vertices() const noexcept { return vertices_; }
    std::span<const int> Indices() const noexcept { return indices_; }
    bool Empty() const noexcept { return indices_.empty(); }

private:
    std::vector<float> vertices_;
    std::vector<int> indices_;
};

// RAII Recast/Detour navigation mesh with DetourTileCache dynamic OBB obstacles and DetourCrowd
// multi-agent steering & local collision avoidance (PIMPL hides Recast/Detour headers).
class NavMesh final {
public:
    GCK_ENGINE_API static std::unique_ptr<NavMesh> Build(const NavMeshGeometry& geometry,
        const NavMeshBuildSettings& settings = {});
    GCK_ENGINE_API ~NavMesh();

    NavMesh(const NavMesh&) = delete;
    NavMesh& operator=(const NavMesh&) = delete;

    // Dynamic obstacles cut out of overlapping tiles at runtime (e.g. parked vehicles, crates).
    GCK_ENGINE_API NavObstacleId AddBoxObstacle(Vec3 center, Vec3 halfExtents, float yawRadians);
    GCK_ENGINE_API void RemoveObstacle(NavObstacleId id);

    // Crowd agents with stable NavAgentId handles (zero heap allocations during Update()).
    GCK_ENGINE_API NavAgentId AddAgent(const NavAgentDesc& desc);
    GCK_ENGINE_API void RemoveAgent(NavAgentId id) noexcept;
    GCK_ENGINE_API void SetAgentActive(NavAgentId id, bool active, Vec3 teleportPosition = {}) noexcept;
    GCK_ENGINE_API void SyncAgentPosition(NavAgentId id, Vec3 position, bool resetVelocity = false) noexcept;
    GCK_ENGINE_API void SetAgentTarget(NavAgentId id, Vec3 targetPosition) noexcept;
    GCK_ENGINE_API void StopAgent(NavAgentId id) noexcept;
    GCK_ENGINE_API void SetAgentMaxSpeed(NavAgentId id, float maxSpeed) noexcept;
    GCK_ENGINE_API NavAgentState GetAgentState(NavAgentId id) const noexcept;

    // Steps DetourTileCache obstacle tile rebuilds and DetourCrowd agent movement.
    GCK_ENGINE_API void Update(float dt);

    // Direct point-to-point path query into caller-supplied waypoint buffer (zero heap allocations).
    GCK_ENGINE_API std::size_t FindPath(Vec3 start, Vec3 end, std::span<Vec3> outWaypoints) const noexcept;
    GCK_ENGINE_API std::optional<Vec3> FindNearestPoint(Vec3 position,
        Vec3 searchExtents = {4.0f, 8.0f, 4.0f}) const noexcept;

    GCK_ENGINE_API std::uint32_t TileCount() const noexcept;
    GCK_ENGINE_API std::uint32_t ActiveObstacleCount() const noexcept;

private:
    struct Impl;
    explicit NavMesh(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace gck
