#include "mid/Animation.hpp"

#include "core/AssetFormat.hpp"
#include "core/AssetPath.hpp"
#include "core/JobSystem.hpp"

#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/blending_job.h>
#include <ozz/animation/runtime/ik_aim_job.h>
#include <ozz/animation/runtime/ik_two_bone_job.h>
#include <ozz/animation/runtime/local_to_model_job.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/animation/runtime/skeleton_utils.h>
#include <ozz/base/containers/vector.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>
#include <ozz/base/maths/simd_math.h>
#include <ozz/base/maths/simd_quaternion.h>
#include <ozz/base/maths/soa_transform.h>
#include <ozz/base/memory/unique_ptr.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace gck {
namespace {

// Zero-copy read-only ozz::io::Stream over a caller-owned byte span.
class ReadOnlySpanStream final : public ozz::io::Stream {
public:
    explicit ReadOnlySpanStream(std::span<const std::uint8_t> data) noexcept : data_(data) {}

    bool opened() const override { return true; }

    size_t Read(void* buffer, size_t size) override {
        if (!buffer || size == 0 || pos_ >= data_.size()) {
            return 0;
        }
        const size_t avail = data_.size() - pos_;
        const size_t toRead = std::min(size, avail);
        std::memcpy(buffer, data_.data() + pos_, toRead);
        pos_ += toRead;
        return toRead;
    }

    size_t Write(const void* /*buffer*/, size_t /*size*/) override { return 0; }

    int Seek(int offset, Origin origin) override {
        std::ptrdiff_t base = 0;
        switch (origin) {
            case kSet:
                base = 0;
                break;
            case kCurrent:
                base = static_cast<std::ptrdiff_t>(pos_);
                break;
            case kEnd:
                base = static_cast<std::ptrdiff_t>(data_.size());
                break;
            default:
                return -1;
        }
        const std::ptrdiff_t target = base + static_cast<std::ptrdiff_t>(offset);
        if (target < 0 || static_cast<size_t>(target) > data_.size()) {
            return -1;
        }
        pos_ = static_cast<size_t>(target);
        return 0;
    }

    int Tell() const override { return static_cast<int>(pos_); }
    size_t Size() const override { return data_.size(); }

private:
    std::span<const std::uint8_t> data_;
    size_t pos_ = 0;
};

bool CheckByteRange(std::size_t totalSize, std::uint64_t offset, std::uint64_t size) noexcept {
    return offset <= totalSize && size <= (totalSize - offset);
}

Transform3D FromOzzTransform(const ozz::math::Transform& t) noexcept {
    return {
        .position = {t.translation.x, t.translation.y, t.translation.z},
        .rotation = QuatNormalize(Quat{t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}),
        .scale = {t.scale.x, t.scale.y, t.scale.z},
    };
}

ozz::math::Float4x4 ToOzzFloat4x4(const Mat4& m) noexcept {
    ozz::math::Float4x4 out{};
    for (int c = 0; c < 4; ++c) {
        out.cols[c] = ozz::math::simd_float4::Load(m.cols[c].x, m.cols[c].y, m.cols[c].z, m.cols[c].w);
    }
    return out;
}

Mat4 FromOzzFloat4x4(const ozz::math::Float4x4& m) noexcept {
    Mat4 out{};
    for (int c = 0; c < 4; ++c) {
        ozz::math::StorePtrU(m.cols[c], &out.cols[c].x);
    }
    return out;
}

ozz::math::SimdFloat4 ToOzzSimdVector(Vec3 v, float w = 0.0f) noexcept {
    return ozz::math::simd_float4::Load(v.x, v.y, v.z, w);
}

void ApplyJointRotationCorrectionInSoa(ozz::span<ozz::math::SoaTransform> locals, int jointIndex,
    const ozz::math::SimdQuaternion& correction) noexcept {
    const int soaIdx = jointIndex / 4;
    const int lane = jointIndex & 3;
    ozz::math::SoaQuaternion& q = locals[soaIdx].rotation;

    alignas(16) float xs[4]{};
    alignas(16) float ys[4]{};
    alignas(16) float zs[4]{};
    alignas(16) float ws[4]{};
    alignas(16) float corr[4]{};
    ozz::math::StorePtr(q.x, xs);
    ozz::math::StorePtr(q.y, ys);
    ozz::math::StorePtr(q.z, zs);
    ozz::math::StorePtr(q.w, ws);

    const ozz::math::SimdQuaternion cur{
        ozz::math::simd_float4::Load(xs[lane], ys[lane], zs[lane], ws[lane])};
    const ozz::math::SimdQuaternion updated = ozz::math::NormalizeSafe(cur * correction, cur);
    ozz::math::StorePtr(updated.xyzw, corr);

    xs[lane] = corr[0];
    ys[lane] = corr[1];
    zs[lane] = corr[2];
    ws[lane] = corr[3];
    q.x = ozz::math::simd_float4::LoadPtr(xs);
    q.y = ozz::math::simd_float4::LoadPtr(ys);
    q.z = ozz::math::simd_float4::LoadPtr(zs);
    q.w = ozz::math::simd_float4::LoadPtr(ws);
}

void CollectEventsInInterval(std::span<const AnimationEvent> events, float startTime, float endTime,
    bool inclusiveEnd, std::uint32_t layerIndex, std::vector<FiredAnimationEvent>& outEvents) {
    for (const AnimationEvent& ev : events) {
        if (ev.timeSeconds >= startTime &&
            (inclusiveEnd ? (ev.timeSeconds <= endTime) : (ev.timeSeconds < endTime))) {
            outEvents.push_back({ev.name, ev.timeSeconds, layerIndex});
        }
    }
}

void CollectEventsInReverseInterval(std::span<const AnimationEvent> events, float lowTime, float highTime,
    bool inclusiveLow, std::uint32_t layerIndex, std::vector<FiredAnimationEvent>& outEvents) {
    for (auto it = events.rbegin(); it != events.rend(); ++it) {
        if (it->timeSeconds <= highTime &&
            (inclusiveLow ? (it->timeSeconds >= lowTime) : (it->timeSeconds > lowTime))) {
            outEvents.push_back({it->name, it->timeSeconds, layerIndex});
        }
    }
}

ozz::unique_ptr<ozz::animation::Skeleton> DeserializeOzzSkeleton(
    std::span<const std::uint8_t> blob, std::string_view assetPath) {
    ReadOnlySpanStream stream(blob);
    ozz::io::IArchive archive(&stream);
    if (!archive.TestTag<ozz::animation::Skeleton>()) {
        throw std::runtime_error("Invalid ozz skeleton archive payload: " + std::string(assetPath));
    }
    auto ozzSkel = ozz::make_unique<ozz::animation::Skeleton>();
    archive >> *ozzSkel;
    if (ozzSkel->num_joints() <= 0) {
        throw std::runtime_error("Skeleton archive contains zero joints: " + std::string(assetPath));
    }
    return ozzSkel;
}

ozz::unique_ptr<ozz::animation::Animation> DeserializeOzzAnimation(
    std::span<const std::uint8_t> blob, std::string_view assetPath) {
    ReadOnlySpanStream stream(blob);
    ozz::io::IArchive archive(&stream);
    if (!archive.TestTag<ozz::animation::Animation>()) {
        throw std::runtime_error("Invalid ozz animation archive payload: " + std::string(assetPath));
    }
    auto ozzAnim = ozz::make_unique<ozz::animation::Animation>();
    archive >> *ozzAnim;
    return ozzAnim;
}

std::uint64_t ComputeOzzSkeletonHash(const ozz::animation::Skeleton& skel) noexcept {
    const auto names = skel.joint_names();
    const auto parents = skel.joint_parents();
    return ComputeSkeletonHash(names.data(), parents.data(), static_cast<std::size_t>(skel.num_joints()));
}

} // namespace

// ============================================================================
// SkeletonAsset
// ============================================================================

struct SkeletonAsset::Impl {
    std::uint64_t skeletonHash = 0;
    ozz::unique_ptr<ozz::animation::Skeleton> skeleton;
    std::vector<std::int32_t> skinJointToOzzJoint;
    ozz::vector<ozz::math::Float4x4> inverseBindMatrices;
};

SkeletonAsset::SkeletonAsset(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SkeletonAsset::~SkeletonAsset() = default;

std::shared_ptr<SkeletonAsset> SkeletonAsset::LoadGskel(std::string_view assetPath) {
    const std::vector<std::uint8_t> bytes = ReadAssetBytesOrThrow(assetPath);
    if (bytes.size() < sizeof(GskelHeader)) {
        throw std::runtime_error("Truncated .gskel file: " + std::string(assetPath));
    }

    GskelHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (!ValidateAssetHeader(header.common, kGskelMagic, kGskelFormatVersion, sizeof(GskelHeader))) {
        throw std::runtime_error("Invalid .gskel header or unsupported version: " + std::string(assetPath));
    }
    if (header.ozzBlobSize == 0 || !CheckByteRange(bytes.size(), header.ozzBlobOffset, header.ozzBlobSize)) {
        throw std::runtime_error("Corrupt .gskel ozz payload range: " + std::string(assetPath));
    }

    const std::span<const std::uint8_t> ozzBlob(
        bytes.data() + header.ozzBlobOffset, static_cast<std::size_t>(header.ozzBlobSize));
    ozz::unique_ptr<ozz::animation::Skeleton> ozzSkel = DeserializeOzzSkeleton(ozzBlob, assetPath);

    auto impl = std::make_unique<Impl>();
    impl->skeletonHash = (header.skeletonHash != 0) ? header.skeletonHash : ComputeOzzSkeletonHash(*ozzSkel);

    const int numJoints = ozzSkel->num_joints();
    if (header.skinJointCount > 0) {
        const std::uint64_t indicesBytes =
            static_cast<std::uint64_t>(header.skinJointCount) * sizeof(std::int32_t);
        const std::uint64_t ibmsBytes =
            static_cast<std::uint64_t>(header.skinJointCount) * 16u * sizeof(float);
        if (!CheckByteRange(bytes.size(), header.skinJointIndicesOffset, indicesBytes) ||
            !CheckByteRange(bytes.size(), header.inverseBindMatricesOffset, ibmsBytes)) {
            throw std::runtime_error("Corrupt .gskel skinning table range: " + std::string(assetPath));
        }

        impl->skinJointToOzzJoint.resize(header.skinJointCount);
        std::memcpy(impl->skinJointToOzzJoint.data(),
            bytes.data() + header.skinJointIndicesOffset,
            static_cast<std::size_t>(indicesBytes));

        impl->inverseBindMatrices.resize(header.skinJointCount);
        const std::uint8_t* ibmBase = bytes.data() + header.inverseBindMatricesOffset;
        for (std::uint32_t s = 0; s < header.skinJointCount; ++s) {
            Mat4 m{};
            std::memcpy(&m, ibmBase + static_cast<std::size_t>(s) * sizeof(Mat4), sizeof(Mat4));
            impl->inverseBindMatrices[s] = ToOzzFloat4x4(m);
        }
    } else {
        impl->skinJointToOzzJoint.resize(static_cast<std::size_t>(numJoints));
        impl->inverseBindMatrices.resize(static_cast<std::size_t>(numJoints), ozz::math::Float4x4::identity());
        for (int i = 0; i < numJoints; ++i) {
            impl->skinJointToOzzJoint[static_cast<std::size_t>(i)] = i;
        }
    }

    impl->skeleton = std::move(ozzSkel);
    return std::shared_ptr<SkeletonAsset>(new SkeletonAsset(std::move(impl)));
}

std::shared_ptr<SkeletonAsset> SkeletonAsset::LoadOzz(std::string_view assetPath) {
    const std::vector<std::uint8_t> bytes = ReadAssetBytesOrThrow(assetPath);
    ozz::unique_ptr<ozz::animation::Skeleton> ozzSkel = DeserializeOzzSkeleton(bytes, assetPath);

    auto impl = std::make_unique<Impl>();
    impl->skeletonHash = ComputeOzzSkeletonHash(*ozzSkel);
    const int numJoints = ozzSkel->num_joints();
    impl->skinJointToOzzJoint.resize(static_cast<std::size_t>(numJoints));
    impl->inverseBindMatrices.resize(static_cast<std::size_t>(numJoints), ozz::math::Float4x4::identity());
    for (int i = 0; i < numJoints; ++i) {
        impl->skinJointToOzzJoint[static_cast<std::size_t>(i)] = i;
    }
    impl->skeleton = std::move(ozzSkel);
    return std::shared_ptr<SkeletonAsset>(new SkeletonAsset(std::move(impl)));
}

std::uint64_t SkeletonAsset::SkeletonHash() const noexcept {
    return impl_->skeletonHash;
}

std::int32_t SkeletonAsset::JointCount() const noexcept {
    return impl_->skeleton ? impl_->skeleton->num_joints() : 0;
}

std::uint32_t SkeletonAsset::SkinJointCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->skinJointToOzzJoint.size());
}

std::int32_t SkeletonAsset::FindJoint(std::string_view name) const noexcept {
    if (!impl_->skeleton || name.empty()) {
        return -1;
    }
    const auto names = impl_->skeleton->joint_names();
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (name == names[i]) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::string_view SkeletonAsset::JointName(std::int32_t jointIndex) const noexcept {
    if (!impl_->skeleton || jointIndex < 0 || jointIndex >= impl_->skeleton->num_joints()) {
        return {};
    }
    return impl_->skeleton->joint_names()[jointIndex];
}

std::int32_t SkeletonAsset::JointParent(std::int32_t jointIndex) const noexcept {
    if (!impl_->skeleton || jointIndex < 0 || jointIndex >= impl_->skeleton->num_joints()) {
        return -1;
    }
    return impl_->skeleton->joint_parents()[jointIndex];
}

Transform3D SkeletonAsset::RestPose(std::int32_t jointIndex) const noexcept {
    if (!impl_->skeleton || jointIndex < 0 || jointIndex >= impl_->skeleton->num_joints()) {
        return {};
    }
    return FromOzzTransform(ozz::animation::GetJointRestPoseLocalSpace(*impl_->skeleton, jointIndex));
}

// ============================================================================
// AnimationClipAsset
// ============================================================================

struct AnimationClipAsset::Impl {
    std::uint64_t skeletonHash = 0;
    std::string name;
    ozz::unique_ptr<ozz::animation::Animation> animation;
    std::vector<AnimationEvent> events;
};

AnimationClipAsset::AnimationClipAsset(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AnimationClipAsset::~AnimationClipAsset() = default;

std::shared_ptr<AnimationClipAsset> AnimationClipAsset::LoadGanim(
    std::string_view assetPath, const SkeletonAsset* expectedSkeleton) {
    const std::vector<std::uint8_t> bytes = ReadAssetBytesOrThrow(assetPath);
    if (bytes.size() < sizeof(GanimHeader)) {
        throw std::runtime_error("Truncated .ganim file: " + std::string(assetPath));
    }

    GanimHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (!ValidateAssetHeader(header.common, kGanimMagic, kGanimFormatVersion, sizeof(GanimHeader))) {
        throw std::runtime_error("Invalid .ganim header or unsupported version: " + std::string(assetPath));
    }

    if (expectedSkeleton && header.skeletonHash != 0 && expectedSkeleton->SkeletonHash() != 0 &&
        header.skeletonHash != expectedSkeleton->SkeletonHash()) {
        throw std::runtime_error("Animation clip skeletonHash mismatch: " + std::string(assetPath));
    }

    if (header.ozzBlobSize == 0 || !CheckByteRange(bytes.size(), header.ozzBlobOffset, header.ozzBlobSize)) {
        throw std::runtime_error("Corrupt .ganim ozz payload range: " + std::string(assetPath));
    }
    if (!CheckByteRange(bytes.size(), header.stringTableOffset, header.stringTableSize)) {
        throw std::runtime_error("Corrupt .ganim string table range: " + std::string(assetPath));
    }

    const std::uint64_t eventsBytes = static_cast<std::uint64_t>(header.eventCount) * sizeof(GanimEvent);
    if (header.eventCount > 0 && !CheckByteRange(bytes.size(), header.eventsOffset, eventsBytes)) {
        throw std::runtime_error("Corrupt .ganim events range: " + std::string(assetPath));
    }

    const std::span<const std::uint8_t> ozzBlob(
        bytes.data() + header.ozzBlobOffset, static_cast<std::size_t>(header.ozzBlobSize));
    ozz::unique_ptr<ozz::animation::Animation> ozzAnim = DeserializeOzzAnimation(ozzBlob, assetPath);

    if (expectedSkeleton && expectedSkeleton->JointCount() > 0 &&
        ozzAnim->num_tracks() > expectedSkeleton->JointCount()) {
        throw std::runtime_error(
            "Animation clip track count exceeds expected skeleton joint count: " + std::string(assetPath));
    }

    auto impl = std::make_unique<Impl>();
    impl->skeletonHash = header.skeletonHash;

    const std::string_view clipName =
        ReadAssetString(bytes, header.stringTableOffset, header.stringTableSize, header.nameOffset);
    impl->name = !clipName.empty() ? std::string(clipName) : std::string(ozzAnim->name());

    if (header.eventCount > 0) {
        impl->events.reserve(header.eventCount);
        const std::uint8_t* evBase = bytes.data() + header.eventsOffset;
        for (std::uint32_t i = 0; i < header.eventCount; ++i) {
            GanimEvent ev{};
            std::memcpy(&ev, evBase + static_cast<std::size_t>(i) * sizeof(GanimEvent), sizeof(GanimEvent));
            const std::string_view evName =
                ReadAssetString(bytes, header.stringTableOffset, header.stringTableSize, ev.nameOffset);
            impl->events.push_back({std::max(0.0f, ev.timeSeconds), std::string(evName)});
        }
        std::sort(impl->events.begin(), impl->events.end(), [](const AnimationEvent& a, const AnimationEvent& b) {
            return a.timeSeconds < b.timeSeconds;
        });
    }

    impl->animation = std::move(ozzAnim);
    return std::shared_ptr<AnimationClipAsset>(new AnimationClipAsset(std::move(impl)));
}

std::shared_ptr<AnimationClipAsset> AnimationClipAsset::LoadOzz(std::string_view assetPath, std::string name) {
    const std::vector<std::uint8_t> bytes = ReadAssetBytesOrThrow(assetPath);
    ozz::unique_ptr<ozz::animation::Animation> ozzAnim = DeserializeOzzAnimation(bytes, assetPath);

    auto impl = std::make_unique<Impl>();
    impl->name = !name.empty() ? std::move(name) : std::string(ozzAnim->name());
    impl->animation = std::move(ozzAnim);
    return std::shared_ptr<AnimationClipAsset>(new AnimationClipAsset(std::move(impl)));
}

std::uint64_t AnimationClipAsset::SkeletonHash() const noexcept { return impl_->skeletonHash; }
std::string_view AnimationClipAsset::Name() const noexcept { return impl_->name; }
float AnimationClipAsset::Duration() const noexcept {
    return impl_->animation ? impl_->animation->duration() : 0.0f;
}
std::int32_t AnimationClipAsset::TrackCount() const noexcept {
    return impl_->animation ? impl_->animation->num_tracks() : 0;
}
std::span<const AnimationEvent> AnimationClipAsset::Events() const noexcept { return impl_->events; }

void AnimationClipAsset::AddEvent(float timeSeconds, std::string name) {
    impl_->events.push_back({std::max(0.0f, timeSeconds), std::move(name)});
    std::sort(impl_->events.begin(), impl_->events.end(), [](const AnimationEvent& a, const AnimationEvent& b) {
        return a.timeSeconds < b.timeSeconds;
    });
}

void AnimationClipAsset::ClearEvents() noexcept {
    impl_->events.clear();
}

// ============================================================================
// AnimationMask
// ============================================================================

struct AnimationMask::Impl {
    std::shared_ptr<SkeletonAsset> skeleton;
    ozz::vector<ozz::math::SimdFloat4> jointWeights;
};

AnimationMask::AnimationMask(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AnimationMask::~AnimationMask() = default;

std::shared_ptr<AnimationMask> AnimationMask::Create(std::shared_ptr<SkeletonAsset> skeleton, float defaultWeight) {
    if (!skeleton || !skeleton->Internal().skeleton) {
        throw std::invalid_argument("AnimationMask requires a valid SkeletonAsset");
    }

    auto impl = std::make_unique<Impl>();
    const int numSoa = skeleton->Internal().skeleton->num_soa_joints();
    impl->skeleton = std::move(skeleton);
    impl->jointWeights.resize(static_cast<std::size_t>(numSoa),
        ozz::math::simd_float4::Load1(std::clamp(defaultWeight, 0.0f, 1.0f)));
    return std::shared_ptr<AnimationMask>(new AnimationMask(std::move(impl)));
}

void AnimationMask::SetJointWeight(std::int32_t jointIndex, float weight) noexcept {
    const auto* skel = impl_->skeleton->Internal().skeleton.get();
    if (!skel || jointIndex < 0 || jointIndex >= skel->num_joints()) {
        return;
    }
    const ozz::math::SimdFloat4 w = ozz::math::simd_float4::Load1(std::clamp(weight, 0.0f, 1.0f));
    ozz::math::SimdFloat4& vec = impl_->jointWeights[static_cast<std::size_t>(jointIndex / 4)];
    vec = ozz::math::SetI(vec, w, jointIndex & 3);
}

void AnimationMask::SetBranchWeight(std::int32_t rootJointIndex, float weight) noexcept {
    const auto* skel = impl_->skeleton->Internal().skeleton.get();
    if (!skel || rootJointIndex < 0 || rootJointIndex >= skel->num_joints()) {
        return;
    }
    const float clamped = std::clamp(weight, 0.0f, 1.0f);
    ozz::animation::IterateJointsDF(*skel, [&](int current, int /*parent*/) {
        SetJointWeight(current, clamped);
    }, rootJointIndex);
}

// ============================================================================
// Animator
// ============================================================================

namespace {

struct LayerSlot {
    std::shared_ptr<AnimationClipAsset> clip;
    std::shared_ptr<AnimationMask> mask;
    ozz::unique_ptr<ozz::animation::SamplingJob::Context> context;
    ozz::vector<ozz::math::SoaTransform> locals;
    float timeSeconds = 0.0f;
    float weight = 0.0f;
    float speed = 1.0f;
    bool loop = true;
    bool additive = false;
};

struct ActiveAimIk {
    bool enabled = false;
    AimIkConstraint desc{};
};

struct ActiveTwoBoneIk {
    bool enabled = false;
    TwoBoneIkConstraint desc{};
};

bool PrepareLayerClip(const ozz::animation::Skeleton* skel, LayerSlot& slot,
    const std::shared_ptr<AnimationClipAsset>& clip) noexcept {
    if (!clip) {
        return true;
    }
    const ozz::animation::Animation* anim = clip->Internal().animation.get();
    if (!anim || !skel) {
        return false;
    }
    const int numTracks = anim->num_tracks();
    if (numTracks > skel->num_joints()) {
        return false;
    }
    if (slot.context && slot.context->max_tracks() < numTracks) {
        slot.context->Resize(numTracks);
    }
    return true;
}

bool HasModifiedAncestor(const ozz::animation::Skeleton& skel, int jointIndex,
    std::span<const std::uint8_t> modifiedJoints) noexcept {
    const auto parents = skel.joint_parents();
    int cursor = jointIndex;
    while (cursor >= 0 && cursor < skel.num_joints()) {
        if (modifiedJoints[static_cast<std::size_t>(cursor)] != 0u) {
            return true;
        }
        cursor = parents[static_cast<std::size_t>(cursor)];
    }
    return false;
}

} // namespace

struct Animator::Impl {
    std::shared_ptr<SkeletonAsset> skeleton;
    std::array<LayerSlot, Animator::MaxLayers> layers{};
    LayerSlot fadeLayer{}; // dedicated outgoing cross-fade slot (no runtime alloc)
    float fadeRemaining = 0.0f;
    float fadeDuration = 0.0f;

    std::array<ActiveAimIk, Animator::MaxAimIkSlots> aimIks{};
    std::array<ActiveTwoBoneIk, Animator::MaxTwoBoneIkSlots> twoBoneIks{};

    // Preallocated evaluation & output buffers (zero allocs in Update())
    ozz::vector<ozz::math::SoaTransform> blendedLocals;
    ozz::vector<ozz::math::SoaTransform> fadeSnapshotLocals;
    ozz::vector<ozz::math::Float4x4> modelMatrices;
    std::vector<Mat4> skinMatrices;
    Vec3 boundingCenter{0.0f, 0.0f, 0.0f};
    float boundingRadius = 1.0f;
    bool fadeFromSnapshot = false;
    bool hasEvaluatedPose = false;

    // Preallocated buffers for external physics-driven poses (ragdolls, zero allocs per frame)
    ozz::vector<ozz::math::Float4x4> baseLocalFromParent;
    std::vector<Vec3> baseModelScale;
    std::vector<std::int32_t> drivenIndexMap;
    std::vector<std::uint8_t> ikDirtyJoints;
    bool hasExternalPoseBase = false;

    void RebuildSkinAndBounds() noexcept;
};

void Animator::Impl::RebuildSkinAndBounds() noexcept {
    const auto& skelInternal = skeleton->Internal();
    const ozz::animation::Skeleton* ozzSkel = skelInternal.skeleton.get();
    if (!ozzSkel) {
        return;
    }
    const int numJoints = ozzSkel->num_joints();

    // Build GPU skinning matrix palette: modelMatrices[ozzIdx] * inverseBindMatrices[skinIdx]
    const std::size_t skinCount = skelInternal.skinJointToOzzJoint.size();
    for (std::size_t s = 0; s < skinCount; ++s) {
        const std::int32_t ozzIdx = skelInternal.skinJointToOzzJoint[s];
        const ozz::math::Float4x4& modelM = (ozzIdx >= 0 && ozzIdx < numJoints)
            ? modelMatrices[static_cast<std::size_t>(ozzIdx)]
            : ozz::math::Float4x4::identity();
        const ozz::math::Float4x4 skinM = modelM * skelInternal.inverseBindMatrices[s];
        skinMatrices[s] = FromOzzFloat4x4(skinM);
    }

    // Compute tight model-space bounding sphere over joint origins for dynamic frustum culling
    if (numJoints > 0) {
        float p0[4]{};
        ozz::math::Store3PtrU(modelMatrices[0].cols[3], p0);
        Vec3 minPos{p0[0], p0[1], p0[2]};
        Vec3 maxPos = minPos;
        for (int j = 1; j < numJoints; ++j) {
            float pj[4]{};
            ozz::math::Store3PtrU(modelMatrices[static_cast<std::size_t>(j)].cols[3], pj);
            minPos.x = std::min(minPos.x, pj[0]);
            minPos.y = std::min(minPos.y, pj[1]);
            minPos.z = std::min(minPos.z, pj[2]);
            maxPos.x = std::max(maxPos.x, pj[0]);
            maxPos.y = std::max(maxPos.y, pj[1]);
            maxPos.z = std::max(maxPos.z, pj[2]);
        }
        boundingCenter = (minPos + maxPos) * 0.5f;
        float maxDistSq = 0.0f;
        for (int j = 0; j < numJoints; ++j) {
            float pj[4]{};
            ozz::math::Store3PtrU(modelMatrices[static_cast<std::size_t>(j)].cols[3], pj);
            maxDistSq = std::max(maxDistSq, LengthSq(Vec3{pj[0], pj[1], pj[2]} - boundingCenter));
        }
        boundingRadius = std::sqrt(maxDistSq);
    }
}

Animator::Animator(std::shared_ptr<SkeletonAsset> skeleton) : impl_(std::make_unique<Impl>()) {
    if (!skeleton || !skeleton->Internal().skeleton || skeleton->JointCount() <= 0) {
        throw std::invalid_argument("Animator requires a valid non-empty SkeletonAsset");
    }

    impl_->skeleton = std::move(skeleton);
    const auto* ozzSkel = impl_->skeleton->Internal().skeleton.get();
    const int numJoints = ozzSkel->num_joints();
    const auto rest = ozzSkel->joint_rest_poses();

    auto initSlot = [&](LayerSlot& slot) {
        slot.context = ozz::make_unique<ozz::animation::SamplingJob::Context>(numJoints);
        slot.locals.assign(rest.begin(), rest.end());
    };
    for (LayerSlot& layer : impl_->layers) {
        initSlot(layer);
    }
    impl_->layers[0].weight = 1.0f;
    initSlot(impl_->fadeLayer);

    impl_->blendedLocals.assign(rest.begin(), rest.end());
    impl_->fadeSnapshotLocals.assign(rest.begin(), rest.end());
    impl_->modelMatrices.resize(static_cast<std::size_t>(numJoints), ozz::math::Float4x4::identity());
    impl_->skinMatrices.resize(impl_->skeleton->SkinJointCount(), Mat4Identity());
    impl_->baseLocalFromParent.resize(static_cast<std::size_t>(numJoints), ozz::math::Float4x4::identity());
    impl_->baseModelScale.resize(static_cast<std::size_t>(numJoints), Vec3{1.0f, 1.0f, 1.0f});
    impl_->drivenIndexMap.resize(static_cast<std::size_t>(numJoints), -1);
    impl_->ikDirtyJoints.resize(static_cast<std::size_t>(numJoints), 0u);

    // Evaluate rest pose immediately so GetJoint* / SkinMatrices() are valid before first Update().
    Update(0.0f, nullptr);
}

Animator::~Animator() = default;
Animator::Animator(Animator&&) noexcept = default;
Animator& Animator::operator=(Animator&&) noexcept = default;

void Animator::CrossFadeFromCurrentPose(float fadeSeconds) noexcept {
    if (!impl_ || fadeSeconds <= 1e-4f || !impl_->hasEvaluatedPose) {
        if (impl_) {
            impl_->fadeLayer.clip.reset();
            impl_->fadeLayer.mask.reset();
            impl_->fadeFromSnapshot = false;
            impl_->fadeRemaining = 0.0f;
            impl_->fadeDuration = 0.0f;
        }
        return;
    }
    std::copy(impl_->blendedLocals.begin(), impl_->blendedLocals.end(), impl_->fadeSnapshotLocals.begin());
    impl_->fadeLayer.clip.reset();
    impl_->fadeLayer.mask.reset();
    impl_->fadeFromSnapshot = true;
    impl_->fadeRemaining = fadeSeconds;
    impl_->fadeDuration = fadeSeconds;
}

bool Animator::IsTransitioning() const noexcept {
    return impl_ && impl_->fadeRemaining > 1e-4f;
}

float Animator::TransitionRemaining() const noexcept {
    return impl_ ? std::max(0.0f, impl_->fadeRemaining) : 0.0f;
}

void Animator::Play(std::shared_ptr<AnimationClipAsset> clip, float fadeSeconds, bool loop, float speed) {
    if (!impl_) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton ? impl_->skeleton->Internal().skeleton.get() : nullptr;
    LayerSlot& primary = impl_->layers[0];
    if (!PrepareLayerClip(ozzSkel, primary, clip)) {
        return;
    }
    bool hasExtraNormalLayers = false;
    for (std::uint32_t i = 1; i < MaxLayers; ++i) {
        if (!impl_->layers[i].additive && impl_->layers[i].clip && impl_->layers[i].weight > 1e-4f) {
            hasExtraNormalLayers = true;
            break;
        }
    }

    if (fadeSeconds > 1e-4f && impl_->hasEvaluatedPose) {
        if (!hasExtraNormalLayers && impl_->fadeRemaining <= 1e-4f && primary.clip && primary.clip != clip) {
            impl_->fadeFromSnapshot = false;
            impl_->fadeLayer.clip = std::move(primary.clip);
            impl_->fadeLayer.mask = primary.mask;
            impl_->fadeLayer.timeSeconds = primary.timeSeconds;
            impl_->fadeLayer.loop = primary.loop;
            impl_->fadeLayer.speed = primary.speed;
            impl_->fadeLayer.weight = 1.0f;
            impl_->fadeLayer.context->Invalidate();
            impl_->fadeRemaining = fadeSeconds;
            impl_->fadeDuration = fadeSeconds;
        } else {
            // Interrupted cross-fade, active Blend1D, or restarting the same clip (e.g. consecutive hit reacts):
            // snapshot the exact on-screen pose so the blend never pops.
            CrossFadeFromCurrentPose(fadeSeconds);
        }
    } else {
        impl_->fadeFromSnapshot = false;
        impl_->fadeLayer.clip.reset();
        impl_->fadeLayer.mask.reset();
        impl_->fadeRemaining = 0.0f;
        impl_->fadeDuration = 0.0f;
    }

    primary.clip = std::move(clip);
    primary.timeSeconds = 0.0f;
    primary.weight = 1.0f;
    primary.loop = loop;
    primary.speed = speed;
    primary.additive = false;
    primary.context->Invalidate();
}

void Animator::SetBlend1D(std::shared_ptr<AnimationClipAsset> clipA,
    std::shared_ptr<AnimationClipAsset> clipB, float alpha, bool loop, float speed) {
    if (!impl_) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton ? impl_->skeleton->Internal().skeleton.get() : nullptr;
    if (!PrepareLayerClip(ozzSkel, impl_->layers[0], clipA) ||
        !PrepareLayerClip(ozzSkel, impl_->layers[1], clipB)) {
        return;
    }
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    if (!impl_->fadeFromSnapshot) {
        impl_->fadeLayer.clip.reset();
        impl_->fadeLayer.mask.reset();
        impl_->fadeRemaining = 0.0f;
        impl_->fadeDuration = 0.0f;
    }

    if (impl_->layers[0].clip != clipA) {
        impl_->layers[0].clip = std::move(clipA);
        impl_->layers[0].timeSeconds = 0.0f;
        impl_->layers[0].context->Invalidate();
    }
    if (impl_->layers[1].clip != clipB) {
        impl_->layers[1].clip = std::move(clipB);
        impl_->layers[1].timeSeconds = 0.0f;
        impl_->layers[1].context->Invalidate();
    }
    if (t <= 1e-4f) {
        impl_->layers[1].timeSeconds = 0.0f;
    }

    impl_->layers[0].weight = 1.0f - t;
    impl_->layers[0].loop = loop;
    impl_->layers[0].speed = speed;
    impl_->layers[0].additive = false;

    impl_->layers[1].weight = t;
    impl_->layers[1].loop = loop;
    impl_->layers[1].speed = speed;
    impl_->layers[1].additive = false;
}

void Animator::SetLayerClip(std::uint32_t layer, std::shared_ptr<AnimationClipAsset> clip,
    float weight, bool loop, float speed) {
    if (!impl_ || layer >= MaxLayers) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton ? impl_->skeleton->Internal().skeleton.get() : nullptr;
    LayerSlot& slot = impl_->layers[layer];
    if (!PrepareLayerClip(ozzSkel, slot, clip)) {
        return;
    }
    if (layer == 0 && !impl_->fadeFromSnapshot) {
        impl_->fadeLayer.clip.reset();
        impl_->fadeLayer.mask.reset();
        impl_->fadeRemaining = 0.0f;
        impl_->fadeDuration = 0.0f;
    }
    slot.clip = std::move(clip);
    slot.timeSeconds = 0.0f;
    slot.weight = std::max(0.0f, weight);
    slot.loop = loop;
    slot.speed = speed;
    slot.context->Invalidate();
}

void Animator::SetLayerWeight(std::uint32_t layer, float weight) noexcept {
    if (impl_ && layer < MaxLayers) {
        impl_->layers[layer].weight = std::max(0.0f, weight);
    }
}

void Animator::SetLayerTime(std::uint32_t layer, float timeSeconds) noexcept {
    if (impl_ && layer < MaxLayers) {
        impl_->layers[layer].timeSeconds = std::isfinite(timeSeconds) ? std::max(0.0f, timeSeconds) : 0.0f;
        impl_->layers[layer].context->Invalidate();
    }
}

void Animator::SetLayerSpeed(std::uint32_t layer, float speed) noexcept {
    if (impl_ && layer < MaxLayers) {
        impl_->layers[layer].speed = std::isfinite(speed) ? speed : 0.0f;
    }
}

float Animator::LayerTime(std::uint32_t layer) const noexcept {
    return (impl_ && layer < MaxLayers) ? impl_->layers[layer].timeSeconds : 0.0f;
}

void Animator::SetLayerMask(std::uint32_t layer, std::shared_ptr<AnimationMask> mask) noexcept {
    if (!impl_ || layer >= MaxLayers) {
        return;
    }
    if (mask) {
        const auto* skel = impl_->skeleton ? impl_->skeleton->Internal().skeleton.get() : nullptr;
        const auto* maskSkel = mask->Internal().skeleton ? mask->Internal().skeleton->Internal().skeleton.get() : nullptr;
        if (!skel || !maskSkel || maskSkel->num_soa_joints() != skel->num_soa_joints()) {
            return;
        }
    }
    impl_->layers[layer].mask = std::move(mask);
}

void Animator::SetLayerAdditive(std::uint32_t layer, bool additive) noexcept {
    if (impl_ && layer < MaxLayers) {
        impl_->layers[layer].additive = additive;
    }
}

void Animator::ClearLayer(std::uint32_t layer) noexcept {
    if (!impl_ || layer >= MaxLayers) {
        return;
    }
    LayerSlot& slot = impl_->layers[layer];
    slot.clip.reset();
    slot.mask.reset();
    slot.timeSeconds = 0.0f;
    slot.weight = 0.0f;
    slot.additive = false;
    slot.context->Invalidate();
}

void Animator::SetAimIk(const AimIkConstraint& constraint) noexcept {
    SetAimIk(0u, constraint);
}

void Animator::SetAimIk(std::uint32_t slot, const AimIkConstraint& constraint) noexcept {
    if (!impl_ || slot >= MaxAimIkSlots) {
        return;
    }
    impl_->aimIks[slot].enabled = constraint.jointIndex >= 0 && constraint.weight > 1e-5f;
    impl_->aimIks[slot].desc = constraint;
}

void Animator::ClearAimIk() noexcept {
    ClearAllAimIk();
}

void Animator::ClearAimIk(std::uint32_t slot) noexcept {
    if (impl_ && slot < MaxAimIkSlots) {
        impl_->aimIks[slot].enabled = false;
    }
}

void Animator::ClearAllAimIk() noexcept {
    if (!impl_) {
        return;
    }
    for (ActiveAimIk& slot : impl_->aimIks) {
        slot.enabled = false;
    }
}

void Animator::SetTwoBoneIk(std::uint32_t slot, const TwoBoneIkConstraint& constraint) noexcept {
    if (!impl_ || slot >= MaxTwoBoneIkSlots) {
        return;
    }
    impl_->twoBoneIks[slot].enabled =
        constraint.startJoint >= 0 && constraint.midJoint >= 0 && constraint.endJoint >= 0 &&
        constraint.weight > 1e-5f;
    impl_->twoBoneIks[slot].desc = constraint;
}

void Animator::ClearTwoBoneIk(std::uint32_t slot) noexcept {
    if (impl_ && slot < MaxTwoBoneIkSlots) {
        impl_->twoBoneIks[slot].enabled = false;
    }
}

void Animator::ClearAllTwoBoneIk() noexcept {
    if (!impl_) {
        return;
    }
    for (ActiveTwoBoneIk& slot : impl_->twoBoneIks) {
        slot.enabled = false;
    }
}

void Animator::Update(float dt, std::vector<FiredAnimationEvent>* outEvents) {
    if (!impl_ || !impl_->skeleton) {
        return;
    }
    const auto& skelInternal = impl_->skeleton->Internal();
    const ozz::animation::Skeleton* ozzSkel = skelInternal.skeleton.get();
    if (!ozzSkel) {
        return;
    }

    const float clampedDt = (std::isfinite(dt) && dt > 0.0f) ? dt : 0.0f;

    // Advance cross-fade timer with Smoothstep S-curve for soft ease-in / ease-out transitions.
    float fadeAlpha = 0.0f;
    const bool hasFadeSource = impl_->fadeFromSnapshot || static_cast<bool>(impl_->fadeLayer.clip);
    if (impl_->fadeRemaining > 0.0f && hasFadeSource) {
        impl_->fadeRemaining = std::max(0.0f, impl_->fadeRemaining - clampedDt);
        if (impl_->fadeRemaining <= 1e-5f || impl_->fadeDuration <= 1e-5f) {
            impl_->fadeRemaining = 0.0f;
            impl_->fadeDuration = 0.0f;
            impl_->fadeFromSnapshot = false;
            impl_->fadeLayer.clip.reset();
            impl_->fadeLayer.mask.reset();
        } else {
            const float u = std::clamp(impl_->fadeRemaining / impl_->fadeDuration, 0.0f, 1.0f);
            fadeAlpha = u * u * (3.0f - 2.0f * u);
        }
    }

    const auto advanceAndSample = [&](LayerSlot& slot, float effectiveWeight, std::uint32_t layerIdx,
                                      bool recordEvents) -> bool {
        if (!slot.clip || effectiveWeight <= 1e-5f) {
            return false;
        }
        const ozz::animation::Animation* anim = slot.clip->Internal().animation.get();
        if (!anim) {
            return false;
        }
        const float duration = anim->duration();
        const float prevTime = slot.timeSeconds;
        float currTime = prevTime + clampedDt * slot.speed;

        const auto events = slot.clip->Events();
        if (duration > 1e-6f) {
            const float delta = clampedDt * (std::isfinite(slot.speed) ? slot.speed : 0.0f);
            const float endTime = prevTime + delta;
            if (slot.loop) {
                float wrapped = std::fmod(endTime, duration);
                if (wrapped < 0.0f) {
                    wrapped += duration;
                }
                if (wrapped == 0.0f) {
                    wrapped = 0.0f;
                }
                if (recordEvents && outEvents && !events.empty() && delta != 0.0f) {
                    constexpr int kMaxEventWrapsPerStep = 8;
                    if (delta > 0.0f) {
                        if (endTime < duration) {
                            CollectEventsInInterval(events, prevTime, wrapped, false, layerIdx, *outEvents);
                        } else {
                            CollectEventsInInterval(events, prevTime, duration, true, layerIdx, *outEvents);
                            const int intermediateWraps = std::min(kMaxEventWrapsPerStep,
                                static_cast<int>(std::floor(endTime / duration)) - 1);
                            for (int w = 0; w < intermediateWraps; ++w) {
                                CollectEventsInInterval(events, 0.0f, duration, true, layerIdx, *outEvents);
                            }
                            CollectEventsInInterval(events, 0.0f, wrapped, false, layerIdx, *outEvents);
                        }
                    } else {
                        if (endTime >= 0.0f) {
                            CollectEventsInReverseInterval(events, wrapped, prevTime, false, layerIdx, *outEvents);
                        } else {
                            CollectEventsInReverseInterval(events, 0.0f, prevTime, true, layerIdx, *outEvents);
                            const int intermediateWraps = std::min(kMaxEventWrapsPerStep,
                                static_cast<int>(std::floor(-endTime / duration)));
                            for (int w = 0; w < intermediateWraps; ++w) {
                                CollectEventsInReverseInterval(events, 0.0f, duration, true, layerIdx, *outEvents);
                            }
                            CollectEventsInReverseInterval(events, wrapped, duration, false, layerIdx, *outEvents);
                        }
                    }
                }
                currTime = wrapped;
            } else {
                currTime = std::clamp(endTime, 0.0f, duration);
                if (recordEvents && outEvents && !events.empty()) {
                    if (delta > 0.0f && currTime > prevTime) {
                        const bool hitEnd = (currTime >= duration);
                        CollectEventsInInterval(events, prevTime, currTime, hitEnd, layerIdx, *outEvents);
                    } else if (delta < 0.0f && currTime < prevTime) {
                        const bool hitStart = (currTime <= 0.0f);
                        CollectEventsInReverseInterval(events, currTime, prevTime, hitStart, layerIdx, *outEvents);
                    }
                }
            }
        }
        slot.timeSeconds = currTime;

        const float ratio = (duration > 1e-6f) ? std::clamp(currTime / duration, 0.0f, 1.0f) : 0.0f;
        if (anim->num_tracks() > ozzSkel->num_joints() || !slot.context ||
            slot.context->max_tracks() < anim->num_tracks()) {
            return false;
        }

        ozz::animation::SamplingJob sampleJob;
        sampleJob.animation = anim;
        sampleJob.context = slot.context.get();
        sampleJob.ratio = ratio;
        sampleJob.output = ozz::make_span(slot.locals);
        return sampleJob.Run();
    };

    std::array<ozz::animation::BlendingJob::Layer, MaxLayers + 1> normalLayers{};
    std::size_t normalCount = 0;
    std::array<ozz::animation::BlendingJob::Layer, MaxLayers> additiveLayers{};
    std::size_t additiveCount = 0;
    int singleFastLayerIdx = -1;

    if (fadeAlpha > 0.0f) {
        if (impl_->fadeFromSnapshot) {
            ozz::animation::BlendingJob::Layer& dst = normalLayers[normalCount++];
            dst.weight = fadeAlpha;
            dst.transform = ozz::make_span(impl_->fadeSnapshotLocals);
        } else if (advanceAndSample(impl_->fadeLayer, fadeAlpha, 0u, false)) {
            ozz::animation::BlendingJob::Layer& dst = normalLayers[normalCount++];
            dst.weight = fadeAlpha;
            dst.transform = ozz::make_span(impl_->fadeLayer.locals);
            if (impl_->fadeLayer.mask) {
                dst.joint_weights = ozz::make_span(impl_->fadeLayer.mask->Internal().jointWeights);
            }
        }
    }

    for (std::uint32_t i = 0; i < MaxLayers; ++i) {
        LayerSlot& slot = impl_->layers[i];
        float w = slot.weight;
        if (!slot.additive && fadeAlpha > 0.0f) {
            w *= (1.0f - fadeAlpha);
        }
        if (!advanceAndSample(slot, w, i, true)) {
            continue;
        }
        ozz::animation::BlendingJob::Layer blendLayer{};
        blendLayer.weight = w;
        blendLayer.transform = ozz::make_span(slot.locals);
        if (slot.mask) {
            blendLayer.joint_weights = ozz::make_span(slot.mask->Internal().jointWeights);
        }
        if (slot.additive) {
            additiveLayers[additiveCount++] = blendLayer;
        } else {
            normalLayers[normalCount++] = blendLayer;
            if (normalCount == 1 && !slot.mask) {
                singleFastLayerIdx = static_cast<int>(i);
            }
        }
    }

    if (normalCount == 0 && additiveCount == 0) {
        const auto rest = ozzSkel->joint_rest_poses();
        std::copy(rest.begin(), rest.end(), impl_->blendedLocals.begin());
    } else if (normalCount == 1 && additiveCount == 0 && singleFastLayerIdx >= 0 &&
               std::abs(normalLayers[0].weight - 1.0f) <= 1e-4f) {
        // Zero-overhead single-clip fast path (skips BlendingJob)
        const auto& src = impl_->layers[static_cast<std::size_t>(singleFastLayerIdx)].locals;
        std::copy(src.begin(), src.end(), impl_->blendedLocals.begin());
    } else {
        ozz::animation::BlendingJob blendJob;
        blendJob.threshold = 0.1f;
        blendJob.layers = ozz::span<const ozz::animation::BlendingJob::Layer>(normalLayers.data(), normalCount);
        blendJob.additive_layers =
            ozz::span<const ozz::animation::BlendingJob::Layer>(additiveLayers.data(), additiveCount);
        blendJob.rest_pose = ozzSkel->joint_rest_poses();
        blendJob.output = ozz::make_span(impl_->blendedLocals);
        if (!blendJob.Run()) {
            const auto rest = ozzSkel->joint_rest_poses();
            std::copy(rest.begin(), rest.end(), impl_->blendedLocals.begin());
        }
    }
    impl_->hasEvaluatedPose = true;

    // Local-to-model hierarchy evaluation
    ozz::animation::LocalToModelJob ltmJob;
    ltmJob.skeleton = ozzSkel;
    ltmJob.input = ozz::make_span(impl_->blendedLocals);
    ltmJob.output = ozz::make_span(impl_->modelMatrices);
    ltmJob.Run();

    const int numJoints = ozzSkel->num_joints();

    // Two-bone IK constraints (foot/limb grounding): track each modified subtree root separately
    // because ozz::animation::LocalToModelJob::from stops as soon as traversal leaves that subtree.
    std::fill(impl_->ikDirtyJoints.begin(), impl_->ikDirtyJoints.end(), 0u);
    std::array<int, MaxTwoBoneIkSlots> dirtyTwoBoneRoots{};
    std::size_t dirtyTwoBoneRootCount = 0;
    const auto flushTwoBoneDirtySubtrees = [&]() {
        if (dirtyTwoBoneRootCount == 0) {
            return;
        }
        std::sort(dirtyTwoBoneRoots.begin(),
            dirtyTwoBoneRoots.begin() + static_cast<std::ptrdiff_t>(dirtyTwoBoneRootCount));
        for (std::size_t r = 0; r < dirtyTwoBoneRootCount; ++r) {
            const int rootJoint = dirtyTwoBoneRoots[r];
            if (r > 0 && rootJoint == dirtyTwoBoneRoots[r - 1]) {
                continue;
            }
            ltmJob.from = rootJoint;
            ltmJob.Run();
        }
        dirtyTwoBoneRootCount = 0;
        std::fill(impl_->ikDirtyJoints.begin(), impl_->ikDirtyJoints.end(), 0u);
    };

    for (const ActiveTwoBoneIk& slot : impl_->twoBoneIks) {
        if (!slot.enabled) {
            continue;
        }
        const TwoBoneIkConstraint& ik = slot.desc;
        if (ik.startJoint >= numJoints || ik.midJoint >= numJoints || ik.endJoint >= numJoints) {
            continue;
        }
        if (dirtyTwoBoneRootCount > 0 &&
            (HasModifiedAncestor(*ozzSkel, ik.startJoint, impl_->ikDirtyJoints) ||
             HasModifiedAncestor(*ozzSkel, ik.midJoint, impl_->ikDirtyJoints) ||
             HasModifiedAncestor(*ozzSkel, ik.endJoint, impl_->ikDirtyJoints))) {
            flushTwoBoneDirtySubtrees();
        }
        const Vec3 midAxis = Normalize(ik.midAxis, {0.0f, 0.0f, 1.0f});
        const Vec3 pole = Normalize(ik.poleVector, {0.0f, 1.0f, 0.0f});
        ozz::math::SimdQuaternion startCorr{};
        ozz::math::SimdQuaternion midCorr{};

        ozz::animation::IKTwoBoneJob ikJob;
        ikJob.target = ToOzzSimdVector(ik.targetModelSpace, 1.0f);
        ikJob.mid_axis = ToOzzSimdVector(midAxis);
        ikJob.pole_vector = ToOzzSimdVector(pole);
        ikJob.twist_angle = ik.twistAngleRadians;
        ikJob.soften = std::clamp(ik.soften, 0.0f, 1.0f);
        ikJob.weight = std::clamp(ik.weight, 0.0f, 1.0f);
        ikJob.start_joint = &impl_->modelMatrices[static_cast<std::size_t>(ik.startJoint)];
        ikJob.mid_joint = &impl_->modelMatrices[static_cast<std::size_t>(ik.midJoint)];
        ikJob.end_joint = &impl_->modelMatrices[static_cast<std::size_t>(ik.endJoint)];
        ikJob.start_joint_correction = &startCorr;
        ikJob.mid_joint_correction = &midCorr;
        if (ikJob.Run()) {
            ApplyJointRotationCorrectionInSoa(ozz::make_span(impl_->blendedLocals), ik.startJoint, startCorr);
            ApplyJointRotationCorrectionInSoa(ozz::make_span(impl_->blendedLocals), ik.midJoint, midCorr);
            impl_->ikDirtyJoints[static_cast<std::size_t>(ik.startJoint)] = 1u;
            impl_->ikDirtyJoints[static_cast<std::size_t>(ik.midJoint)] = 1u;
            dirtyTwoBoneRoots[dirtyTwoBoneRootCount++] = ik.startJoint;
        }
    }
    flushTwoBoneDirtySubtrees();

    // Aim IK constraints (multi-joint head/neck/chest/turret tracking)
    for (const ActiveAimIk& slot : impl_->aimIks) {
        if (!slot.enabled) {
            continue;
        }
        const AimIkConstraint& aim = slot.desc;
        if (aim.jointIndex < 0 || aim.jointIndex >= numJoints || aim.weight <= 1e-5f) {
            continue;
        }
        const Vec3 fwd = Normalize(aim.forwardAxis, {0.0f, 0.0f, 1.0f});
        const Vec3 up = Normalize(aim.upAxis, {0.0f, 1.0f, 0.0f});
        const Vec3 pole = Normalize(aim.poleVector, {0.0f, 1.0f, 0.0f});
        ozz::math::SimdQuaternion aimCorr{};

        ozz::animation::IKAimJob aimJob;
        aimJob.target = ToOzzSimdVector(aim.targetModelSpace, 1.0f);
        aimJob.forward = ToOzzSimdVector(fwd);
        aimJob.up = ToOzzSimdVector(up);
        aimJob.pole_vector = ToOzzSimdVector(pole);
        aimJob.twist_angle = aim.twistAngleRadians;
        aimJob.weight = std::clamp(aim.weight, 0.0f, 1.0f);
        aimJob.joint = &impl_->modelMatrices[static_cast<std::size_t>(aim.jointIndex)];
        aimJob.joint_correction = &aimCorr;
        if (aimJob.Run()) {
            ApplyJointRotationCorrectionInSoa(ozz::make_span(impl_->blendedLocals), aim.jointIndex, aimCorr);
            ltmJob.from = aim.jointIndex;
            ltmJob.Run();
        }
    }

    impl_->RebuildSkinAndBounds();
}

void Animator::CaptureExternalPoseBase() noexcept {
    if (!impl_ || !impl_->skeleton) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton->Internal().skeleton.get();
    if (!ozzSkel) {
        return;
    }
    const int numJoints = ozzSkel->num_joints();
    const auto parents = ozzSkel->joint_parents();

    for (int j = 0; j < numJoints; ++j) {
        const auto idx = static_cast<std::size_t>(j);
        ozz::math::Transform t{};
        if (ozz::math::ToAffine(impl_->modelMatrices[idx], &t)) {
            impl_->baseModelScale[idx] = {t.scale.x, t.scale.y, t.scale.z};
        } else {
            impl_->baseModelScale[idx] = {1.0f, 1.0f, 1.0f};
        }

        const int parent = parents[idx];
        if (parent >= 0 && parent < numJoints) {
            ozz::math::SimdInt4 invertible{};
            const ozz::math::Float4x4 invParent = ozz::math::Invert(
                impl_->modelMatrices[static_cast<std::size_t>(parent)], &invertible);
            if (ozz::math::AreAllTrue1(invertible)) {
                impl_->baseLocalFromParent[idx] = invParent * impl_->modelMatrices[idx];
            } else {
                impl_->baseLocalFromParent[idx] = ozz::math::Float4x4::identity();
            }
        } else {
            impl_->baseLocalFromParent[idx] = impl_->modelMatrices[idx];
        }
    }
    impl_->hasExternalPoseBase = true;
}

void Animator::ApplyExternalJointPoses(std::span<const ExternalJointPose> drivenJoints) noexcept {
    if (!impl_ || !impl_->skeleton) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton->Internal().skeleton.get();
    if (!ozzSkel) {
        return;
    }
    if (!impl_->hasExternalPoseBase) {
        CaptureExternalPoseBase();
    }

    const int numJoints = ozzSkel->num_joints();
    const auto parents = ozzSkel->joint_parents();

    std::fill(impl_->drivenIndexMap.begin(), impl_->drivenIndexMap.end(), -1);
    for (std::size_t k = 0; k < drivenJoints.size(); ++k) {
        const std::int32_t j = drivenJoints[k].jointIndex;
        if (j >= 0 && j < numJoints) {
            impl_->drivenIndexMap[static_cast<std::size_t>(j)] = static_cast<std::int32_t>(k);
        }
    }

    // Topological parent-before-child evaluation: driven joints adopt external physics transforms
    // while keeping their captured skeleton scale; non-driven descendants rigidly follow parents.
    for (int j = 0; j < numJoints; ++j) {
        const auto idx = static_cast<std::size_t>(j);
        const std::int32_t drivenIdx = impl_->drivenIndexMap[idx];
        if (drivenIdx >= 0) {
            const ExternalJointPose& ext = drivenJoints[static_cast<std::size_t>(drivenIdx)];
            const Quat q = QuatNormalize(ext.rotation);
            const Vec3 s = impl_->baseModelScale[idx];
            impl_->modelMatrices[idx] = ozz::math::Float4x4::FromAffine(
                ToOzzSimdVector(ext.position, 1.0f),
                ozz::math::simd_float4::Load(q.x, q.y, q.z, q.w),
                ToOzzSimdVector(s, 1.0f));
        } else {
            const int parent = parents[idx];
            if (parent >= 0 && parent < numJoints) {
                impl_->modelMatrices[idx] =
                    impl_->modelMatrices[static_cast<std::size_t>(parent)] * impl_->baseLocalFromParent[idx];
            } else {
                impl_->modelMatrices[idx] = impl_->baseLocalFromParent[idx];
            }
        }
    }

    impl_->RebuildSkinAndBounds();
}

const std::shared_ptr<SkeletonAsset>& Animator::Skeleton() const noexcept {
    static const std::shared_ptr<SkeletonAsset> kEmpty;
    return impl_ ? impl_->skeleton : kEmpty;
}

std::span<const Mat4> Animator::SkinMatrices() const noexcept {
    if (!impl_) {
        return {};
    }
    return impl_->skinMatrices;
}

SkinnedPose Animator::BuildSkinnedPose(float boundsPadding) const noexcept {
    if (!impl_) {
        return {};
    }
    return {
        .skinMatrices = impl_->skinMatrices.data(),
        .jointCount = static_cast<std::uint32_t>(impl_->skinMatrices.size()),
        .boundingCenter = impl_->boundingCenter,
        .boundingRadius = impl_->boundingRadius + std::max(0.0f, boundsPadding),
#ifndef NDEBUG
        .debugAnimator = this,
#endif
    };
}

Mat4 Animator::GetJointModelMatrix(std::int32_t jointIndex) const noexcept {
    if (!impl_ || jointIndex < 0 || static_cast<std::size_t>(jointIndex) >= impl_->modelMatrices.size()) {
        return Mat4Identity();
    }
    return FromOzzFloat4x4(impl_->modelMatrices[static_cast<std::size_t>(jointIndex)]);
}

Mat4 Animator::GetJointWorldMatrix(std::int32_t jointIndex, const Transform3D& rootTransform) const noexcept {
    return rootTransform.WorldMatrix() * GetJointModelMatrix(jointIndex);
}

Transform3D Animator::GetJointWorldTransform(std::int32_t jointIndex,
    const Transform3D& rootTransform) const noexcept {
    const ozz::math::Float4x4 worldOzz = ToOzzFloat4x4(GetJointWorldMatrix(jointIndex, rootTransform));
    ozz::math::Transform t{};
    if (!ozz::math::ToAffine(worldOzz, &t)) {
        return rootTransform;
    }
    return FromOzzTransform(t);
}

#ifndef NDEBUG
void Animator::CollectDebugSkeleton(const Transform3D& rootTransform, std::vector<DebugBoneSegment>& outBones) const {
    if (!impl_ || !impl_->skeleton) {
        return;
    }
    const ozz::animation::Skeleton* ozzSkel = impl_->skeleton->Internal().skeleton.get();
    if (!ozzSkel) {
        return;
    }
    const int numJoints = ozzSkel->num_joints();
    if (numJoints <= 0 || static_cast<std::size_t>(numJoints) > impl_->modelMatrices.size()) {
        return;
    }

    const Mat4 rootWorld = rootTransform.WorldMatrix();
    const auto parents = ozzSkel->joint_parents();
    const auto extractWorldPos = [&](int jointIdx) noexcept -> Vec3 {
        const Mat4 m = FromOzzFloat4x4(impl_->modelMatrices[static_cast<std::size_t>(jointIdx)]);
        const Vec4 p = rootWorld * Vec4{m.cols[3].x, m.cols[3].y, m.cols[3].z, 1.0f};
        return {p.x, p.y, p.z};
    };

    for (int j = 0; j < numJoints; ++j) {
        const Vec3 childPos = extractWorldPos(j);
        const int parent = parents[static_cast<std::size_t>(j)];
        if (parent >= 0 && parent < numJoints) {
            outBones.push_back({extractWorldPos(parent), childPos, false});
        } else {
            outBones.push_back({childPos, childPos, true});
        }
    }
}
#endif

void UpdateAnimatorsParallel(JobSystem& jobs, std::span<Animator*> animators, float dt) {
    if (animators.empty()) {
        return;
    }
    if (animators.size() == 1) {
        if (animators[0]) {
            animators[0]->Update(dt, nullptr);
        }
        return;
    }
    jobs.ParallelFor(static_cast<std::uint32_t>(animators.size()), 1u, [&](std::uint32_t begin, std::uint32_t end) {
        for (std::uint32_t i = begin; i < end; ++i) {
            if (Animator* anim = animators[i]) {
                anim->Update(dt, nullptr);
            }
        }
    });
}

} // namespace gck
