#include "AnimationCooking.hpp"

#include "CookerCommon.hpp"

#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/animation_optimizer.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/offline/raw_skeleton.h>
#include <ozz/animation/offline/skeleton_builder.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/skeleton_utils.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <unordered_set>

namespace gck::cooker {
namespace {

ozz::math::Transform ToOzzTransform(const Transform3D& t) noexcept {
    const Quat q = QuatNormalize(t.rotation);
    ozz::math::Transform out{};
    out.translation = {t.position.x, t.position.y, t.position.z};
    out.rotation = {q.x, q.y, q.z, q.w};
    out.scale = {t.scale.x, t.scale.y, t.scale.z};
    return out;
}

template <typename T>
std::vector<std::uint8_t> SerializeOzzToMemory(const T& obj) {
    ozz::io::MemoryStream stream;
    {
        ozz::io::OArchive archive(&stream);
        archive << obj;
    }
    const std::size_t size = stream.Size();
    std::vector<std::uint8_t> bytes(size);
    if (size > 0) {
        stream.Seek(0, ozz::io::Stream::kSet);
        stream.Read(bytes.data(), size);
    }
    return bytes;
}

std::uint64_t ComputeOzzSkeletonHash(const ozz::animation::Skeleton& skeleton) noexcept {
    const auto names = skeleton.joint_names();
    const auto parents = skeleton.joint_parents();
    return ComputeSkeletonHash(names.data(), parents.data(), static_cast<std::size_t>(skeleton.num_joints()));
}

void ConfigureScaleAwareOptimizer(
    const ozz::animation::offline::RawAnimation& rawAnim,
    const ozz::animation::Skeleton& skeleton,
    ozz::animation::offline::AnimationOptimizer& optimizer) {
    // ozz scales setting.distance by each joint's accumulated scale before checking rotation error
    // against setting.tolerance (world meters). On cm-scaled rigs (e.g. root scale ~0.01), the
    // default distance=0.1 shrinks to ~1mm, letting leaf joints (B-head, weapons, hands, feet)
    // decimate by >30 deg. Compensate per-joint distance so every leaf keeps a >= 25cm world lever.
    constexpr float kWorldToleranceMeters = 5e-4f;
    constexpr float kWorldLeafDistanceMeters = 0.25f;

    optimizer.setting.tolerance = kWorldToleranceMeters;
    optimizer.setting.distance = kWorldLeafDistanceMeters;

    const int numJoints = skeleton.num_joints();
    const auto parents = skeleton.joint_parents();
    std::vector<float> accumScale(static_cast<std::size_t>(numJoints), 1.0f);

    for (int j = 0; j < numJoints; ++j) {
        const auto idx = static_cast<std::size_t>(j);
        float maxScale = 0.0f;
        const auto& scales = rawAnim.tracks[idx].scales;
        if (!scales.empty()) {
            for (const auto& sk : scales) {
                const float m = std::max({std::abs(sk.value.x), std::abs(sk.value.y), std::abs(sk.value.z)});
                maxScale = std::max(maxScale, m);
            }
        } else {
            maxScale = 1.0f;
        }
        const int parent = parents[idx];
        const float parentScale = (parent >= 0 && parent < numJoints)
            ? accumScale[static_cast<std::size_t>(parent)]
            : 1.0f;
        const float jointScale = std::max(maxScale * parentScale, 1e-4f);
        accumScale[idx] = jointScale;

        if (jointScale < 0.99f) {
            optimizer.joints_setting_override[j] = ozz::animation::offline::AnimationOptimizer::Setting(
                kWorldToleranceMeters,
                kWorldLeafDistanceMeters / jointScale);
        }
    }
}

} // namespace

CookedSkeleton BuildCookedSkeleton(
    std::span<const RawJointDesc> joints,
    std::span<const std::int32_t> skinJointIndices,
    std::span<const Mat4> inverseBindMatrices) {
    if (joints.empty()) {
        throw std::invalid_argument("BuildCookedSkeleton requires at least one joint");
    }

    const std::size_t n = joints.size();
    std::vector<std::string> uniqueNames(n);
    std::unordered_set<std::string> usedNames;
    usedNames.reserve(n);

    for (std::size_t i = 0; i < n; ++i) {
        std::string candidate = joints[i].name.empty()
            ? ("joint_" + std::to_string(i))
            : joints[i].name;
        if (!usedNames.insert(candidate).second) {
            std::size_t suffix = i;
            std::string disambiguated;
            do {
                disambiguated = candidate + "#" + std::to_string(suffix++);
            } while (!usedNames.insert(disambiguated).second);
            candidate = std::move(disambiguated);
        }
        uniqueNames[i] = std::move(candidate);
    }

    std::vector<std::vector<std::size_t>> children(n);
    std::vector<std::size_t> roots;
    for (std::size_t i = 0; i < n; ++i) {
        const std::int32_t p = joints[i].parentIndex;
        if (p >= 0 && static_cast<std::size_t>(p) < n && static_cast<std::size_t>(p) != i) {
            children[static_cast<std::size_t>(p)].push_back(i);
        } else {
            roots.push_back(i);
        }
    }

    std::vector<std::uint8_t> visited(n, 0);
    const auto buildJoint = [&](auto& self, std::size_t idx, ozz::animation::offline::RawSkeleton::Joint& out) -> void {
        visited[idx] = 1;
        out.name = uniqueNames[idx].c_str();
        out.transform = ToOzzTransform(joints[idx].restPose);
        out.children.resize(children[idx].size());
        std::size_t writeChild = 0;
        for (std::size_t childIdx : children[idx]) {
            if (visited[childIdx]) {
                continue;
            }
            self(self, childIdx, out.children[writeChild++]);
        }
        out.children.resize(writeChild);
    };

    ozz::animation::offline::RawSkeleton rawSkeleton;
    rawSkeleton.roots.resize(roots.size());
    for (std::size_t r = 0; r < roots.size(); ++r) {
        buildJoint(buildJoint, roots[r], rawSkeleton.roots[r]);
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (!visited[i]) {
            rawSkeleton.roots.emplace_back();
            buildJoint(buildJoint, i, rawSkeleton.roots.back());
        }
    }

    ozz::animation::offline::SkeletonBuilder builder;
    ozz::unique_ptr<ozz::animation::Skeleton> ozzSkeleton = builder(rawSkeleton);
    if (!ozzSkeleton) {
        throw std::runtime_error("ozz::SkeletonBuilder failed (check joint count or hierarchy)");
    }

    CookedSkeleton result;
    result.rawToOzzJoint.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        result.rawToOzzJoint[i] = ozz::animation::FindJoint(*ozzSkeleton, uniqueNames[i].c_str());
    }

    if (!skinJointIndices.empty()) {
        result.skinJointToOzzJoint.resize(skinJointIndices.size(), -1);
        result.inverseBindMatrices.resize(skinJointIndices.size(), Mat4Identity());
        for (std::size_t s = 0; s < skinJointIndices.size(); ++s) {
            const std::int32_t rawIdx = skinJointIndices[s];
            if (rawIdx >= 0 && static_cast<std::size_t>(rawIdx) < result.rawToOzzJoint.size()) {
                result.skinJointToOzzJoint[s] = result.rawToOzzJoint[static_cast<std::size_t>(rawIdx)];
            }
            if (s < inverseBindMatrices.size()) {
                result.inverseBindMatrices[s] = inverseBindMatrices[s];
            }
        }
    } else {
        const std::size_t count = static_cast<std::size_t>(ozzSkeleton->num_joints());
        result.skinJointToOzzJoint.resize(count);
        result.inverseBindMatrices.resize(count, Mat4Identity());
        for (std::size_t s = 0; s < count; ++s) {
            result.skinJointToOzzJoint[s] = static_cast<std::int32_t>(s);
            if (s < inverseBindMatrices.size()) {
                result.inverseBindMatrices[s] = inverseBindMatrices[s];
            }
        }
    }

    result.ozzBlob = SerializeOzzToMemory(*ozzSkeleton);
    result.skeletonHash = ComputeOzzSkeletonHash(*ozzSkeleton);
    result.ozzSkeleton = std::move(ozzSkeleton);
    return result;
}

CookedAnimation BuildCookedAnimation(
    const CookedSkeleton& skeleton,
    const RawAnimationClipDesc& desc) {
    const ozz::animation::Skeleton* ozzSkel = skeleton.ozzSkeleton.get();
    if (!ozzSkel || ozzSkel->num_joints() <= 0) {
        throw std::invalid_argument("BuildCookedAnimation requires a valid non-empty CookedSkeleton");
    }

    const int numJoints = ozzSkel->num_joints();
    const float duration = std::max(desc.duration, 1e-4f);

    ozz::animation::offline::RawAnimation rawAnim;
    rawAnim.name = desc.name.c_str();
    rawAnim.duration = duration;
    rawAnim.tracks.resize(static_cast<std::size_t>(numJoints));

    for (const RawJointTrackDesc& srcTrack : desc.tracks) {
        const std::int32_t ozzIdx = desc.useOzzJointIndices
            ? srcTrack.jointIndex
            : skeleton.MapRawJointIndex(srcTrack.jointIndex);
        if (ozzIdx < 0 || ozzIdx >= numJoints) {
            continue;
        }
        auto& dst = rawAnim.tracks[static_cast<std::size_t>(ozzIdx)];

        dst.translations.reserve(srcTrack.translations.size());
        for (const RawKeyframeVec3& k : srcTrack.translations) {
            const float t = std::clamp(k.time, 0.0f, duration);
            if (!dst.translations.empty() && t <= dst.translations.back().time + 1e-6f) {
                dst.translations.back().value = {k.value.x, k.value.y, k.value.z};
            } else {
                dst.translations.push_back({t, {k.value.x, k.value.y, k.value.z}});
            }
        }

        dst.rotations.reserve(srcTrack.rotations.size());
        for (const RawKeyframeQuat& k : srcTrack.rotations) {
            const float t = std::clamp(k.time, 0.0f, duration);
            const Quat nq = QuatNormalize(k.value);
            if (!dst.rotations.empty() && t <= dst.rotations.back().time + 1e-6f) {
                dst.rotations.back().value = {nq.x, nq.y, nq.z, nq.w};
            } else {
                dst.rotations.push_back({t, {nq.x, nq.y, nq.z, nq.w}});
            }
        }

        dst.scales.reserve(srcTrack.scales.size());
        for (const RawKeyframeVec3& k : srcTrack.scales) {
            const float t = std::clamp(k.time, 0.0f, duration);
            if (!dst.scales.empty() && t <= dst.scales.back().time + 1e-6f) {
                dst.scales.back().value = {k.value.x, k.value.y, k.value.z};
            } else {
                dst.scales.push_back({t, {k.value.x, k.value.y, k.value.z}});
            }
        }
    }

    for (int j = 0; j < numJoints; ++j) {
        auto& track = rawAnim.tracks[static_cast<std::size_t>(j)];
        if (track.translations.empty() || track.rotations.empty() || track.scales.empty()) {
            const ozz::math::Transform rest = ozz::animation::GetJointRestPoseLocalSpace(*ozzSkel, j);
            if (track.translations.empty()) {
                track.translations.push_back({0.0f, rest.translation});
            }
            if (track.rotations.empty()) {
                track.rotations.push_back({0.0f, rest.rotation});
            }
            if (track.scales.empty()) {
                track.scales.push_back({0.0f, rest.scale});
            }
        }
    }

    ozz::animation::offline::RawAnimation optimizedAnim;
    const ozz::animation::offline::RawAnimation* animToBuild = &rawAnim;
    if (desc.optimize) {
        ozz::animation::offline::AnimationOptimizer optimizer;
        ConfigureScaleAwareOptimizer(rawAnim, *ozzSkel, optimizer);
        if (optimizer(rawAnim, *ozzSkel, &optimizedAnim)) {
            animToBuild = &optimizedAnim;
        }
    }

    ozz::animation::offline::AnimationBuilder builder;
    ozz::unique_ptr<ozz::animation::Animation> runtimeAnim = builder(*animToBuild);
    if (!runtimeAnim) {
        throw std::runtime_error("ozz::AnimationBuilder failed for clip: " + desc.name);
    }

    CookedAnimation out;
    out.name = desc.name.empty() ? std::string(runtimeAnim->name()) : desc.name;
    out.skeletonHash = skeleton.skeletonHash;
    out.duration = runtimeAnim->duration();
    out.events = desc.events;
    std::sort(out.events.begin(), out.events.end(), [](const CookedAnimEvent& a, const CookedAnimEvent& b) {
        return a.timeSeconds < b.timeSeconds;
    });
    out.ozzBlob = SerializeOzzToMemory(*runtimeAnim);
    return out;
}

std::int32_t FindMatchingSkeletonJoint(const ozz::animation::Skeleton& skeleton, std::string_view nodeName) noexcept {
    if (nodeName.empty()) {
        return -1;
    }
    const auto names = skeleton.joint_names();
    const auto findExact = [&](std::string_view target) noexcept -> std::int32_t {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] && target == names[i]) {
                return static_cast<std::int32_t>(i);
            }
        }
        return -1;
    };

    if (const std::int32_t exact = findExact(nodeName); exact >= 0) {
        return exact;
    }

    const std::size_t colon = nodeName.rfind(':');
    const std::string_view stripped = (colon != std::string_view::npos) ? nodeName.substr(colon + 1) : nodeName;
    if (stripped.size() != nodeName.size() && !stripped.empty()) {
        if (const std::int32_t direct = findExact(stripped); direct >= 0) {
            return direct;
        }
    }

    for (std::size_t j = 0; j < names.size(); ++j) {
        if (!names[j]) {
            continue;
        }
        const std::string_view jName(names[j]);
        const std::size_t jColon = jName.rfind(':');
        if (jColon != std::string_view::npos && jName.substr(jColon + 1) == stripped) {
            return static_cast<std::int32_t>(j);
        }
    }
    return -1;
}

std::vector<std::uint8_t> SerializeGskel(const CookedSkeleton& skeleton) {
    static_assert(sizeof(Mat4) == 64, "Mat4 must be 16 floats (64 bytes)");
    const std::uint32_t skinCount = static_cast<std::uint32_t>(skeleton.skinJointToOzzJoint.size());
    if (skeleton.inverseBindMatrices.size() != skinCount) {
        throw std::runtime_error("CookedSkeleton skinJointToOzzJoint/inverseBindMatrices size mismatch");
    }

    const std::uint64_t skinIndicesOffset = AssetAlignUp(sizeof(GskelHeader), 16);
    const std::uint64_t skinIndicesBytes = static_cast<std::uint64_t>(skinCount) * sizeof(std::int32_t);
    const std::uint64_t ibmOffset = AssetAlignUp(skinIndicesOffset + skinIndicesBytes, 16);
    const std::uint64_t ibmBytes = static_cast<std::uint64_t>(skinCount) * sizeof(Mat4);
    const std::uint64_t ozzOffset = AssetAlignUp(ibmOffset + ibmBytes, 16);
    const std::uint64_t ozzSize = static_cast<std::uint64_t>(skeleton.ozzBlob.size());
    const std::uint64_t totalSize = ozzOffset + ozzSize;

    GskelHeader hdr{};
    hdr.common = MakeAssetHeader(kGskelMagic, kGskelFormatVersion, 0u, sizeof(GskelHeader));
    hdr.skeletonHash = skeleton.skeletonHash;
    hdr.skinJointCount = skinCount;
    hdr.reserved = 0;
    hdr.skinJointIndicesOffset = skinCount > 0 ? skinIndicesOffset : 0;
    hdr.inverseBindMatricesOffset = skinCount > 0 ? ibmOffset : 0;
    hdr.ozzBlobOffset = ozzOffset;
    hdr.ozzBlobSize = ozzSize;

    std::vector<std::uint8_t> out(static_cast<std::size_t>(totalSize), 0u);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (skinCount > 0) {
        std::memcpy(out.data() + skinIndicesOffset, skeleton.skinJointToOzzJoint.data(),
            static_cast<std::size_t>(skinIndicesBytes));
        std::memcpy(out.data() + ibmOffset, skeleton.inverseBindMatrices.data(),
            static_cast<std::size_t>(ibmBytes));
    }
    if (ozzSize > 0) {
        std::memcpy(out.data() + ozzOffset, skeleton.ozzBlob.data(), static_cast<std::size_t>(ozzSize));
    }
    return out;
}

void WriteGskelFile(const std::filesystem::path& outPath, const CookedSkeleton& skeleton) {
    const std::vector<std::uint8_t> bytes = SerializeGskel(skeleton);
    WriteFileBytesAtomic(outPath, bytes);
}

CookedSkeleton LoadCookedSkeletonFromGskel(const std::filesystem::path& gskelPath) {
    std::vector<std::uint8_t> bytes;
    if (!ReadFileBytes(gskelPath, bytes) || bytes.size() < sizeof(GskelHeader)) {
        throw std::runtime_error("Could not read .gskel file: " + WideToUtf8(gskelPath.wstring()));
    }

    GskelHeader hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    if (!ValidateAssetHeader(hdr.common, kGskelMagic, kGskelFormatVersion, sizeof(GskelHeader))) {
        throw std::runtime_error("Invalid .gskel header: " + WideToUtf8(gskelPath.wstring()));
    }
    if (hdr.ozzBlobOffset > bytes.size() || hdr.ozzBlobSize > bytes.size() - hdr.ozzBlobOffset) {
        throw std::runtime_error("Corrupt .gskel ozz payload: " + WideToUtf8(gskelPath.wstring()));
    }

    ozz::io::MemoryStream stream;
    if (hdr.ozzBlobSize > 0) {
        stream.Write(bytes.data() + hdr.ozzBlobOffset, static_cast<std::size_t>(hdr.ozzBlobSize));
        stream.Seek(0, ozz::io::Stream::kSet);
    }
    ozz::io::IArchive archive(&stream);
    if (!archive.TestTag<ozz::animation::Skeleton>()) {
        throw std::runtime_error("Invalid ozz skeleton archive inside .gskel: " + WideToUtf8(gskelPath.wstring()));
    }
    auto ozzSkel = ozz::make_unique<ozz::animation::Skeleton>();
    archive >> *ozzSkel;
    if (ozzSkel->num_joints() <= 0) {
        throw std::runtime_error("Skeleton archive inside .gskel has zero joints: " + WideToUtf8(gskelPath.wstring()));
    }

    CookedSkeleton result;
    result.skeletonHash = hdr.skeletonHash != 0 ? hdr.skeletonHash : ComputeOzzSkeletonHash(*ozzSkel);
    result.ozzBlob.assign(bytes.begin() + static_cast<std::ptrdiff_t>(hdr.ozzBlobOffset),
        bytes.begin() + static_cast<std::ptrdiff_t>(hdr.ozzBlobOffset + hdr.ozzBlobSize));

    const std::uint64_t skinBytes = static_cast<std::uint64_t>(hdr.skinJointCount) * sizeof(std::int32_t);
    const std::uint64_t ibmBytes = static_cast<std::uint64_t>(hdr.skinJointCount) * sizeof(Mat4);
    if (hdr.skinJointCount > 0 &&
        hdr.skinJointIndicesOffset <= bytes.size() &&
        skinBytes <= bytes.size() - hdr.skinJointIndicesOffset &&
        hdr.inverseBindMatricesOffset <= bytes.size() &&
        ibmBytes <= bytes.size() - hdr.inverseBindMatricesOffset) {
        result.skinJointToOzzJoint.resize(hdr.skinJointCount);
        std::memcpy(result.skinJointToOzzJoint.data(), bytes.data() + hdr.skinJointIndicesOffset,
            static_cast<std::size_t>(skinBytes));
        result.inverseBindMatrices.resize(hdr.skinJointCount);
        std::memcpy(result.inverseBindMatrices.data(), bytes.data() + hdr.inverseBindMatricesOffset,
            static_cast<std::size_t>(ibmBytes));
    }

    const int numJoints = ozzSkel->num_joints();
    result.rawToOzzJoint.resize(static_cast<std::size_t>(numJoints));
    for (int i = 0; i < numJoints; ++i) {
        result.rawToOzzJoint[static_cast<std::size_t>(i)] = i;
    }
    result.ozzSkeleton = std::move(ozzSkel);
    return result;
}

std::vector<std::uint8_t> SerializeGanim(const CookedAnimation& anim) {
    std::string stringTable;
    const auto addString = [&](std::string_view s) -> std::uint32_t {
        const auto off = static_cast<std::uint32_t>(stringTable.size());
        stringTable.append(s);
        stringTable.push_back('\0');
        return off;
    };

    const std::uint32_t clipNameOffset = !anim.name.empty() ? addString(anim.name) : kAssetInvalidOffset;
    std::vector<GanimEvent> events;
    events.reserve(anim.events.size());
    for (const CookedAnimEvent& ev : anim.events) {
        events.push_back({
            .timeSeconds = ev.timeSeconds,
            .nameOffset = addString(ev.name),
        });
    }

    const std::uint64_t eventsOffset = AssetAlignUp(sizeof(GanimHeader), 16);
    const std::uint64_t eventsBytes = static_cast<std::uint64_t>(events.size()) * sizeof(GanimEvent);
    const std::uint64_t stringTableOffset = AssetAlignUp(eventsOffset + eventsBytes, 16);
    const std::uint64_t stringTableSize = static_cast<std::uint64_t>(stringTable.size());
    const std::uint64_t ozzOffset = AssetAlignUp(stringTableOffset + stringTableSize, 16);
    const std::uint64_t ozzSize = static_cast<std::uint64_t>(anim.ozzBlob.size());
    const std::uint64_t totalSize = ozzOffset + ozzSize;

    GanimHeader hdr{};
    hdr.common = MakeAssetHeader(kGanimMagic, kGanimFormatVersion, 0u, sizeof(GanimHeader));
    hdr.skeletonHash = anim.skeletonHash;
    hdr.duration = anim.duration;
    hdr.eventCount = static_cast<std::uint32_t>(events.size());
    hdr.nameOffset = clipNameOffset;
    hdr.reserved = 0;
    hdr.eventsOffset = !events.empty() ? eventsOffset : 0;
    hdr.stringTableOffset = stringTableSize > 0 ? stringTableOffset : 0;
    hdr.stringTableSize = stringTableSize;
    hdr.ozzBlobOffset = ozzOffset;
    hdr.ozzBlobSize = ozzSize;

    std::vector<std::uint8_t> out(static_cast<std::size_t>(totalSize), 0u);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (!events.empty()) {
        std::memcpy(out.data() + eventsOffset, events.data(), static_cast<std::size_t>(eventsBytes));
    }
    if (stringTableSize > 0) {
        std::memcpy(out.data() + stringTableOffset, stringTable.data(), static_cast<std::size_t>(stringTableSize));
    }
    if (ozzSize > 0) {
        std::memcpy(out.data() + ozzOffset, anim.ozzBlob.data(), static_cast<std::size_t>(ozzSize));
    }
    return out;
}

void WriteGanimFile(const std::filesystem::path& outPath, const CookedAnimation& anim) {
    const std::vector<std::uint8_t> bytes = SerializeGanim(anim);
    WriteFileBytesAtomic(outPath, bytes);
}

} // namespace gck::cooker
