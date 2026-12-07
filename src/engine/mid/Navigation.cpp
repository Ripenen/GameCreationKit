#include "mid/Navigation.hpp"

#pragma warning(push, 0)
#include <DetourCommon.h>
#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourTileCache.h>
#include <DetourTileCacheBuilder.h>
#include <Recast.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gck {
namespace {

constexpr unsigned char kWalkableArea = 0;
constexpr unsigned short kWalkableFlag = 1;
constexpr int kExpectedLayersPerTile = 4;
constexpr int kMaxPathPolys = 256;

struct RcHeightfieldDeleter {
    void operator()(rcHeightfield* p) const noexcept { rcFreeHeightField(p); }
};
struct RcCompactHeightfieldDeleter {
    void operator()(rcCompactHeightfield* p) const noexcept { rcFreeCompactHeightfield(p); }
};
struct RcHeightfieldLayerSetDeleter {
    void operator()(rcHeightfieldLayerSet* p) const noexcept { rcFreeHeightfieldLayerSet(p); }
};
struct DtNavMeshDeleter {
    void operator()(dtNavMesh* p) const noexcept { dtFreeNavMesh(p); }
};
struct DtNavMeshQueryDeleter {
    void operator()(dtNavMeshQuery* p) const noexcept { dtFreeNavMeshQuery(p); }
};
struct DtTileCacheDeleter {
    void operator()(dtTileCache* p) const noexcept { dtFreeTileCache(p); }
};
struct DtCrowdDeleter {
    void operator()(dtCrowd* p) const noexcept { dtFreeCrowd(p); }
};

using RcHeightfieldPtr = std::unique_ptr<rcHeightfield, RcHeightfieldDeleter>;
using RcCompactHeightfieldPtr = std::unique_ptr<rcCompactHeightfield, RcCompactHeightfieldDeleter>;
using RcHeightfieldLayerSetPtr = std::unique_ptr<rcHeightfieldLayerSet, RcHeightfieldLayerSetDeleter>;
using DtNavMeshPtr = std::unique_ptr<dtNavMesh, DtNavMeshDeleter>;
using DtNavMeshQueryPtr = std::unique_ptr<dtNavMeshQuery, DtNavMeshQueryDeleter>;
using DtTileCachePtr = std::unique_ptr<dtTileCache, DtTileCacheDeleter>;
using DtCrowdPtr = std::unique_ptr<dtCrowd, DtCrowdDeleter>;

// Reusable linear arena allocator for DetourTileCache (zero heap allocations during obstacle updates).
struct LinearTileCacheAlloc final : dtTileCacheAlloc {
    std::vector<unsigned char> buffer;
    std::size_t top = 0;

    explicit LinearTileCacheAlloc(std::size_t capacityBytes = 512u * 1024u)
        : buffer(capacityBytes) {}

    void reset() override { top = 0; }

    void* alloc(const std::size_t size) override {
        const std::size_t alignedTop = (top + 15u) & ~std::size_t{15u};
        if (alignedTop + size > buffer.size()) {
            // Fallback for unexpectedly large single tile layers.
            return dtAlloc(size, DT_ALLOC_TEMP);
        }
        void* ptr = buffer.data() + alignedTop;
        top = alignedTop + size;
        return ptr;
    }

    void free(void* ptr) override {
        if (!ptr) {
            return;
        }
        const auto* bytePtr = static_cast<const unsigned char*>(ptr);
        const auto* beginPtr = buffer.data();
        const auto* endPtr = beginPtr + buffer.size();
        constexpr std::less<const unsigned char*> ptrLess{};
        if (!ptrLess(bytePtr, beginPtr) && ptrLess(bytePtr, endPtr)) {
            return;
        }
        dtFree(ptr);
    }
};

// Zero-overhead in-memory passthrough compressor for DetourTileCache tiles.
struct PassthroughCompressor final : dtTileCacheCompressor {
    int maxCompressedSize(const int bufferSize) override { return bufferSize; }

    dtStatus compress(const unsigned char* buffer, const int bufferSize,
        unsigned char* compressed, const int maxCompressedSize, int* compressedSize) override {
        if (!buffer || !compressed || !compressedSize || bufferSize > maxCompressedSize) {
            return DT_FAILURE;
        }
        std::memcpy(compressed, buffer, static_cast<std::size_t>(bufferSize));
        *compressedSize = bufferSize;
        return DT_SUCCESS;
    }

    dtStatus decompress(const unsigned char* compressed, const int compressedSize,
        unsigned char* buffer, const int maxBufferSize, int* bufferSize) override {
        if (!compressed || !buffer || !bufferSize || compressedSize > maxBufferSize) {
            return DT_FAILURE;
        }
        std::memcpy(buffer, compressed, static_cast<std::size_t>(compressedSize));
        *bufferSize = compressedSize;
        return DT_SUCCESS;
    }
};

// Marks walkable tile polygons with kWalkableFlag so Detour queries & DetourCrowd traverse them.
struct DefaultTileCacheMeshProcess final : dtTileCacheMeshProcess {
    void process(struct dtNavMeshCreateParams* params, unsigned char* polyAreas,
        unsigned short* polyFlags) override {
        for (int i = 0; i < params->polyCount; ++i) {
            if (polyAreas[i] == DT_TILECACHE_WALKABLE_AREA) {
                polyAreas[i] = kWalkableArea;
                polyFlags[i] = kWalkableFlag;
            }
        }
    }
};

dtCrowdAgentParams BuildCrowdParams(const NavAgentDesc& desc) noexcept {
    dtCrowdAgentParams ap{};
    ap.radius = std::max(desc.radius, 0.1f);
    ap.height = std::max(desc.height, 0.5f);
    ap.maxAcceleration = std::max(desc.maxAcceleration, 1.0f);
    ap.maxSpeed = std::max(desc.maxSpeed, 0.1f);
    ap.collisionQueryRange = ap.radius * 12.0f;
    ap.pathOptimizationRange = ap.radius * 30.0f;
    ap.separationWeight = std::max(desc.separationWeight, 0.0f);
    ap.updateFlags = DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OPTIMIZE_VIS |
        DT_CROWD_OBSTACLE_AVOIDANCE | DT_CROWD_SEPARATION;
    ap.obstacleAvoidanceType = 0;
    ap.queryFilterType = 0;
    ap.userData = nullptr;
    return ap;
}

} // namespace

void NavMeshGeometry::AddHeightfield(std::span<const float> heights, std::uint32_t resolution,
    float worldSizeX, float worldSizeZ, Vec3 origin, std::uint32_t sampleStride) {
    if (resolution < 2u || heights.size() < static_cast<std::size_t>(resolution) * resolution ||
        worldSizeX <= 0.0f || worldSizeZ <= 0.0f) {
        return;
    }
    const std::uint32_t stride = std::max(sampleStride, 1u);

    std::vector<std::uint32_t> gridCoords;
    gridCoords.reserve(resolution / stride + 2u);
    for (std::uint32_t i = 0; i < resolution - 1u; i += stride) {
        gridCoords.push_back(i);
    }
    gridCoords.push_back(resolution - 1u);

    const std::size_t side = gridCoords.size();
    const int baseVertex = static_cast<int>(vertices_.size() / 3u);
    vertices_.reserve(vertices_.size() + side * side * 3u);
    indices_.reserve(indices_.size() + (side - 1u) * (side - 1u) * 6u);

    const float invMaxIdx = 1.0f / static_cast<float>(resolution - 1u);
    for (std::size_t gz = 0; gz < side; ++gz) {
        const std::uint32_t iz = gridCoords[gz];
        const float wz = origin.z + (static_cast<float>(iz) * invMaxIdx) * worldSizeZ;
        const std::size_t rowOffset = static_cast<std::size_t>(iz) * resolution;
        for (std::size_t gx = 0; gx < side; ++gx) {
            const std::uint32_t ix = gridCoords[gx];
            const float wx = origin.x + (static_cast<float>(ix) * invMaxIdx) * worldSizeX;
            const float wy = origin.y + heights[rowOffset + ix];
            vertices_.push_back(wx);
            vertices_.push_back(wy);
            vertices_.push_back(wz);
        }
    }

    // CCW winding when viewed from +Y along the (0,0)-(1,1) diagonal matching Terrain.cpp & Physics.
    for (std::size_t gz = 0; gz + 1u < side; ++gz) {
        for (std::size_t gx = 0; gx + 1u < side; ++gx) {
            const int v00 = baseVertex + static_cast<int>(gz * side + gx);
            const int v10 = v00 + 1;
            const int v01 = v00 + static_cast<int>(side);
            const int v11 = v01 + 1;

            indices_.push_back(v00);
            indices_.push_back(v01);
            indices_.push_back(v11);

            indices_.push_back(v00);
            indices_.push_back(v11);
            indices_.push_back(v10);
        }
    }
}

void NavMeshGeometry::AddTerrain(const Terrain& terrain, std::uint32_t sampleStride) {
    AddHeightfield(terrain.Heights(), terrain.Resolution(), terrain.WorldSizeX(),
        terrain.WorldSizeZ(), terrain.Origin(), sampleStride);
}

void NavMeshGeometry::AddBox(Vec3 center, Vec3 halfExtents, Quat rotation) {
    static constexpr std::array<Vec3, 8> kUnitCorners{{
        {-1.0f, -1.0f, -1.0f},
        {+1.0f, -1.0f, -1.0f},
        {+1.0f, +1.0f, -1.0f},
        {-1.0f, +1.0f, -1.0f},
        {-1.0f, -1.0f, +1.0f},
        {+1.0f, -1.0f, +1.0f},
        {+1.0f, +1.0f, +1.0f},
        {-1.0f, +1.0f, +1.0f},
    }};
    static constexpr std::array<int, 36> kBoxIndices{{
        0, 2, 1, 0, 3, 2, // -Z
        4, 5, 6, 4, 6, 7, // +Z
        0, 4, 7, 0, 7, 3, // -X
        1, 2, 6, 1, 6, 5, // +X
        3, 7, 6, 3, 6, 2, // +Y
        0, 1, 5, 0, 5, 4, // -Y
    }};

    const Quat q = QuatNormalize(rotation);
    const int baseVertex = static_cast<int>(vertices_.size() / 3u);
    vertices_.reserve(vertices_.size() + 24u);
    for (const Vec3 c : kUnitCorners) {
        const Vec3 local{c.x * halfExtents.x, c.y * halfExtents.y, c.z * halfExtents.z};
        const Vec3 world = center + QuatRotate(q, local);
        vertices_.push_back(world.x);
        vertices_.push_back(world.y);
        vertices_.push_back(world.z);
    }

    indices_.reserve(indices_.size() + kBoxIndices.size());
    for (const int idx : kBoxIndices) {
        indices_.push_back(baseVertex + idx);
    }
}

void NavMeshGeometry::AddMesh(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices,
    const Mat4& worldTransform) {
    if (vertices.empty() || indices.size() < 3u) {
        return;
    }
    const std::size_t currentVerts = vertices_.size() / 3u;
    if (currentVerts + vertices.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return;
    }
    const int baseVertex = static_cast<int>(currentVerts);
    vertices_.reserve(vertices_.size() + vertices.size() * 3u);
    for (const Vec3& v : vertices) {
        const Vec4 w = worldTransform * Vec4{v.x, v.y, v.z, 1.0f};
        vertices_.push_back(w.x);
        vertices_.push_back(w.y);
        vertices_.push_back(w.z);
    }

    const Vec4& c0 = worldTransform.cols[0];
    const Vec4& c1 = worldTransform.cols[1];
    const Vec4& c2 = worldTransform.cols[2];
    const float det3x3 =
        c0.x * (c1.y * c2.z - c2.y * c1.z) -
        c1.x * (c0.y * c2.z - c2.y * c0.z) +
        c2.x * (c0.y * c1.z - c1.y * c0.z);
    const bool flipWinding = (det3x3 < 0.0f);

    const std::size_t vertCount = vertices.size();
    const std::size_t triCount = indices.size() / 3u;
    indices_.reserve(indices_.size() + triCount * 3u);
    for (std::size_t t = 0; t < triCount; ++t) {
        const std::uint32_t i0 = indices[t * 3u + 0u];
        const std::uint32_t i1 = indices[t * 3u + 1u];
        const std::uint32_t i2 = indices[t * 3u + 2u];
        if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
            continue;
        }
        indices_.push_back(baseVertex + static_cast<int>(i0));
        indices_.push_back(baseVertex + static_cast<int>(flipWinding ? i2 : i1));
        indices_.push_back(baseVertex + static_cast<int>(flipWinding ? i1 : i2));
    }
}

void NavMeshGeometry::Clear() noexcept {
    vertices_.clear();
    indices_.clear();
}

struct NavMesh::Impl {
    struct AgentSlot {
        bool allocated = false;
        bool active = false;
        int crowdIndex = -1;
        std::uint32_t generation = 1;
        NavAgentDesc desc{};
    };

    LinearTileCacheAlloc tileAlloc{};
    PassthroughCompressor tileCompressor{};
    DefaultTileCacheMeshProcess meshProcess{};

    DtNavMeshPtr navMesh;
    DtNavMeshQueryPtr navQuery;
    DtTileCachePtr tileCache;
    DtCrowdPtr crowd;

    dtQueryFilter defaultFilter{};
    std::vector<AgentSlot> agents;
    std::unordered_set<dtObstacleRef> activeObstacles;
    std::uint32_t tileCount = 0;
    bool tileCacheDirty = false;

    mutable std::mutex queryPoolMutex;
    mutable std::vector<DtNavMeshQueryPtr> queryPool;

    // Pre-allocated scratch buffers for main-thread SetAgentTarget (zero per-call heap allocations).
    std::array<dtPolyRef, kMaxPathPolys> polyScratch_{};
    std::array<dtPolyRef, kMaxPathPolys> bestCorridor_{};
    std::array<dtPolyRef, kMaxPathPolys> candCorridor_{};
    std::array<dtPolyRef, kMaxPathPolys> leg1Scratch_{};
    std::array<dtPolyRef, kMaxPathPolys> leg2Scratch_{};
    std::array<float, kMaxPathPolys * 3> straightScratch_{};

    AgentSlot* ResolveAgent(NavAgentId id) noexcept {
        if (!id.IsValid()) {
            return nullptr;
        }
        const auto idx = static_cast<std::size_t>(id.value);
        if (idx >= agents.size()) {
            return nullptr;
        }
        AgentSlot& slot = agents[idx];
        if (!slot.allocated || slot.generation != id.generation) {
            return nullptr;
        }
        return &slot;
    }

    const AgentSlot* ResolveAgent(NavAgentId id) const noexcept {
        if (!id.IsValid()) {
            return nullptr;
        }
        const auto idx = static_cast<std::size_t>(id.value);
        if (idx >= agents.size()) {
            return nullptr;
        }
        const AgentSlot& slot = agents[idx];
        if (!slot.allocated || slot.generation != id.generation) {
            return nullptr;
        }
        return &slot;
    }

    dtNavMeshQuery* AcquireQuery() const noexcept {
        if (!navMesh) {
            return nullptr;
        }
        {
            std::lock_guard lock(queryPoolMutex);
            if (!queryPool.empty()) {
                DtNavMeshQueryPtr q = std::move(queryPool.back());
                queryPool.pop_back();
                return q.release();
            }
        }
        DtNavMeshQueryPtr q(dtAllocNavMeshQuery());
        if (!q || dtStatusFailed(q->init(navMesh.get(), 2048))) {
            return nullptr;
        }
        return q.release();
    }

    void ReleaseQuery(dtNavMeshQuery* q) const noexcept {
        if (!q) {
            return;
        }
        try {
            DtNavMeshQueryPtr ptr(q);
            std::lock_guard lock(queryPoolMutex);
            queryPool.push_back(std::move(ptr));
        } catch (...) {
            dtFreeNavMeshQuery(q);
        }
    }
};

NavMesh::NavMesh(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

NavMesh::~NavMesh() = default;

std::unique_ptr<NavMesh> NavMesh::Build(const NavMeshGeometry& geometry, const NavMeshBuildSettings& settings) {
    if (geometry.Empty()) {
        throw std::invalid_argument("NavMesh::Build requires non-empty NavMeshGeometry");
    }

    const std::span<const float> verts = geometry.Vertices();
    const std::span<const int> tris = geometry.Indices();
    const int vertCount = static_cast<int>(verts.size() / 3u);
    const int triCount = static_cast<int>(tris.size() / 3u);
    if (vertCount < 3 || triCount < 1) {
        throw std::invalid_argument("NavMesh::Build received insufficient triangle geometry");
    }

    const float cs = std::max(settings.cellSize, 0.10f);
    const float ch = std::max(settings.cellHeight, 0.05f);
    const int tileCells = std::clamp(settings.tileSizeCells, 16, 128);
    const float tileWorldSize = static_cast<float>(tileCells) * cs;

    // Ensure voxel quantization on steep walkable slopes never trips rcFilterLedgeSpans:
    // adjacent cells separated by cs can differ in height by cs * tan(slope) plus one ch step.
    const float slopeRad = std::clamp(settings.agentMaxSlopeDegrees, 1.0f, 80.0f) * (std::numbers::pi_v<float> / 180.0f);
    const float slopeClimbMeters = cs * std::tan(slopeRad) + ch;
    const float effectiveMaxClimb = std::max(settings.agentMaxClimb, slopeClimbMeters);

    float bmin[3]{};
    float bmax[3]{};
    rcCalcBounds(verts.data(), vertCount, bmin, bmax);
    // Add modest vertical headroom so obstacles and agents never clip the top/bottom of tile bounds.
    bmin[1] -= 1.0f;
    bmax[1] += 4.0f;

    int gw = 0;
    int gh = 0;
    rcCalcGridSize(bmin, bmax, cs, &gw, &gh);
    const int tw = std::max(1, (gw + tileCells - 1) / tileCells);
    const int th = std::max(1, (gh + tileCells - 1) / tileCells);

    const std::int64_t maxTiles64 = static_cast<std::int64_t>(tw) * th * kExpectedLayersPerTile;
    if (maxTiles64 <= 0 || maxTiles64 > (1 << 14)) {
        throw std::runtime_error(
            "NavMesh tile count exceeds Detour 14-bit tile limit; increase cellSize or tileSizeCells");
    }
    const int maxTiles = static_cast<int>(maxTiles64);
    const int tileBits = static_cast<int>(dtIlog2(dtNextPow2(static_cast<unsigned int>(std::max(maxTiles, 1)))));
    const int polyBits = std::clamp(22 - tileBits, 1, 14);
    const int maxPolysPerTile = 1 << polyBits;

    auto impl = std::make_unique<Impl>();
    impl->defaultFilter.setIncludeFlags(kWalkableFlag);
    impl->defaultFilter.setExcludeFlags(0);

    impl->navMesh.reset(dtAllocNavMesh());
    if (!impl->navMesh) {
        throw std::runtime_error("Detour: failed to allocate dtNavMesh");
    }
    dtNavMeshParams navParams{};
    rcVcopy(navParams.orig, bmin);
    navParams.tileWidth = tileWorldSize;
    navParams.tileHeight = tileWorldSize;
    navParams.maxTiles = maxTiles;
    navParams.maxPolys = maxPolysPerTile;
    if (dtStatusFailed(impl->navMesh->init(&navParams))) {
        throw std::runtime_error("Detour: failed to initialize dtNavMesh");
    }

    impl->tileCache.reset(dtAllocTileCache());
    if (!impl->tileCache) {
        throw std::runtime_error("DetourTileCache: failed to allocate dtTileCache");
    }
    dtTileCacheParams tcParams{};
    rcVcopy(tcParams.orig, bmin);
    tcParams.cs = cs;
    tcParams.ch = ch;
    tcParams.width = tileCells;
    tcParams.height = tileCells;
    tcParams.walkableHeight = settings.agentHeight;
    tcParams.walkableRadius = settings.agentRadius;
    tcParams.walkableClimb = effectiveMaxClimb;
    tcParams.maxSimplificationError = 0.85f;
    tcParams.maxTiles = maxTiles;
    tcParams.maxObstacles = std::max(settings.maxObstacles, 8);
    if (dtStatusFailed(impl->tileCache->init(&tcParams, &impl->tileAlloc, &impl->tileCompressor, &impl->meshProcess))) {
        throw std::runtime_error("DetourTileCache: failed to initialize dtTileCache");
    }

    rcConfig cfg{};
    cfg.cs = cs;
    cfg.ch = ch;
    cfg.walkableSlopeAngle = settings.agentMaxSlopeDegrees;
    cfg.walkableHeight = static_cast<int>(std::ceil(settings.agentHeight / ch));
    cfg.walkableClimb = std::max(1, static_cast<int>(std::ceil(effectiveMaxClimb / ch)));
    cfg.walkableRadius = static_cast<int>(std::ceil(settings.agentRadius / cs));
    cfg.maxEdgeLen = 12;
    cfg.maxSimplificationError = 0.85f;
    cfg.minRegionArea = 64;
    cfg.mergeRegionArea = 400;
    cfg.maxVertsPerPoly = 6;
    cfg.tileSize = tileCells;
    cfg.borderSize = cfg.walkableRadius + 3;
    cfg.width = cfg.tileSize + cfg.borderSize * 2;
    cfg.height = cfg.tileSize + cfg.borderSize * 2;
    cfg.detailSampleDist = 6.0f * cs;
    cfg.detailSampleMaxError = 1.0f * ch;

    const float borderWorld = static_cast<float>(cfg.borderSize) * cs;

    // Spatial bucket triangles into overlapping tiles once so each tile only rasterizes local geometry.
    std::vector<std::vector<int>> tileTris(static_cast<std::size_t>(tw) * static_cast<std::size_t>(th));
    const float invTileWorld = 1.0f / tileWorldSize;
    for (int t = 0; t < triCount; ++t) {
        const int i0 = tris[t * 3 + 0] * 3;
        const int i1 = tris[t * 3 + 1] * 3;
        const int i2 = tris[t * 3 + 2] * 3;
        const float minX = std::min({verts[i0], verts[i1], verts[i2]}) - borderWorld;
        const float maxX = std::max({verts[i0], verts[i1], verts[i2]}) + borderWorld;
        const float minZ = std::min({verts[i0 + 2], verts[i1 + 2], verts[i2 + 2]}) - borderWorld;
        const float maxZ = std::max({verts[i0 + 2], verts[i1 + 2], verts[i2 + 2]}) + borderWorld;

        const int tx0 = std::clamp(static_cast<int>(std::floor((minX - bmin[0]) * invTileWorld)), 0, tw - 1);
        const int tx1 = std::clamp(static_cast<int>(std::floor((maxX - bmin[0]) * invTileWorld)), 0, tw - 1);
        const int ty0 = std::clamp(static_cast<int>(std::floor((minZ - bmin[2]) * invTileWorld)), 0, th - 1);
        const int ty1 = std::clamp(static_cast<int>(std::floor((maxZ - bmin[2]) * invTileWorld)), 0, th - 1);

        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                tileTris[static_cast<std::size_t>(ty) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(tx)]
                    .push_back(t);
            }
        }
    }

    rcContext ctx(/*state=*/false);
    std::vector<int> localTris;
    std::vector<unsigned char> triAreas;

    for (int ty = 0; ty < th; ++ty) {
        for (int tx = 0; tx < tw; ++tx) {
            const auto& bucket = tileTris[static_cast<std::size_t>(ty) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(tx)];
            if (bucket.empty()) {
                continue;
            }

            rcConfig tcfg = cfg;
            tcfg.bmin[0] = bmin[0] + static_cast<float>(tx) * tileWorldSize - borderWorld;
            tcfg.bmin[1] = bmin[1];
            tcfg.bmin[2] = bmin[2] + static_cast<float>(ty) * tileWorldSize - borderWorld;
            tcfg.bmax[0] = bmin[0] + static_cast<float>(tx + 1) * tileWorldSize + borderWorld;
            tcfg.bmax[1] = bmax[1];
            tcfg.bmax[2] = bmin[2] + static_cast<float>(ty + 1) * tileWorldSize + borderWorld;

            RcHeightfieldPtr solid(rcAllocHeightfield());
            if (!solid || !rcCreateHeightfield(&ctx, *solid, tcfg.width, tcfg.height, tcfg.bmin, tcfg.bmax, tcfg.cs, tcfg.ch)) {
                continue;
            }

            const int localTriCount = static_cast<int>(bucket.size());
            localTris.resize(static_cast<std::size_t>(localTriCount) * 3u);
            for (int k = 0; k < localTriCount; ++k) {
                const int srcT = bucket[static_cast<std::size_t>(k)];
                localTris[static_cast<std::size_t>(k) * 3u + 0u] = tris[static_cast<std::size_t>(srcT) * 3u + 0u];
                localTris[static_cast<std::size_t>(k) * 3u + 1u] = tris[static_cast<std::size_t>(srcT) * 3u + 1u];
                localTris[static_cast<std::size_t>(k) * 3u + 2u] = tris[static_cast<std::size_t>(srcT) * 3u + 2u];
            }

            triAreas.assign(static_cast<std::size_t>(localTriCount), 0u);
            rcMarkWalkableTriangles(&ctx, tcfg.walkableSlopeAngle, verts.data(), vertCount,
                localTris.data(), localTriCount, triAreas.data());
            if (!rcRasterizeTriangles(&ctx, verts.data(), vertCount, localTris.data(), triAreas.data(),
                    localTriCount, *solid, tcfg.walkableClimb)) {
                continue;
            }

            rcFilterLowHangingWalkableObstacles(&ctx, tcfg.walkableClimb, *solid);
            rcFilterLedgeSpans(&ctx, tcfg.walkableHeight, tcfg.walkableClimb, *solid);
            rcFilterWalkableLowHeightSpans(&ctx, tcfg.walkableHeight, *solid);

            RcCompactHeightfieldPtr chf(rcAllocCompactHeightfield());
            if (!chf || !rcBuildCompactHeightfield(&ctx, tcfg.walkableHeight, tcfg.walkableClimb, *solid, *chf)) {
                continue;
            }
            if (!rcErodeWalkableArea(&ctx, tcfg.walkableRadius, *chf)) {
                continue;
            }

            RcHeightfieldLayerSetPtr lset(rcAllocHeightfieldLayerSet());
            if (!lset || !rcBuildHeightfieldLayers(&ctx, *chf, tcfg.borderSize, tcfg.walkableHeight, *lset)) {
                continue;
            }

            const int layerCount = std::min(lset->nlayers, kExpectedLayersPerTile);
            for (int li = 0; li < layerCount; ++li) {
                const rcHeightfieldLayer& layer = lset->layers[li];
                dtTileCacheLayerHeader header{};
                header.magic = DT_TILECACHE_MAGIC;
                header.version = DT_TILECACHE_VERSION;
                header.tx = tx;
                header.ty = ty;
                header.tlayer = li;
                dtVcopy(header.bmin, layer.bmin);
                dtVcopy(header.bmax, layer.bmax);
                header.width = static_cast<unsigned char>(layer.width);
                header.height = static_cast<unsigned char>(layer.height);
                header.minx = static_cast<unsigned char>(layer.minx);
                header.maxx = static_cast<unsigned char>(layer.maxx);
                header.miny = static_cast<unsigned char>(layer.miny);
                header.maxy = static_cast<unsigned char>(layer.maxy);
                header.hmin = static_cast<unsigned short>(layer.hmin);
                header.hmax = static_cast<unsigned short>(layer.hmax);

                unsigned char* tileData = nullptr;
                int tileDataSize = 0;
                if (dtStatusFailed(dtBuildTileCacheLayer(&impl->tileCompressor, &header,
                        layer.heights, layer.areas, layer.cons, &tileData, &tileDataSize))) {
                    continue;
                }
                if (dtStatusFailed(impl->tileCache->addTile(tileData, tileDataSize, DT_COMPRESSEDTILE_FREE_DATA, nullptr))) {
                    dtFree(tileData);
                    continue;
                }
            }

            if (dtStatusSucceed(impl->tileCache->buildNavMeshTilesAt(tx, ty, impl->navMesh.get()))) {
                ++impl->tileCount;
            }
        }
    }

    impl->navQuery.reset(dtAllocNavMeshQuery());
    if (!impl->navQuery || dtStatusFailed(impl->navQuery->init(impl->navMesh.get(), 2048))) {
        throw std::runtime_error("Detour: failed to initialize dtNavMeshQuery");
    }

    impl->crowd.reset(dtAllocCrowd());
    const int maxAgents = std::max(settings.maxCrowdAgents, 8);
    if (!impl->crowd || !impl->crowd->init(maxAgents, std::max(settings.agentRadius * 2.0f, 1.5f), impl->navMesh.get())) {
        throw std::runtime_error("DetourCrowd: failed to initialize dtCrowd");
    }
    impl->crowd->getEditableFilter(0)->setIncludeFlags(kWalkableFlag);
    impl->crowd->getEditableFilter(0)->setExcludeFlags(0);

    // High-quality RVO obstacle avoidance profile for smooth flanking around obstacles & teammates.
    dtObstacleAvoidanceParams rvo{};
    rvo.velBias = 0.5f;
    rvo.weightDesVel = 2.0f;
    rvo.weightCurVel = 0.75f;
    rvo.weightSide = 0.75f;
    rvo.weightToi = 2.5f;
    rvo.horizTime = 2.5f;
    rvo.gridSize = 33;
    rvo.adaptiveDivs = 7;
    rvo.adaptiveRings = 2;
    rvo.adaptiveDepth = 5;
    impl->crowd->setObstacleAvoidanceParams(0, &rvo);

    impl->agents.resize(static_cast<std::size_t>(maxAgents));

    return std::unique_ptr<NavMesh>(new NavMesh(std::move(impl)));
}

NavObstacleId NavMesh::AddBoxObstacle(Vec3 center, Vec3 halfExtents, float yawRadians) {
    if (!impl_ || !impl_->tileCache) {
        return {};
    }
    const float c[3]{center.x, center.y, center.z};
    const float he[3]{
        std::max(halfExtents.x, 0.1f),
        std::max(halfExtents.y, 0.1f),
        std::max(halfExtents.z, 0.1f),
    };
    dtObstacleRef ref = 0;
    if (dtStatusFailed(impl_->tileCache->addBoxObstacle(c, he, yawRadians, &ref)) || ref == 0) {
        return {};
    }
    impl_->activeObstacles.insert(ref);
    impl_->tileCacheDirty = true;
    return NavObstacleId{ref};
}

void NavMesh::RemoveObstacle(NavObstacleId id) {
    if (!impl_ || !impl_->tileCache || !id.IsValid()) {
        return;
    }
    if (dtStatusSucceed(impl_->tileCache->removeObstacle(id.value))) {
        impl_->activeObstacles.erase(id.value);
        impl_->tileCacheDirty = true;
    }
}

NavAgentId NavMesh::AddAgent(const NavAgentDesc& desc) {
    if (!impl_ || !impl_->crowd) {
        return {};
    }
    for (std::size_t i = 0; i < impl_->agents.size(); ++i) {
        auto& slot = impl_->agents[i];
        if (slot.allocated) {
            continue;
        }
        const float pos[3]{desc.position.x, desc.position.y, desc.position.z};
        const dtCrowdAgentParams params = BuildCrowdParams(desc);
        const int crowdIdx = impl_->crowd->addAgent(pos, &params);
        if (crowdIdx < 0) {
            return {};
        }
        if (slot.generation == 0) {
            slot.generation = 1;
        }
        slot.allocated = true;
        slot.active = true;
        slot.crowdIndex = crowdIdx;
        slot.desc = desc;
        return NavAgentId{static_cast<std::int32_t>(i), slot.generation};
    }
    return {};
}

void NavMesh::RemoveAgent(NavAgentId id) noexcept {
    if (!impl_ || !impl_->crowd) {
        return;
    }
    Impl::AgentSlot* slot = impl_->ResolveAgent(id);
    if (!slot) {
        return;
    }
    if (slot->crowdIndex >= 0) {
        impl_->crowd->removeAgent(slot->crowdIndex);
    }
    const std::uint32_t nextGen = (slot->generation + 1u == 0u) ? 1u : (slot->generation + 1u);
    *slot = {};
    slot->generation = nextGen;
}

void NavMesh::SetAgentActive(NavAgentId id, bool active, Vec3 teleportPosition) noexcept {
    if (!impl_ || !impl_->crowd) {
        return;
    }
    Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr) {
        return;
    }
    auto& slot = *slotPtr;
    if (!active) {
        if (slot.crowdIndex >= 0) {
            impl_->crowd->removeAgent(slot.crowdIndex);
            slot.crowdIndex = -1;
        }
        slot.active = false;
        return;
    }

    // Re-registering cleanly handles both activation and teleporting onto a new nav poly.
    if (slot.crowdIndex >= 0) {
        impl_->crowd->removeAgent(slot.crowdIndex);
        slot.crowdIndex = -1;
    }
    slot.desc.position = teleportPosition;
    const float pos[3]{teleportPosition.x, teleportPosition.y, teleportPosition.z};
    const dtCrowdAgentParams params = BuildCrowdParams(slot.desc);
    slot.crowdIndex = impl_->crowd->addAgent(pos, &params);
    slot.active = (slot.crowdIndex >= 0);
}

void NavMesh::SyncAgentPosition(NavAgentId id, Vec3 position, bool resetVelocity) noexcept {
    if (!impl_ || !impl_->crowd || !impl_->navQuery) {
        return;
    }
    const Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr || !slotPtr->active || slotPtr->crowdIndex < 0) {
        return;
    }
    const auto& slot = *slotPtr;
    dtCrowdAgent* ag = impl_->crowd->getEditableAgent(slot.crowdIndex);
    if (!ag || !ag->active) {
        return;
    }

    const float pos[3]{position.x, position.y, position.z};
    const float dx = position.x - ag->npos[0];
    const float dy = position.y - ag->npos[1];
    const float dz = position.z - ag->npos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    if (distSq < 0.0025f && !resetVelocity) {
        return;
    }

    if (distSq >= 0.0025f) {
        if (ag->state == DT_CROWDAGENT_STATE_WALKING && distSq < 3.5f * 3.5f
            && ag->corridor.movePosition(pos, impl_->navQuery.get(), &impl_->defaultFilter)) {
            dtVcopy(ag->npos, ag->corridor.getPos());
        } else {
            const float extents[3]{4.0f, 8.0f, 4.0f};
            dtPolyRef ref = 0;
            float nearest[3]{};
            if (dtStatusSucceed(impl_->navQuery->findNearestPoly(pos, extents, &impl_->defaultFilter, &ref, nearest))
                && ref != 0) {
                ag->corridor.reset(ref, nearest);
                dtVcopy(ag->npos, nearest);
                ag->state = DT_CROWDAGENT_STATE_WALKING;
                if (ag->targetState != DT_CROWDAGENT_TARGET_NONE && !resetVelocity) {
                    ag->targetState = DT_CROWDAGENT_TARGET_REQUESTING;
                }
            }
        }
    }

    if (resetVelocity) {
        dtVset(ag->vel, 0.0f, 0.0f, 0.0f);
        dtVset(ag->dvel, 0.0f, 0.0f, 0.0f);
        dtVset(ag->nvel, 0.0f, 0.0f, 0.0f);
    }
}

void NavMesh::SetAgentTarget(NavAgentId id, Vec3 targetPosition) noexcept {
    if (!impl_ || !impl_->crowd || !impl_->navQuery) {
        return;
    }
    const Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr || !slotPtr->active || slotPtr->crowdIndex < 0) {
        return;
    }
    const auto& slot = *slotPtr;

    const float target[3]{targetPosition.x, targetPosition.y, targetPosition.z};
    const float extents[3]{6.0f, 10.0f, 6.0f};
    dtPolyRef targetRef = 0;
    float nearestPt[3]{};
    if (dtStatusFailed(impl_->navQuery->findNearestPoly(target, extents, &impl_->defaultFilter, &targetRef, nearestPt))
        || targetRef == 0) {
        return;
    }

    dtCrowdAgent* ag = impl_->crowd->getEditableAgent(slot.crowdIndex);
    const dtPolyRef startRef = (ag && ag->active && ag->state == DT_CROWDAGENT_STATE_WALKING)
        ? ag->corridor.getFirstPoly()
        : 0;
    if (startRef == 0) {
        impl_->crowd->requestMoveTarget(slot.crowdIndex, targetRef, nearestPt);
        return;
    }

    auto applyCorridor = [&](const dtPolyRef* polys, int count) noexcept {
        if (count <= 0 || count >= kMaxPathPolys) {
            impl_->crowd->requestMoveTarget(slot.crowdIndex, targetRef, nearestPt);
            return;
        }
        ag->corridor.setCorridor(nearestPt, polys, count);
        ag->boundary.reset();
        ag->targetRef = targetRef;
        dtVcopy(ag->targetPos, nearestPt);
        ag->targetPathqRef = DT_PATHQ_INVALID;
        ag->targetReplan = false;
        ag->targetReplanTime = 0.0f;
        ag->partial = (polys[count - 1] != targetRef);
        ag->targetState = DT_CROWDAGENT_TARGET_VALID;
    };

    auto measureStraightLen = [&](const float* s, const float* e, const dtPolyRef* polys, int count) noexcept -> float {
        int straightCount = 0;
        if (dtStatusFailed(impl_->navQuery->findStraightPath(s, e, polys, count,
                impl_->straightScratch_.data(), nullptr, nullptr, &straightCount, kMaxPathPolys, 0))
            || straightCount <= 0) {
            return std::numeric_limits<float>::infinity();
        }
        float total = 0.0f;
        for (int i = 1; i < straightCount; ++i) {
            const float dx = impl_->straightScratch_[static_cast<std::size_t>(i) * 3u + 0u]
                - impl_->straightScratch_[static_cast<std::size_t>(i - 1) * 3u + 0u];
            const float dy = impl_->straightScratch_[static_cast<std::size_t>(i) * 3u + 1u]
                - impl_->straightScratch_[static_cast<std::size_t>(i - 1) * 3u + 1u];
            const float dz = impl_->straightScratch_[static_cast<std::size_t>(i) * 3u + 2u]
                - impl_->straightScratch_[static_cast<std::size_t>(i - 1) * 3u + 2u];
            total += std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        return total;
    };

    constexpr int kMaxCorridorPolys = kMaxPathPolys - 1;
    float hitT = 0.0f;
    float hitNormal[3]{};
    int rayPolyCount = 0;
    const dtStatus rayStatus = impl_->navQuery->raycast(
        startRef, ag->npos, nearestPt, &impl_->defaultFilter,
        &hitT, hitNormal, impl_->polyScratch_.data(), &rayPolyCount, kMaxCorridorPolys);
    if (dtStatusSucceed(rayStatus) && hitT >= 1.0f && rayPolyCount > 0
        && impl_->polyScratch_[static_cast<std::size_t>(rayPolyCount - 1)] == targetRef) {
        applyCorridor(impl_->polyScratch_.data(), rayPolyCount);
        return;
    }

    int bestCount = 0;
    if (dtStatusFailed(impl_->navQuery->findPath(
            startRef, targetRef, ag->npos, nearestPt, &impl_->defaultFilter,
            impl_->bestCorridor_.data(), &bestCount, kMaxCorridorPolys))
        || bestCount <= 0
        || impl_->bestCorridor_[static_cast<std::size_t>(bestCount - 1)] != targetRef) {
        impl_->crowd->requestMoveTarget(slot.crowdIndex, targetRef, nearestPt);
        return;
    }

    float bestLen = measureStraightLen(ag->npos, nearestPt, impl_->bestCorridor_.data(), bestCount);

    if (dtStatusSucceed(rayStatus) && hitT > 0.0f && hitT < 1.0f) {
        const float dx = nearestPt[0] - ag->npos[0];
        const float dz = nearestPt[2] - ag->npos[2];
        const float planarLen = std::hypot(dx, dz);
        if (planarLen > 0.25f) {
            const float dirX = dx / planarLen;
            const float dirZ = dz / planarLen;
            const float perpX = -dirZ;
            const float perpZ = dirX;
            const float hitX = ag->npos[0] + dx * hitT;
            const float hitY = ag->npos[1] + (nearestPt[1] - ag->npos[1]) * hitT;
            const float hitZ = ag->npos[2] + dz * hitT;

            constexpr std::array<float, 4> kOffsets{{-1.65f, +1.65f, -3.10f, +3.10f}};
            const float probeExtents[3]{1.25f, 4.0f, 1.25f};
            constexpr int kHalfMaxPolys = kMaxPathPolys / 2;

            for (const float off : kOffsets) {
                const float probe[3]{
                    hitX + perpX * off + dirX * 0.35f,
                    hitY,
                    hitZ + perpZ * off + dirZ * 0.35f,
                };
                dtPolyRef viaRef = 0;
                float viaPt[3]{};
                if (dtStatusFailed(impl_->navQuery->findNearestPoly(
                        probe, probeExtents, &impl_->defaultFilter, &viaRef, viaPt))
                    || viaRef == 0 || viaRef == startRef || viaRef == targetRef) {
                    continue;
                }
                const float snapDx = probe[0] - viaPt[0];
                const float snapDz = probe[2] - viaPt[2];
                if (snapDx * snapDx + snapDz * snapDz > 1.15f * 1.15f) {
                    continue;
                }

                int leg1Count = 0;
                if (dtStatusFailed(impl_->navQuery->findPath(
                        startRef, viaRef, ag->npos, viaPt, &impl_->defaultFilter,
                        impl_->leg1Scratch_.data(), &leg1Count, kHalfMaxPolys))
                    || leg1Count <= 0
                    || impl_->leg1Scratch_[static_cast<std::size_t>(leg1Count - 1)] != viaRef) {
                    continue;
                }

                int leg2Count = 0;
                if (dtStatusFailed(impl_->navQuery->findPath(
                        viaRef, targetRef, viaPt, nearestPt, &impl_->defaultFilter,
                        impl_->leg2Scratch_.data(), &leg2Count, kHalfMaxPolys))
                    || leg2Count <= 0
                    || impl_->leg2Scratch_[static_cast<std::size_t>(leg2Count - 1)] != targetRef) {
                    continue;
                }

                int candCount = 0;
                for (int i = 0; i < leg1Count && candCount < kMaxCorridorPolys; ++i) {
                    impl_->candCorridor_[static_cast<std::size_t>(candCount++)] =
                        impl_->leg1Scratch_[static_cast<std::size_t>(i)];
                }
                for (int i = 1; i < leg2Count && candCount < kMaxCorridorPolys; ++i) {
                    impl_->candCorridor_[static_cast<std::size_t>(candCount++)] =
                        impl_->leg2Scratch_[static_cast<std::size_t>(i)];
                }

                // Collapse simple polygon loops in O(N) using a stack-allocated linear-probe index table.
                constexpr std::size_t kLoopTableMask = 511u;
                std::array<dtPolyRef, kLoopTableMask + 1u> tableKeys{};
                std::array<int, kLoopTableMask + 1u> tableIndices{};
                int cleanCount = 0;
                for (int i = 0; i < candCount; ++i) {
                    const dtPolyRef p = impl_->candCorridor_[static_cast<std::size_t>(i)];
                    if (p == 0) {
                        continue;
                    }
                    std::size_t h = static_cast<std::size_t>((p * 11400714819323198485ull) >> 55u) & kLoopTableMask;
                    while (tableKeys[h] != 0 && tableKeys[h] != p) {
                        h = (h + 1u) & kLoopTableMask;
                    }
                    if (tableKeys[h] == p) {
                        const int prevIdx = tableIndices[h];
                        if (prevIdx >= 0 && prevIdx < cleanCount &&
                            impl_->candCorridor_[static_cast<std::size_t>(prevIdx)] == p) {
                            cleanCount = prevIdx + 1;
                            continue;
                        }
                    }
                    tableKeys[h] = p;
                    tableIndices[h] = cleanCount;
                    impl_->candCorridor_[static_cast<std::size_t>(cleanCount++)] = p;
                }
                candCount = cleanCount;
                if (candCount <= 0
                    || impl_->candCorridor_[static_cast<std::size_t>(candCount - 1)] != targetRef) {
                    continue;
                }

                const float candLen = measureStraightLen(ag->npos, nearestPt, impl_->candCorridor_.data(), candCount);
                if (candLen + 0.15f < bestLen) {
                    bestLen = candLen;
                    bestCount = candCount;
                    std::copy_n(impl_->candCorridor_.data(), static_cast<std::size_t>(candCount),
                        impl_->bestCorridor_.data());
                }
            }
        }
    }

    applyCorridor(impl_->bestCorridor_.data(), bestCount);
}

void NavMesh::StopAgent(NavAgentId id) noexcept {
    if (!impl_ || !impl_->crowd) {
        return;
    }
    const Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr || !slotPtr->active || slotPtr->crowdIndex < 0) {
        return;
    }
    const auto& slot = *slotPtr;
    impl_->crowd->resetMoveTarget(slot.crowdIndex);
    if (dtCrowdAgent* ag = impl_->crowd->getEditableAgent(slot.crowdIndex)) {
        dtVset(ag->vel, 0.0f, 0.0f, 0.0f);
        dtVset(ag->dvel, 0.0f, 0.0f, 0.0f);
        dtVset(ag->nvel, 0.0f, 0.0f, 0.0f);
    }
}

void NavMesh::SetAgentMaxSpeed(NavAgentId id, float maxSpeed) noexcept {
    if (!impl_ || !impl_->crowd) {
        return;
    }
    Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr) {
        return;
    }
    auto& slot = *slotPtr;
    slot.desc.maxSpeed = std::max(maxSpeed, 0.1f);
    if (slot.active && slot.crowdIndex >= 0) {
        if (const dtCrowdAgent* ag = impl_->crowd->getAgent(slot.crowdIndex)) {
            dtCrowdAgentParams params = ag->params;
            params.maxSpeed = slot.desc.maxSpeed;
            impl_->crowd->updateAgentParameters(slot.crowdIndex, &params);
        }
    }
}

NavAgentState NavMesh::GetAgentState(NavAgentId id) const noexcept {
    if (!impl_ || !impl_->crowd) {
        return {};
    }
    const Impl::AgentSlot* slotPtr = impl_->ResolveAgent(id);
    if (!slotPtr || !slotPtr->active || slotPtr->crowdIndex < 0) {
        return {};
    }
    const auto& slot = *slotPtr;
    const dtCrowdAgent* ag = impl_->crowd->getAgent(slot.crowdIndex);
    if (!ag || !ag->active) {
        return {};
    }
    return NavAgentState{
        .position = {ag->npos[0], ag->npos[1], ag->npos[2]},
        .velocity = {ag->vel[0], ag->vel[1], ag->vel[2]},
        .active = true,
        .hasTarget = (ag->targetState != DT_CROWDAGENT_TARGET_NONE && ag->targetState != DT_CROWDAGENT_TARGET_FAILED),
    };
}

void NavMesh::Update(float dt) {
    if (!impl_ || dt <= 0.0f) {
        return;
    }
    const float safeDt = std::min(dt, 0.05f);
    if (impl_->tileCache && impl_->navMesh && impl_->tileCacheDirty) {
        // Process up to 4 tile rebuild steps per frame so dynamic car obstacles apply promptly
        // without blocking the frame if multiple obstacles change simultaneously.
        bool upToDate = false;
        for (int step = 0; step < 4 && !upToDate; ++step) {
            impl_->tileCache->update(safeDt, impl_->navMesh.get(), &upToDate);
        }
        impl_->tileCacheDirty = !upToDate;
    }
    if (impl_->crowd) {
        impl_->crowd->update(safeDt, nullptr);
    }
}

std::size_t NavMesh::FindPath(Vec3 start, Vec3 end, std::span<Vec3> outWaypoints) const noexcept {
    if (!impl_ || outWaypoints.empty()) {
        return 0;
    }
    dtNavMeshQuery* query = impl_->AcquireQuery();
    if (!query) {
        return 0;
    }
    struct QueryGuard {
        const Impl* impl;
        dtNavMeshQuery* q;
        ~QueryGuard() noexcept { impl->ReleaseQuery(q); }
    } guard{impl_.get(), query};

    const float sPos[3]{start.x, start.y, start.z};
    const float ePos[3]{end.x, end.y, end.z};
    const float extents[3]{6.0f, 10.0f, 6.0f};

    dtPolyRef startRef = 0;
    dtPolyRef endRef = 0;
    float sNearest[3]{};
    float eNearest[3]{};
    if (dtStatusFailed(query->findNearestPoly(sPos, extents, &impl_->defaultFilter, &startRef, sNearest))
        || startRef == 0) {
        return 0;
    }
    if (dtStatusFailed(query->findNearestPoly(ePos, extents, &impl_->defaultFilter, &endRef, eNearest))
        || endRef == 0) {
        return 0;
    }

    std::array<dtPolyRef, kMaxPathPolys> polyScratch{};
    int polyCount = 0;
    if (dtStatusFailed(query->findPath(startRef, endRef, sNearest, eNearest, &impl_->defaultFilter,
            polyScratch.data(), &polyCount, kMaxPathPolys)) || polyCount <= 0) {
        return 0;
    }

    float actualEnd[3]{eNearest[0], eNearest[1], eNearest[2]};
    if (polyScratch[static_cast<std::size_t>(polyCount - 1)] != endRef) {
        query->closestPointOnPoly(polyScratch[static_cast<std::size_t>(polyCount - 1)],
            eNearest, actualEnd, nullptr);
    }

    std::array<float, kMaxPathPolys * 3> straightScratch{};
    int straightCount = 0;
    const int maxOut = std::min(static_cast<int>(outWaypoints.size()), kMaxPathPolys);
    if (dtStatusFailed(query->findStraightPath(sNearest, actualEnd, polyScratch.data(), polyCount,
            straightScratch.data(), nullptr, nullptr, &straightCount, maxOut, 0)) || straightCount <= 0) {
        return 0;
    }

    const std::size_t count = static_cast<std::size_t>(straightCount);
    for (std::size_t i = 0; i < count; ++i) {
        outWaypoints[i] = {
            straightScratch[i * 3u + 0u],
            straightScratch[i * 3u + 1u],
            straightScratch[i * 3u + 2u],
        };
    }
    return count;
}

std::optional<Vec3> NavMesh::FindNearestPoint(Vec3 position, Vec3 searchExtents) const noexcept {
    if (!impl_) {
        return std::nullopt;
    }
    dtNavMeshQuery* query = impl_->AcquireQuery();
    if (!query) {
        return std::nullopt;
    }
    struct QueryGuard {
        const Impl* impl;
        dtNavMeshQuery* q;
        ~QueryGuard() noexcept { impl->ReleaseQuery(q); }
    } guard{impl_.get(), query};

    const float pos[3]{position.x, position.y, position.z};
    const float ext[3]{searchExtents.x, searchExtents.y, searchExtents.z};
    dtPolyRef ref = 0;
    float nearest[3]{};
    if (dtStatusFailed(query->findNearestPoly(pos, ext, &impl_->defaultFilter, &ref, nearest)) || ref == 0) {
        return std::nullopt;
    }
    return Vec3{nearest[0], nearest[1], nearest[2]};
}

std::uint32_t NavMesh::TileCount() const noexcept {
    return impl_ ? impl_->tileCount : 0u;
}

std::uint32_t NavMesh::ActiveObstacleCount() const noexcept {
    return impl_ ? static_cast<std::uint32_t>(impl_->activeObstacles.size()) : 0u;
}

} // namespace gck
