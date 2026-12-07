#include "mid/Terrain.hpp"

#include "mid/Mesh3D.hpp"
#include "mid/Shadow.hpp"
#include "mid/ecs/EcsComponents.hpp"
#include "mid/ecs/EcsWorld.hpp"

#include <cstdio>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace gck {
namespace {

Vec4 ComputeTerrainTangent(Vec3 normal, Vec3 tangentDir, Vec3 expectedBitangent) noexcept {
    const Vec3 t = Normalize(tangentDir - normal * Dot(normal, tangentDir), {1.0f, 0.0f, 0.0f});
    const float w = Dot(Cross(normal, t), expectedBitangent) < 0.0f ? -1.0f : 1.0f;
    return {t.x, t.y, t.z, w};
}

std::vector<Vec3> ComputeGridNormals(std::span<const float> heights, std::uint32_t resolution,
    float cellX, float cellZ) {
    const std::size_t totalVerts = static_cast<std::size_t>(resolution) * resolution;
    std::vector<Vec3> normals(totalVerts, {0.0f, 1.0f, 0.0f});

    for (std::uint32_t iz = 0; iz < resolution; ++iz) {
        const std::uint32_t zPrev = iz > 0 ? iz - 1 : 0;
        const std::uint32_t zNext = iz + 1 < resolution ? iz + 1 : resolution - 1;
        const float spanZ = static_cast<float>(zNext - zPrev) * cellZ;

        for (std::uint32_t ix = 0; ix < resolution; ++ix) {
            const std::uint32_t xPrev = ix > 0 ? ix - 1 : 0;
            const std::uint32_t xNext = ix + 1 < resolution ? ix + 1 : resolution - 1;
            const float spanX = static_cast<float>(xNext - xPrev) * cellX;

            const float hL = heights[static_cast<std::size_t>(iz) * resolution + xPrev];
            const float hR = heights[static_cast<std::size_t>(iz) * resolution + xNext];
            const float hD = heights[static_cast<std::size_t>(zPrev) * resolution + ix];
            const float hU = heights[static_cast<std::size_t>(zNext) * resolution + ix];

            const float dhdx = spanX > 1e-5f ? (hR - hL) / spanX : 0.0f;
            const float dhdz = spanZ > 1e-5f ? (hU - hD) / spanZ : 0.0f;
            normals[static_cast<std::size_t>(iz) * resolution + ix] =
                Normalize({-dhdx, 1.0f, -dhdz}, {0.0f, 1.0f, 0.0f});
        }
    }
    return normals;
}

struct TerrainChunkMeshData {
    Mesh3DData baseMesh;
    std::vector<MeshLodLevel> extraLods;
    float baseMinScreenSize = 0.0f;
};

void AppendTransitionRing(std::vector<std::uint32_t>& indices, std::uint32_t vertsX,
    std::uint32_t minX, std::uint32_t minZ, std::uint32_t maxX, std::uint32_t maxZ, std::uint32_t outerStep) {
    const std::uint32_t innerStep = outerStep * 2u;
    const auto idx = [vertsX](std::uint32_t x, std::uint32_t z) noexcept -> std::uint32_t {
        return z * vertsX + x;
    };
    const auto pushTri = [&indices](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        indices.push_back(a);
        indices.push_back(b);
        indices.push_back(c);
    };

    // 4 corner cells (innerStep x innerStep, 2:1 edge fan with CCW +Y winding).
    {
        const std::uint32_t c = idx(minX + innerStep, minZ + innerStep);
        for (std::uint32_t k = 0; k < 2u; ++k) {
            pushTri(c, idx(minX + (k + 1u) * outerStep, minZ), idx(minX + k * outerStep, minZ));
            pushTri(c, idx(minX, minZ + k * outerStep), idx(minX, minZ + (k + 1u) * outerStep));
        }
    }
    {
        const std::uint32_t c = idx(maxX - innerStep, minZ + innerStep);
        for (std::uint32_t k = 0; k < 2u; ++k) {
            pushTri(c, idx(maxX - innerStep + (k + 1u) * outerStep, minZ),
                idx(maxX - innerStep + k * outerStep, minZ));
            pushTri(c, idx(maxX, minZ + (k + 1u) * outerStep), idx(maxX, minZ + k * outerStep));
        }
    }
    {
        const std::uint32_t c = idx(minX + innerStep, maxZ - innerStep);
        for (std::uint32_t k = 0; k < 2u; ++k) {
            pushTri(c, idx(minX, maxZ - innerStep + k * outerStep),
                idx(minX, maxZ - innerStep + (k + 1u) * outerStep));
            pushTri(c, idx(minX + k * outerStep, maxZ), idx(minX + (k + 1u) * outerStep, maxZ));
        }
    }
    {
        const std::uint32_t c = idx(maxX - innerStep, maxZ - innerStep);
        for (std::uint32_t k = 0; k < 2u; ++k) {
            pushTri(c, idx(maxX, maxZ - innerStep + (k + 1u) * outerStep),
                idx(maxX, maxZ - innerStep + k * outerStep));
            pushTri(c, idx(maxX - innerStep + k * outerStep, maxZ),
                idx(maxX - innerStep + (k + 1u) * outerStep, maxZ));
        }
    }

    // North & South 2:1 transition strips.
    for (std::uint32_t qx = minX + innerStep; qx < maxX - innerStep; qx += innerStep) {
        {
            const std::uint32_t a = idx(qx, minZ + innerStep);
            const std::uint32_t b = idx(qx + innerStep, minZ + innerStep);
            const std::uint32_t m = idx(qx + outerStep, minZ);
            pushTri(a, m, idx(qx, minZ));
            pushTri(a, b, m);
            pushTri(b, idx(qx + innerStep, minZ), m);
        }
        {
            const std::uint32_t a = idx(qx, maxZ - innerStep);
            const std::uint32_t b = idx(qx + innerStep, maxZ - innerStep);
            const std::uint32_t m = idx(qx + outerStep, maxZ);
            pushTri(a, idx(qx, maxZ), m);
            pushTri(a, m, b);
            pushTri(b, m, idx(qx + innerStep, maxZ));
        }
    }

    // West & East 2:1 transition strips.
    for (std::uint32_t qz = minZ + innerStep; qz < maxZ - innerStep; qz += innerStep) {
        {
            const std::uint32_t a = idx(minX + innerStep, qz);
            const std::uint32_t b = idx(minX + innerStep, qz + innerStep);
            const std::uint32_t m = idx(minX, qz + outerStep);
            pushTri(a, idx(minX, qz), m);
            pushTri(a, m, b);
            pushTri(b, m, idx(minX, qz + innerStep));
        }
        {
            const std::uint32_t a = idx(maxX - innerStep, qz);
            const std::uint32_t b = idx(maxX - innerStep, qz + innerStep);
            const std::uint32_t m = idx(maxX, qz + outerStep);
            pushTri(a, m, idx(maxX, qz));
            pushTri(a, b, m);
            pushTri(b, idx(maxX, qz + innerStep), m);
        }
    }
}

std::vector<std::uint32_t> BuildChunkIndicesForStep(std::uint32_t quadsX, std::uint32_t quadsZ, std::uint32_t step) {
    const std::uint32_t vertsX = quadsX + 1u;
    const auto idx = [vertsX](std::uint32_t x, std::uint32_t z) noexcept -> std::uint32_t {
        return z * vertsX + x;
    };

    const std::uint32_t lodQuadsX = quadsX / step;
    const std::uint32_t lodQuadsZ = quadsZ / step;
    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(lodQuadsX) * lodQuadsZ * 6u +
                    static_cast<std::size_t>(quadsX + quadsZ) * 6u);

    std::uint32_t minX = 0u;
    std::uint32_t minZ = 0u;
    std::uint32_t maxX = quadsX;
    std::uint32_t maxZ = quadsZ;
    for (std::uint32_t outerStep = 1u; outerStep < step; outerStep *= 2u) {
        AppendTransitionRing(indices, vertsX, minX, minZ, maxX, maxZ, outerStep);
        const std::uint32_t inset = outerStep * 2u;
        minX += inset;
        minZ += inset;
        maxX -= inset;
        maxZ -= inset;
    }

    for (std::uint32_t qz = minZ; qz < maxZ; qz += step) {
        for (std::uint32_t qx = minX; qx < maxX; qx += step) {
            const std::uint32_t i00 = idx(qx, qz);
            const std::uint32_t i10 = idx(qx + step, qz);
            const std::uint32_t i01 = idx(qx, qz + step);
            const std::uint32_t i11 = idx(qx + step, qz + step);

            // Match Jolt HeightFieldShape diagonal split: (x, z) -> (x + s, z + s).
            indices.push_back(i00);
            indices.push_back(i01);
            indices.push_back(i11);

            indices.push_back(i00);
            indices.push_back(i11);
            indices.push_back(i10);
        }
    }

    return indices;
}

TerrainChunkMeshData BuildChunkMeshWithLods(std::span<const float> heights, std::span<const Vec3> normals,
    std::uint32_t resolution, std::uint32_t startX, std::uint32_t startZ, std::uint32_t endX, std::uint32_t endZ,
    Vec3 origin, float cellX, float cellZ, float uvWorldScale,
    std::vector<std::pair<std::uint64_t, TerrainChunkMeshData>>& indexCache) {
    const std::uint32_t vertsX = endX - startX + 1u;
    const std::uint32_t vertsZ = endZ - startZ + 1u;
    const std::uint32_t quadsX = endX - startX;
    const std::uint32_t quadsZ = endZ - startZ;

    TerrainChunkMeshData result;
    result.baseMesh.vertices.reserve(static_cast<std::size_t>(vertsX) * vertsZ);

    for (std::uint32_t iz = startZ; iz <= endZ; ++iz) {
        const float localZ = static_cast<float>(iz) * cellZ;
        const float worldZ = origin.z + localZ;
        const float v = localZ * uvWorldScale;

        for (std::uint32_t ix = startX; ix <= endX; ++ix) {
            const std::size_t gridIdx = static_cast<std::size_t>(iz) * resolution + ix;
            const float localX = static_cast<float>(ix) * cellX;
            const float worldX = origin.x + localX;
            const float u = localX * uvWorldScale;

            const Vec3 n = normals[gridIdx];
            const Vec4 tangent = ComputeTerrainTangent(n, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            result.baseMesh.vertices.push_back({{worldX, origin.y + heights[gridIdx], worldZ}, n, tangent, u, v});
        }
    }

    const std::uint64_t cacheKey = (static_cast<std::uint64_t>(quadsX) << 32u) | quadsZ;
    const TerrainChunkMeshData* cached = nullptr;
    for (const auto& entry : indexCache) {
        if (entry.first == cacheKey) {
            cached = &entry.second;
            break;
        }
    }
    if (!cached) {
        TerrainChunkMeshData templateData;
        templateData.baseMesh.indices = BuildChunkIndicesForStep(quadsX, quadsZ, 1u);
        templateData.baseMinScreenSize = 1.05f;

        constexpr std::array<std::pair<std::uint32_t, float>, 2> kLodSteps{{
            {2u, 0.58f},
            {4u, 0.0f},
        }};
        for (const auto& [step, minScreenSize] : kLodSteps) {
            if ((quadsX % step) == 0u && (quadsZ % step) == 0u &&
                (quadsX / step) >= 4u && (quadsZ / step) >= 4u) {
                templateData.extraLods.push_back({
                    .indices = BuildChunkIndicesForStep(quadsX, quadsZ, step),
                    .minScreenSize = minScreenSize,
                });
            }
        }
        if (templateData.extraLods.empty()) {
            templateData.baseMinScreenSize = 0.0f;
        } else {
            templateData.extraLods.back().minScreenSize = 0.0f;
        }
        indexCache.emplace_back(cacheKey, std::move(templateData));
        cached = &indexCache.back().second;
    }

    result.baseMesh.indices = cached->baseMesh.indices;
    result.extraLods = cached->extraLods;
    result.baseMinScreenSize = cached->baseMinScreenSize;
    return result;
}

struct TerrainCellSample {
    float fx = 0.0f;
    float fz = 0.0f;
    float h00 = 0.0f;
    float h10 = 0.0f;
    float h01 = 0.0f;
    float h11 = 0.0f;
};

TerrainCellSample SampleTerrainCell(std::span<const float> heights, std::uint32_t resolution,
    Vec3 origin, float cellX, float cellZ, float worldX, float worldZ) noexcept {
    const float safeX = std::isfinite(worldX) ? worldX : origin.x;
    const float safeZ = std::isfinite(worldZ) ? worldZ : origin.z;
    const float maxIdx = static_cast<float>(resolution - 1u);
    const float gx = std::clamp((safeX - origin.x) / cellX, 0.0f, maxIdx);
    const float gz = std::clamp((safeZ - origin.z) / cellZ, 0.0f, maxIdx);
    const std::uint32_t ix = std::min(static_cast<std::uint32_t>(gx), resolution - 2u);
    const std::uint32_t iz = std::min(static_cast<std::uint32_t>(gz), resolution - 2u);

    const std::size_t row0 = static_cast<std::size_t>(iz) * resolution;
    const std::size_t row1 = row0 + resolution;
    return {
        .fx = gx - static_cast<float>(ix),
        .fz = gz - static_cast<float>(iz),
        .h00 = heights[row0 + ix],
        .h10 = heights[row0 + ix + 1u],
        .h01 = heights[row1 + ix],
        .h11 = heights[row1 + ix + 1u],
    };
}

struct PreparedTerrainChunk {
    std::uint32_t chunkX = 0;
    std::uint32_t chunkZ = 0;
    TerrainChunkMeshData meshData;
};

} // namespace

struct PreparedTerrain::Data {
    TerrainDesc desc;
    float cellX = 1.0f;
    float cellZ = 1.0f;
    std::vector<PreparedTerrainChunk> chunks;
};

PreparedTerrain::PreparedTerrain() noexcept = default;
PreparedTerrain::~PreparedTerrain() = default;
PreparedTerrain::PreparedTerrain(PreparedTerrain&& other) noexcept = default;
PreparedTerrain& PreparedTerrain::operator=(PreparedTerrain&& other) noexcept = default;

void PreparedTerrain::SetMaterial(std::shared_ptr<Material> material) noexcept {
    if (data_) {
        data_->desc.material = std::move(material);
    }
}

PreparedTerrain Terrain::PrepareCpu(TerrainDesc desc) {
    if (desc.resolution < 4u || desc.heights.size() != static_cast<std::size_t>(desc.resolution) * desc.resolution) {
        throw std::invalid_argument("TerrainDesc requires resolution >= 4 and resolution * resolution height samples");
    }
    if (desc.worldSizeX <= 0.0f || desc.worldSizeZ <= 0.0f) {
        throw std::invalid_argument("TerrainDesc requires positive world extents");
    }

    const std::uint32_t totalQuads = desc.resolution - 1u;
    const float cellX = desc.worldSizeX / static_cast<float>(totalQuads);
    const float cellZ = desc.worldSizeZ / static_cast<float>(totalQuads);

    const std::vector<Vec3> normals = ComputeGridNormals(desc.heights, desc.resolution, cellX, cellZ);
    const std::uint32_t chunkQuads = std::clamp(desc.chunkQuads, 8u, totalQuads);
    const std::uint32_t chunksPerAxis = (totalQuads + chunkQuads - 1u) / chunkQuads;

    PreparedTerrain prepared;
    prepared.data_ = std::make_unique<PreparedTerrain::Data>();
    auto& data = *prepared.data_;
    data.cellX = cellX;
    data.cellZ = cellZ;
    data.chunks.reserve(static_cast<std::size_t>(chunksPerAxis) * chunksPerAxis);

    std::vector<std::pair<std::uint64_t, TerrainChunkMeshData>> indexCache;
    std::uint32_t chunkZIdx = 0;
    for (std::uint32_t startZ = 0; startZ < totalQuads; startZ += chunkQuads, ++chunkZIdx) {
        const std::uint32_t endZ = std::min(startZ + chunkQuads, totalQuads);
        std::uint32_t chunkXIdx = 0;
        for (std::uint32_t startX = 0; startX < totalQuads; startX += chunkQuads, ++chunkXIdx) {
            const std::uint32_t endX = std::min(startX + chunkQuads, totalQuads);
            data.chunks.push_back(PreparedTerrainChunk{
                .chunkX = chunkXIdx,
                .chunkZ = chunkZIdx,
                .meshData = BuildChunkMeshWithLods(
                    desc.heights, normals, desc.resolution, startX, startZ, endX, endZ,
                    desc.origin, cellX, cellZ, desc.uvWorldScale, indexCache),
            });
        }
    }

    data.desc = std::move(desc);
    return prepared;
}

Terrain::Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects, TerrainDesc desc)
    : renderer_(&renderer), physics_(&physics) {
    BuildFromPrepared(PrepareCpu(std::move(desc)), &objects, nullptr, 0);
}

Terrain::Terrain(SceneRenderer3D& renderer, Physics& physics, ecs::EcsWorld& world,
    TerrainDesc desc, std::uint64_t parentEntityId)
    : renderer_(&renderer), physics_(&physics), ecsWorld_(&world) {
    BuildFromPrepared(PrepareCpu(std::move(desc)), nullptr, &world, parentEntityId);
}

Terrain::Terrain(SceneRenderer3D& renderer, Physics& physics, ecs::EcsWorld& world,
    PreparedTerrain&& prepared, std::uint64_t parentEntityId)
    : renderer_(&renderer), physics_(&physics), ecsWorld_(&world) {
    BuildFromPrepared(std::move(prepared), nullptr, &world, parentEntityId);
}

void Terrain::BuildFromPrepared(PreparedTerrain&& prepared, std::vector<Object3D>* outObjects, ecs::EcsWorld* outWorld,
    std::uint64_t parentEntityId) {
    if (!prepared.data_) {
        throw std::invalid_argument("Terrain::BuildFromPrepared requires valid PreparedTerrain");
    }
    std::unique_ptr<PreparedTerrain::Data> data = std::move(prepared.data_);
    TerrainDesc& desc = data->desc;

    resolution_ = desc.resolution;
    worldSizeX_ = desc.worldSizeX;
    worldSizeZ_ = desc.worldSizeZ;
    cellX_ = data->cellX;
    cellZ_ = data->cellZ;
    origin_ = desc.origin;
    heights_ = std::move(desc.heights);

    try {
        colliderBody_ = physics_->AddHeightField(HeightFieldColliderDesc{
            .samples = heights_,
            .sampleCount = resolution_,
            .offset = origin_,
            .scale = {cellX_, 1.0f, cellZ_},
            .friction = desc.friction,
            .restitution = desc.restitution,
        });

        chunkMeshes_.reserve(data->chunks.size());
        const std::size_t initialObjectCount = outObjects ? outObjects->size() : 0u;
        if (outObjects) {
            outObjects->reserve(initialObjectCount + data->chunks.size());
        }

        flecs::entity terrainRoot{};
        if (outWorld) {
            flecs::world& fw = outWorld->Raw();
            if (parentEntityId != 0) {
                const flecs::entity parentEnt(fw, parentEntityId);
                if (parentEnt.is_alive()) {
                    terrainRoot = fw.entity().child_of(parentEnt);
                }
            }
            if (!terrainRoot.is_valid()) {
                terrainRoot = fw.entity();
            }
            terrainRoot.set<ecs::LocalTransform>({})
                .set<ecs::WorldTransform>({});
            if (colliderBody_.IsValid()) {
                terrainRoot.set<ecs::RigidBodyComponent>({
                    .bodyId = colliderBody_,
                    .motionType = MotionType::Static,
                    .syncFromPhysics = false,
                });
            }
            rootEntityId_ = terrainRoot.id();
        }

        const Shadow terrainShadow{
            .cast = true,
            .receive = true,
            .bias = 0.0007f,
            .normalBias = 0.022f,
            .strength = 0.90f,
        };

        for (const PreparedTerrainChunk& chunk : data->chunks) {
            const MeshHandle mesh = renderer_->RegisterMeshWithLods(
                chunk.meshData.baseMesh, chunk.meshData.extraLods, chunk.meshData.baseMinScreenSize);
            chunkMeshes_.push_back(mesh);

            if (outObjects) {
                Object3D chunkObj(mesh, Transform3D{}, desc.material);
                chunkObj.AddExtension<Shadow>(terrainShadow);
                outObjects->push_back(std::move(chunkObj));
            }
            if (outWorld && terrainRoot.is_alive()) {
                char chunkName[48]{};
                std::snprintf(chunkName, sizeof(chunkName), "TerrainChunk_%u_%u", chunk.chunkX, chunk.chunkZ);
                outWorld->Raw().entity()
                    .child_of(terrainRoot)
                    .set_name(chunkName)
                    .set<ecs::LocalTransform>({})
                    .set<ecs::WorldTransform>({})
                    .set<ecs::MeshRenderer>({
                        .mesh = mesh,
                        .material = desc.material,
                        .colorTint = {1.0f, 1.0f, 1.0f},
                        .visible = true,
                    });
            }
        }
    } catch (...) {
        ReleaseResources();
        throw;
    }
}

Terrain::~Terrain() {
    ReleaseResources();
}

Terrain::Terrain(Terrain&& other) noexcept
    : renderer_(std::exchange(other.renderer_, nullptr)),
      physics_(std::exchange(other.physics_, nullptr)),
      ecsWorld_(std::exchange(other.ecsWorld_, nullptr)),
      rootEntityId_(std::exchange(other.rootEntityId_, 0u)),
      colliderBody_(std::exchange(other.colliderBody_, BodyId{})),
      chunkMeshes_(std::move(other.chunkMeshes_)),
      resolution_(std::exchange(other.resolution_, 0u)),
      worldSizeX_(std::exchange(other.worldSizeX_, 0.0f)),
      worldSizeZ_(std::exchange(other.worldSizeZ_, 0.0f)),
      cellX_(std::exchange(other.cellX_, 1.0f)),
      cellZ_(std::exchange(other.cellZ_, 1.0f)),
      origin_(std::exchange(other.origin_, Vec3{})),
      heights_(std::move(other.heights_)) {}

Terrain& Terrain::operator=(Terrain&& other) noexcept {
    if (this != &other) {
        ReleaseResources();
        renderer_ = std::exchange(other.renderer_, nullptr);
        physics_ = std::exchange(other.physics_, nullptr);
        ecsWorld_ = std::exchange(other.ecsWorld_, nullptr);
        rootEntityId_ = std::exchange(other.rootEntityId_, 0u);
        colliderBody_ = std::exchange(other.colliderBody_, BodyId{});
        chunkMeshes_ = std::move(other.chunkMeshes_);
        resolution_ = std::exchange(other.resolution_, 0u);
        worldSizeX_ = std::exchange(other.worldSizeX_, 0.0f);
        worldSizeZ_ = std::exchange(other.worldSizeZ_, 0.0f);
        cellX_ = std::exchange(other.cellX_, 1.0f);
        cellZ_ = std::exchange(other.cellZ_, 1.0f);
        origin_ = std::exchange(other.origin_, Vec3{});
        heights_ = std::move(other.heights_);
    }
    return *this;
}

void Terrain::ReleaseResources() noexcept {
    if (ecsWorld_ && rootEntityId_ != 0) {
        const flecs::entity root(ecsWorld_->Raw(), rootEntityId_);
        if (root.is_alive()) {
            root.destruct();
        }
        rootEntityId_ = 0;
        ecsWorld_ = nullptr;
    }
    if (physics_ && colliderBody_.IsValid()) {
        physics_->RemoveBody(colliderBody_);
        colliderBody_ = BodyId{};
    }
    if (renderer_) {
        for (const MeshHandle mesh : chunkMeshes_) {
            renderer_->UnregisterMesh(mesh);
        }
        chunkMeshes_.clear();
    }
    renderer_ = nullptr;
    physics_ = nullptr;
}

float Terrain::SampleHeight(float worldX, float worldZ) const noexcept {
    if (resolution_ < 2u || heights_.empty()) {
        return 0.0f;
    }

    const TerrainCellSample c = SampleTerrainCell(heights_, resolution_, origin_, cellX_, cellZ_, worldX, worldZ);
    if (c.fx <= c.fz) {
        return origin_.y + c.h00 + c.fz * (c.h01 - c.h00) + c.fx * (c.h11 - c.h01);
    }
    return origin_.y + c.h00 + c.fx * (c.h10 - c.h00) + c.fz * (c.h11 - c.h10);
}

Vec3 Terrain::SampleNormal(float worldX, float worldZ) const noexcept {
    if (resolution_ < 2u || heights_.empty()) {
        return {0.0f, 1.0f, 0.0f};
    }

    const TerrainCellSample c = SampleTerrainCell(heights_, resolution_, origin_, cellX_, cellZ_, worldX, worldZ);
    if (c.fx <= c.fz) {
        return Normalize({cellZ_ * (c.h01 - c.h11), cellX_ * cellZ_, cellX_ * (c.h00 - c.h01)},
            {0.0f, 1.0f, 0.0f});
    }
    return Normalize({cellZ_ * (c.h00 - c.h10), cellX_ * cellZ_, cellX_ * (c.h10 - c.h11)},
        {0.0f, 1.0f, 0.0f});
}

} // namespace gck
