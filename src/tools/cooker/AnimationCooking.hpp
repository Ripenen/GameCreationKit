#pragma once

#include "core/AssetFormat.hpp"
#include "core/Math3D.hpp"
#include "core/Transform3D.hpp"

#include <ozz/animation/runtime/skeleton.h>
#include <ozz/base/memory/unique_ptr.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck::cooker {

struct RawJointDesc {
    std::string name;
    std::int32_t parentIndex = -1;
    Transform3D restPose{};
};

struct RawKeyframeVec3 {
    float time = 0.0f;
    Vec3 value{0.0f, 0.0f, 0.0f};
};

struct RawKeyframeQuat {
    float time = 0.0f;
    Quat value{0.0f, 0.0f, 0.0f, 1.0f};
};

struct RawJointTrackDesc {
    std::int32_t jointIndex = -1;
    std::vector<RawKeyframeVec3> translations;
    std::vector<RawKeyframeQuat> rotations;
    std::vector<RawKeyframeVec3> scales;
};

struct CookedAnimEvent {
    float timeSeconds = 0.0f;
    std::string name;
};

struct RawAnimationClipDesc {
    std::string name;
    float duration = 0.0f;
    std::vector<RawJointTrackDesc> tracks;
    std::vector<CookedAnimEvent> events;
    bool optimize = true;
    bool useOzzJointIndices = false;
};

struct CookedSkeleton {
    ozz::unique_ptr<ozz::animation::Skeleton> ozzSkeleton;
    std::vector<std::int32_t> rawToOzzJoint;
    std::vector<std::int32_t> skinJointToOzzJoint;
    std::vector<Mat4> inverseBindMatrices;
    std::vector<std::uint8_t> ozzBlob;
    std::uint64_t skeletonHash = 0;

    [[nodiscard]] std::int32_t MapRawJointIndex(std::int32_t rawIdx) const noexcept {
        if (rawIdx < 0 || static_cast<std::size_t>(rawIdx) >= rawToOzzJoint.size()) {
            return -1;
        }
        return rawToOzzJoint[static_cast<std::size_t>(rawIdx)];
    }
};

struct CookedAnimation {
    std::string name;
    std::uint64_t skeletonHash = 0;
    float duration = 0.0f;
    std::vector<CookedAnimEvent> events;
    std::vector<std::uint8_t> ozzBlob;
};

CookedSkeleton BuildCookedSkeleton(
    std::span<const RawJointDesc> joints,
    std::span<const std::int32_t> skinJointIndices,
    std::span<const Mat4> inverseBindMatrices);

CookedAnimation BuildCookedAnimation(
    const CookedSkeleton& skeleton,
    const RawAnimationClipDesc& desc);

std::int32_t FindMatchingSkeletonJoint(const ozz::animation::Skeleton& skeleton, std::string_view nodeName) noexcept;

// Binary .gskel / .ganim serialization & loading (matches AssetFormat.hpp)
std::vector<std::uint8_t> SerializeGskel(const CookedSkeleton& skeleton);
void WriteGskelFile(const std::filesystem::path& outPath, const CookedSkeleton& skeleton);
CookedSkeleton LoadCookedSkeletonFromGskel(const std::filesystem::path& gskelPath);

std::vector<std::uint8_t> SerializeGanim(const CookedAnimation& anim);
void WriteGanimFile(const std::filesystem::path& outPath, const CookedAnimation& anim);

} // namespace gck::cooker
