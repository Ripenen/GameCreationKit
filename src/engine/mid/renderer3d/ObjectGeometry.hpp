#pragma once

#include "mid/Animation.hpp"
#include "mid/Object3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"

#include <algorithm>
#include <cmath>

namespace gck::detail3d {

struct ObjectGeometry {
    Mat4 world;
    Mat4 normal;
    Vec3 center;
    float radius;
    const SkinnedPose* skin;
};

inline void BuildWorldAndNormal(const Transform3D& t, Mat4& outWorld, Mat4& outNormal) noexcept {
    const Mat4 rot = Mat4RotationQuat(t.rotation);
    const auto scaleCol = [](Vec4 c, float s) noexcept -> Vec4 {
        return {c.x * s, c.y * s, c.z * s, c.w};
    };
    outWorld.cols[0] = scaleCol(rot.cols[0], t.scale.x);
    outWorld.cols[1] = scaleCol(rot.cols[1], t.scale.y);
    outWorld.cols[2] = scaleCol(rot.cols[2], t.scale.z);
    outWorld.cols[3] = {t.position.x, t.position.y, t.position.z, 1.0f};

    const auto safeInv = [](float v) noexcept { return std::abs(v) > 1e-6f ? (1.0f / v) : 0.0f; };
    outNormal.cols[0] = scaleCol(rot.cols[0], safeInv(t.scale.x));
    outNormal.cols[1] = scaleCol(rot.cols[1], safeInv(t.scale.y));
    outNormal.cols[2] = scaleCol(rot.cols[2], safeInv(t.scale.z));
    outNormal.cols[3] = {0.0f, 0.0f, 0.0f, 1.0f};
}

inline bool BuildObjectGeometry(const Object3D& obj, const GpuMesh& mesh, const Transform3D& transform,
    ObjectGeometry& out) noexcept {
    const float maxScale = std::max({std::abs(transform.scale.x), std::abs(transform.scale.y),
        std::abs(transform.scale.z)});
    if (maxScale <= 1e-6f) {
        return false;
    }

    const SkinnedPose* skin = mesh.hasSkinning ? obj.GetExtension<SkinnedPose>() : nullptr;
    const bool useSkinning = mesh.hasSkinning && skin && skin->skinMatrices && skin->jointCount > 0;
    const Vec3 localCenter = (useSkinning && skin->boundingRadius > 0.0f)
        ? skin->boundingCenter
        : mesh.boundingCenter;
    const float localRadius = useSkinning
        ? (skin->boundingRadius > 0.0f ? skin->boundingRadius : mesh.boundingRadius * 1.5f)
        : mesh.boundingRadius;

    auto& [world, normalMat, worldCenter, worldRadius, pose] = out;
    pose = useSkinning ? skin : nullptr;
    BuildWorldAndNormal(transform, world, normalMat);
    const Vec4 wc = world * Vec4{localCenter.x, localCenter.y, localCenter.z, 1.0f};
    worldCenter = {wc.x, wc.y, wc.z};
    worldRadius = localRadius * maxScale;
    return true;
}

inline void ComputeWorldAabb(const Mat4& world, Vec3 localMin, Vec3 localMax, Vec3& outMin, Vec3& outMax) noexcept {
    const Vec3 localCenter = (localMin + localMax) * 0.5f;
    const Vec3 localExt = (localMax - localMin) * 0.5f;
    const Vec4 wc = world * Vec4{localCenter.x, localCenter.y, localCenter.z, 1.0f};
    const Vec3 worldExt{
        std::abs(world.cols[0].x) * localExt.x + std::abs(world.cols[1].x) * localExt.y +
            std::abs(world.cols[2].x) * localExt.z,
        std::abs(world.cols[0].y) * localExt.x + std::abs(world.cols[1].y) * localExt.y +
            std::abs(world.cols[2].y) * localExt.z,
        std::abs(world.cols[0].z) * localExt.x + std::abs(world.cols[1].z) * localExt.y +
            std::abs(world.cols[2].z) * localExt.z,
    };
    const Vec3 center{wc.x, wc.y, wc.z};
    outMin = center - worldExt;
    outMax = center + worldExt;
}

} // namespace gck::detail3d
