#pragma once

#include "core/Math3D.hpp"
#include "mid/Object3D.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace gck::detail3d {

class ResourceStore3D;

struct StaticSceneItem {
    Object3D object;
    Mat4 world{};
    Mat4 normalMatrix{};
    Vec3 worldCenter{};
    float worldRadius = 0.0f;
    Vec3 boundsMin{};
    Vec3 boundsMax{};
    bool castShadow = false;
};

// Flat binned-SAH BVH for immutable/static 3D scene objects.
// Precomputes world/normal matrices and tight world AABBs once on Rebuild() and performs
// zero-allocation iterative culling for camera, CSM cascades, Far shadow, and local light slices.
class StaticSceneBvh3D final {
public:
    static constexpr std::uint32_t MaxLeafItems = 4;

    void Rebuild(std::span<const Object3D> objects, const ResourceStore3D& resources);
    void Clear() noexcept;

    [[nodiscard]] bool Empty() const noexcept { return items_.empty(); }
    [[nodiscard]] std::uint32_t ItemCount() const noexcept { return static_cast<std::uint32_t>(items_.size()); }
    [[nodiscard]] std::span<const StaticSceneItem> Items() const noexcept { return items_; }

    template <typename Visitor>
    void QueryFrustum(const FrustumPlanes& frustum, Visitor&& visit) const {
        if (nodes_.empty()) {
            return;
        }
        std::uint32_t stack[64];
        std::uint32_t sp = 0;
        stack[sp++] = 0u;

        while (sp > 0u) {
            const BvhNode& node = nodes_[stack[--sp]];
            if (!AabbIntersectsFrustum(frustum, node.boundsMin, node.boundsMax)) {
                continue;
            }
            if (node.itemCount > 0u) {
                const std::uint32_t end = node.leftFirst + node.itemCount;
                for (std::uint32_t i = node.leftFirst; i < end; ++i) {
                    const StaticSceneItem& item = items_[i];
                    if (AabbIntersectsFrustum(frustum, item.boundsMin, item.boundsMax)) {
                        visit(i);
                    }
                }
            } else {
                const std::uint32_t left = node.leftFirst;
                if (sp + 2u <= 64u) {
                    stack[sp++] = left + 1u;
                    stack[sp++] = left;
                }
            }
        }
    }

    template <typename Visitor>
    void QueryShadowFrustum(const FrustumPlanes& frustum, float minCasterRadius, Visitor&& visit) const {
        if (nodes_.empty()) {
            return;
        }
        std::uint32_t stack[64];
        std::uint32_t sp = 0;
        stack[sp++] = 0u;

        while (sp > 0u) {
            const BvhNode& node = nodes_[stack[--sp]];
            if (!node.hasShadowCasters || node.maxCasterRadius < minCasterRadius ||
                !AabbIntersectsShadowFrustum(frustum, node.boundsMin, node.boundsMax)) {
                continue;
            }
            if (node.itemCount > 0u) {
                const std::uint32_t end = node.leftFirst + node.itemCount;
                for (std::uint32_t i = node.leftFirst; i < end; ++i) {
                    const StaticSceneItem& item = items_[i];
                    if (item.castShadow && item.worldRadius >= minCasterRadius &&
                        AabbIntersectsShadowFrustum(frustum, item.boundsMin, item.boundsMax)) {
                        visit(i);
                    }
                }
            } else {
                const std::uint32_t left = node.leftFirst;
                if (sp + 2u <= 64u) {
                    stack[sp++] = left + 1u;
                    stack[sp++] = left;
                }
            }
        }
    }

    template <typename Visitor>
    void QueryLocalShadow(const FrustumPlanes& frustum, Vec3 lightPos, float lightRange, Visitor&& visit) const {
        if (nodes_.empty()) {
            return;
        }
        std::uint32_t stack[64];
        std::uint32_t sp = 0;
        stack[sp++] = 0u;

        while (sp > 0u) {
            const BvhNode& node = nodes_[stack[--sp]];
            if (!node.hasShadowCasters ||
                !SphereIntersectsAabb(lightPos, lightRange, node.boundsMin, node.boundsMax) ||
                !AabbIntersectsFrustum(frustum, node.boundsMin, node.boundsMax)) {
                continue;
            }
            if (node.itemCount > 0u) {
                const std::uint32_t end = node.leftFirst + node.itemCount;
                for (std::uint32_t i = node.leftFirst; i < end; ++i) {
                    const StaticSceneItem& item = items_[i];
                    if (item.castShadow &&
                        SphereIntersectsAabb(lightPos, lightRange, item.boundsMin, item.boundsMax) &&
                        AabbIntersectsFrustum(frustum, item.boundsMin, item.boundsMax)) {
                        visit(i);
                    }
                }
            } else {
                const std::uint32_t left = node.leftFirst;
                if (sp + 2u <= 64u) {
                    stack[sp++] = left + 1u;
                    stack[sp++] = left;
                }
            }
        }
    }

private:
    struct BvhNode {
        Vec3 boundsMin{};
        std::uint32_t leftFirst = 0; // Leaf: first item index; Internal: left child index (right = left + 1)
        Vec3 boundsMax{};
        std::uint32_t itemCount = 0; // 0 = internal node, >0 = leaf item count
        float maxCasterRadius = 0.0f;
        std::uint8_t hasShadowCasters = 0;
    };

    void BuildNode(std::uint32_t nodeIdx, std::uint32_t start, std::uint32_t count, std::uint32_t depth);

    std::vector<StaticSceneItem> items_;
    std::vector<BvhNode> nodes_;
};

} // namespace gck::detail3d
