#include "mid/renderer3d/StaticSceneBvh3D.hpp"

#include "mid/Shadow.hpp"
#include "mid/renderer3d/ObjectGeometry.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <limits>

namespace gck::detail3d {
namespace {

constexpr std::uint32_t NumSahBins = 8;
constexpr std::uint32_t MaxBvhDepth = 56; // Guarantees iterative stack[64] never overflows.

struct Aabb {
    Vec3 min{
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
    };
    Vec3 max{
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
    };

    void Expand(Vec3 p) noexcept {
        min.x = std::min(min.x, p.x);
        min.y = std::min(min.y, p.y);
        min.z = std::min(min.z, p.z);
        max.x = std::max(max.x, p.x);
        max.y = std::max(max.y, p.y);
        max.z = std::max(max.z, p.z);
    }

    void Expand(const Aabb& other) noexcept {
        Expand(other.min);
        Expand(other.max);
    }

    [[nodiscard]] float HalfSurfaceArea() const noexcept {
        const float dx = std::max(max.x - min.x, 0.0f);
        const float dy = std::max(max.y - min.y, 0.0f);
        const float dz = std::max(max.z - min.z, 0.0f);
        return dx * dy + dy * dz + dz * dx;
    }
};

struct SahBin {
    Aabb bounds{};
    std::uint32_t count = 0;
};

float AxisValue(Vec3 v, int axis) noexcept {
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

Vec3 ItemCentroid(const StaticSceneItem& item) noexcept {
    return (item.boundsMin + item.boundsMax) * 0.5f;
}

} // namespace

void StaticSceneBvh3D::Clear() noexcept {
    items_.clear();
    nodes_.clear();
}

void StaticSceneBvh3D::Rebuild(std::span<const Object3D> objects, const ResourceStore3D& resources) {
    items_.clear();
    nodes_.clear();
    if (objects.empty()) {
        return;
    }

    items_.reserve(objects.size());
    for (const Object3D& obj : objects) {
        const GpuMesh* mesh = resources.FindMesh(obj.Mesh());
        if (!mesh) {
            assert(false && "Static 3D object references an invalid or unregistered MeshHandle");
            continue;
        }

        ObjectGeometry geometry{};
        if (!BuildObjectGeometry(obj, *mesh, obj.transform, geometry)) {
            continue;
        }

        Vec3 worldMin{};
        Vec3 worldMax{};
        ComputeWorldAabb(geometry.world, mesh->boundsMin, mesh->boundsMax, worldMin, worldMax);
        if (geometry.skin != nullptr) {
            const Vec3 r{geometry.radius, geometry.radius, geometry.radius};
            const Vec3 sphereMin = geometry.center - r;
            const Vec3 sphereMax = geometry.center + r;
            worldMin.x = std::min(worldMin.x, sphereMin.x);
            worldMin.y = std::min(worldMin.y, sphereMin.y);
            worldMin.z = std::min(worldMin.z, sphereMin.z);
            worldMax.x = std::max(worldMax.x, sphereMax.x);
            worldMax.y = std::max(worldMax.y, sphereMax.y);
            worldMax.z = std::max(worldMax.z, sphereMax.z);
        }

        const Shadow* shadow = obj.GetExtension<Shadow>();
        if (!shadow && obj.material) {
            shadow = obj.material->GetExtension<Shadow>();
        }

        items_.push_back(StaticSceneItem{
            .object = obj,
            .world = geometry.world,
            .normalMatrix = geometry.normal,
            .worldCenter = geometry.center,
            .worldRadius = geometry.radius,
            .boundsMin = worldMin,
            .boundsMax = worldMax,
            .castShadow = shadow != nullptr && shadow->cast,
        });
    }

    if (items_.empty()) {
        return;
    }

    nodes_.reserve(items_.size() * 2u);
    nodes_.emplace_back();
    BuildNode(0u, 0u, static_cast<std::uint32_t>(items_.size()), 0u);
}

void StaticSceneBvh3D::BuildNode(std::uint32_t nodeIdx, std::uint32_t start, std::uint32_t count,
    std::uint32_t depth) {
    Aabb nodeBounds{};
    Aabb centroidBounds{};
    float maxCasterRadius = 0.0f;
    bool hasCasters = false;

    const std::uint32_t end = start + count;
    for (std::uint32_t i = start; i < end; ++i) {
        const StaticSceneItem& item = items_[i];
        nodeBounds.Expand(item.boundsMin);
        nodeBounds.Expand(item.boundsMax);
        centroidBounds.Expand(ItemCentroid(item));
        if (item.castShadow) {
            hasCasters = true;
            maxCasterRadius = std::max(maxCasterRadius, item.worldRadius);
        }
    }

    BvhNode& node = nodes_[nodeIdx];
    node.boundsMin = nodeBounds.min;
    node.boundsMax = nodeBounds.max;
    node.maxCasterRadius = maxCasterRadius;
    node.hasShadowCasters = hasCasters ? 1u : 0u;

    if (count <= MaxLeafItems || depth >= MaxBvhDepth) {
        node.leftFirst = start;
        node.itemCount = count;
        return;
    }

    const float parentArea = nodeBounds.HalfSurfaceArea();
    int bestAxis = -1;
    float bestSplitPos = 0.0f;
    float bestCost = std::numeric_limits<float>::max();

    for (int axis = 0; axis < 3; ++axis) {
        const float cMin = AxisValue(centroidBounds.min, axis);
        const float cMax = AxisValue(centroidBounds.max, axis);
        const float extent = cMax - cMin;
        if (extent <= 1e-5f) {
            continue;
        }

        std::array<SahBin, NumSahBins> bins{};
        const float scale = static_cast<float>(NumSahBins) / extent;
        for (std::uint32_t i = start; i < end; ++i) {
            const float c = AxisValue(ItemCentroid(items_[i]), axis);
            const std::uint32_t binIdx = std::min<std::uint32_t>(
                NumSahBins - 1u, static_cast<std::uint32_t>(std::max(0.0f, (c - cMin) * scale)));
            bins[binIdx].bounds.Expand(items_[i].boundsMin);
            bins[binIdx].bounds.Expand(items_[i].boundsMax);
            ++bins[binIdx].count;
        }

        std::array<float, NumSahBins - 1u> leftArea{};
        std::array<std::uint32_t, NumSahBins - 1u> leftCount{};
        Aabb leftBox{};
        std::uint32_t leftSum = 0;
        for (std::uint32_t b = 0; b + 1u < NumSahBins; ++b) {
            if (bins[b].count > 0u) {
                leftBox.Expand(bins[b].bounds);
                leftSum += bins[b].count;
            }
            leftCount[b] = leftSum;
            leftArea[b] = leftSum > 0u ? leftBox.HalfSurfaceArea() : 0.0f;
        }

        Aabb rightBox{};
        std::uint32_t rightSum = 0;
        for (std::uint32_t b = NumSahBins - 1u; b > 0u; --b) {
            if (bins[b].count > 0u) {
                rightBox.Expand(bins[b].bounds);
                rightSum += bins[b].count;
            }
            const std::uint32_t splitIdx = b - 1u;
            if (leftCount[splitIdx] == 0u || rightSum == 0u) {
                continue;
            }
            const float cost =
                leftArea[splitIdx] * static_cast<float>(leftCount[splitIdx]) +
                rightBox.HalfSurfaceArea() * static_cast<float>(rightSum);
            if (cost < bestCost) {
                bestCost = cost;
                bestAxis = axis;
                bestSplitPos = cMin + (static_cast<float>(b) / static_cast<float>(NumSahBins)) * extent;
            }
        }
    }

    const float leafCost = parentArea * static_cast<float>(count);
    if (count <= MaxLeafItems * 2u && (bestAxis < 0 || bestCost >= leafCost)) {
        node.leftFirst = start;
        node.itemCount = count;
        return;
    }

    std::uint32_t mid = start + count / 2u;
    if (bestAxis >= 0) {
        const auto pivotIt = std::partition(items_.begin() + start, items_.begin() + end,
            [bestAxis, bestSplitPos](const StaticSceneItem& item) noexcept {
                return AxisValue(ItemCentroid(item), bestAxis) < bestSplitPos;
            });
        const auto splitOffset = static_cast<std::uint32_t>(pivotIt - items_.begin());
        if (splitOffset > start && splitOffset < end) {
            mid = splitOffset;
        }
    }

    const std::uint32_t leftChild = static_cast<std::uint32_t>(nodes_.size());
    nodes_[nodeIdx].leftFirst = leftChild;
    nodes_[nodeIdx].itemCount = 0u;
    nodes_.emplace_back();
    nodes_.emplace_back();

    BuildNode(leftChild, start, mid - start, depth + 1u);
    BuildNode(leftChild + 1u, mid, end - mid, depth + 1u);
}

} // namespace gck::detail3d
