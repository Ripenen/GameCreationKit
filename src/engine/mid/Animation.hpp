#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/Transform3D.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck {

class Animator;
class JobSystem;

// Compact extension attached to Object3D (32 bytes in Release, 40 bytes in Debug; fits in ExtensionSet inline SBO)
// to bind an Animator's frame skinning matrix palette for GPU compute skinning.
struct SkinnedPose {
    const Mat4* skinMatrices = nullptr;
    std::uint32_t jointCount = 0;
    Vec3 boundingCenter{0.0f, 0.0f, 0.0f};
    float boundingRadius = 0.0f;
#ifndef NDEBUG
    const Animator* debugAnimator = nullptr;
#endif
};

#ifndef NDEBUG
struct DebugBoneSegment {
    Vec3 parentPos{0.0f, 0.0f, 0.0f};
    Vec3 childPos{0.0f, 0.0f, 0.0f};
    bool isRoot = false;
};
#endif

struct AnimationEvent {
    float timeSeconds = 0.0f;
    std::string name;
};

struct FiredAnimationEvent {
    std::string_view name;
    float timeSeconds = 0.0f;
    std::uint32_t layerIndex = 0;
};

struct AimIkConstraint {
    std::int32_t jointIndex = -1;
    Vec3 targetModelSpace{0.0f, 0.0f, 0.0f};
    Vec3 forwardAxis{0.0f, 0.0f, 1.0f};
    Vec3 upAxis{0.0f, 1.0f, 0.0f};
    Vec3 poleVector{0.0f, 1.0f, 0.0f};
    float weight = 1.0f;
    float twistAngleRadians = 0.0f;
};

struct TwoBoneIkConstraint {
    std::int32_t startJoint = -1;
    std::int32_t midJoint = -1;
    std::int32_t endJoint = -1;
    Vec3 targetModelSpace{0.0f, 0.0f, 0.0f};
    Vec3 midAxis{0.0f, 0.0f, 1.0f};
    Vec3 poleVector{0.0f, 1.0f, 0.0f};
    float weight = 1.0f;
    float soften = 0.97f;
    float twistAngleRadians = 0.0f;
};

struct ExternalJointPose {
    std::int32_t jointIndex = -1;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation = QuatIdentity();
};

// Shared immutable runtime skeleton backed by ozz::animation::Skeleton (PIMPL).
class SkeletonAsset final {
public:
    GCK_ENGINE_API ~SkeletonAsset();
    SkeletonAsset(const SkeletonAsset&) = delete;
    SkeletonAsset& operator=(const SkeletonAsset&) = delete;

    // Loads a cooked binary .gskel skeleton (ozz archive + skinning joint indices + inverse bind matrices)
    // via the asset VFS (loose assets/ override or mounted assets.gpack).
    GCK_ENGINE_API static std::shared_ptr<SkeletonAsset> LoadGskel(std::string_view assetPath);

    // Loads a raw binary .ozz skeleton archive via the asset VFS.
    GCK_ENGINE_API static std::shared_ptr<SkeletonAsset> LoadOzz(std::string_view assetPath);

    GCK_ENGINE_API std::uint64_t SkeletonHash() const noexcept;
    GCK_ENGINE_API std::int32_t JointCount() const noexcept;
    GCK_ENGINE_API std::uint32_t SkinJointCount() const noexcept;
    GCK_ENGINE_API std::int32_t FindJoint(std::string_view name) const noexcept;
    GCK_ENGINE_API std::string_view JointName(std::int32_t jointIndex) const noexcept;
    GCK_ENGINE_API std::int32_t JointParent(std::int32_t jointIndex) const noexcept;
    GCK_ENGINE_API Transform3D RestPose(std::int32_t jointIndex) const noexcept;

    struct Impl;
    const Impl& Internal() const noexcept { return *impl_; }

private:
    explicit SkeletonAsset(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Shared immutable runtime animation clip backed by ozz::animation::Animation (PIMPL).
class AnimationClipAsset final {
public:
    GCK_ENGINE_API ~AnimationClipAsset();
    AnimationClipAsset(const AnimationClipAsset&) = delete;
    AnimationClipAsset& operator=(const AnimationClipAsset&) = delete;

    // Loads a cooked binary .ganim clip (ozz archive + clip metadata + timeline events) via the asset VFS.
    // When expectedSkeleton is non-null and both hashes are non-zero, validates skeletonHash compatibility.
    GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadGanim(
        std::string_view assetPath, const SkeletonAsset* expectedSkeleton = nullptr);

    // Loads a raw binary .ozz animation archive via the asset VFS.
    GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadOzz(
        std::string_view assetPath, std::string name = {});

    GCK_ENGINE_API std::uint64_t SkeletonHash() const noexcept;
    GCK_ENGINE_API std::string_view Name() const noexcept;
    GCK_ENGINE_API float Duration() const noexcept;
    GCK_ENGINE_API std::int32_t TrackCount() const noexcept;
    GCK_ENGINE_API std::span<const AnimationEvent> Events() const noexcept;
    GCK_ENGINE_API void AddEvent(float timeSeconds, std::string name);
    GCK_ENGINE_API void ClearEvents() noexcept;

    struct Impl;
    const Impl& Internal() const noexcept { return *impl_; }

private:
    explicit AnimationClipAsset(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Per-joint blending weight mask (stored in ozz SIMD layout via PIMPL) for layered animations.
class AnimationMask final {
public:
    GCK_ENGINE_API ~AnimationMask();
    AnimationMask(const AnimationMask&) = delete;
    AnimationMask& operator=(const AnimationMask&) = delete;

    GCK_ENGINE_API static std::shared_ptr<AnimationMask> Create(
        std::shared_ptr<SkeletonAsset> skeleton, float defaultWeight = 1.0f);

    GCK_ENGINE_API void SetJointWeight(std::int32_t jointIndex, float weight) noexcept;
    GCK_ENGINE_API void SetBranchWeight(std::int32_t rootJointIndex, float weight) noexcept;

    struct Impl;
    const Impl& Internal() const noexcept { return *impl_; }

private:
    explicit AnimationMask(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Per-instance runtime pose evaluator (zero heap allocations during Update()).
class Animator final {
public:
    static constexpr std::uint32_t MaxLayers = 4;
    static constexpr std::uint32_t MaxAimIkSlots = 4;
    static constexpr std::uint32_t MaxTwoBoneIkSlots = 2;

    GCK_ENGINE_API explicit Animator(std::shared_ptr<SkeletonAsset> skeleton);
    GCK_ENGINE_API ~Animator();
    Animator(const Animator&) = delete;
    Animator& operator=(const Animator&) = delete;
    GCK_ENGINE_API Animator(Animator&&) noexcept;
    GCK_ENGINE_API Animator& operator=(Animator&&) noexcept;

    // Playback & cross-fade helpers (layer 0 + dedicated zero-alloc crossfade slot)
    GCK_ENGINE_API void Play(std::shared_ptr<AnimationClipAsset> clip, float fadeSeconds = 0.0f,
        bool loop = true, float speed = 1.0f);
    GCK_ENGINE_API void SetBlend1D(std::shared_ptr<AnimationClipAsset> clipA,
        std::shared_ptr<AnimationClipAsset> clipB, float alpha, bool loop = true, float speed = 1.0f);
    // Snapshots the current blended pose and smoothly cross-fades out of it over fadeSeconds
    // into the active layer(s) (handles interrupted fades, same-clip restarts, and Blend1D transitions).
    GCK_ENGINE_API void CrossFadeFromCurrentPose(float fadeSeconds) noexcept;
    GCK_ENGINE_API bool IsTransitioning() const noexcept;
    GCK_ENGINE_API float TransitionRemaining() const noexcept;

    // Multi-layer blending API (normal & additive layers, optional per-bone masks)
    GCK_ENGINE_API void SetLayerClip(std::uint32_t layer, std::shared_ptr<AnimationClipAsset> clip,
        float weight = 1.0f, bool loop = true, float speed = 1.0f);
    GCK_ENGINE_API void SetLayerWeight(std::uint32_t layer, float weight) noexcept;
    GCK_ENGINE_API void SetLayerTime(std::uint32_t layer, float timeSeconds) noexcept;
    GCK_ENGINE_API void SetLayerSpeed(std::uint32_t layer, float speed) noexcept;
    GCK_ENGINE_API float LayerTime(std::uint32_t layer) const noexcept;
    GCK_ENGINE_API void SetLayerMask(std::uint32_t layer, std::shared_ptr<AnimationMask> mask) noexcept;
    GCK_ENGINE_API void SetLayerAdditive(std::uint32_t layer, bool additive) noexcept;
    GCK_ENGINE_API void ClearLayer(std::uint32_t layer) noexcept;

    // Procedural post-pose IK constraints
    GCK_ENGINE_API void SetAimIk(const AimIkConstraint& constraint) noexcept;
    GCK_ENGINE_API void SetAimIk(std::uint32_t slot, const AimIkConstraint& constraint) noexcept;
    GCK_ENGINE_API void ClearAimIk() noexcept;
    GCK_ENGINE_API void ClearAimIk(std::uint32_t slot) noexcept;
    GCK_ENGINE_API void ClearAllAimIk() noexcept;
    GCK_ENGINE_API void SetTwoBoneIk(std::uint32_t slot, const TwoBoneIkConstraint& constraint) noexcept;
    GCK_ENGINE_API void ClearTwoBoneIk(std::uint32_t slot) noexcept;
    GCK_ENGINE_API void ClearAllTwoBoneIk() noexcept;

    // Advances timers, evaluates SamplingJob -> BlendingJob -> LocalToModelJob -> IK -> skinning matrices.
    GCK_ENGINE_API void Update(float dt, std::vector<FiredAnimationEvent>* outEvents = nullptr);

    // Captures the current animated model-space hierarchy (parent-relative transforms & joint scales)
    // as the reference pose for external physics-driven updates (e.g. ragdoll death, zero allocations).
    GCK_ENGINE_API void CaptureExternalPoseBase() noexcept;
    // Overrides driven joints in model space (preserving each joint's captured scale), rigidly propagates
    // non-driven child joints (fingers, feet, held props), and rebuilds skinning matrices & bounds.
    GCK_ENGINE_API void ApplyExternalJointPoses(std::span<const ExternalJointPose> drivenJoints) noexcept;

    GCK_ENGINE_API const std::shared_ptr<SkeletonAsset>& Skeleton() const noexcept;
    GCK_ENGINE_API std::span<const Mat4> SkinMatrices() const noexcept;
    GCK_ENGINE_API SkinnedPose BuildSkinnedPose(float boundsPadding = 0.5f) const noexcept;

    // Joint attachment / socket queries
    GCK_ENGINE_API Mat4 GetJointModelMatrix(std::int32_t jointIndex) const noexcept;
    GCK_ENGINE_API Mat4 GetJointWorldMatrix(std::int32_t jointIndex,
        const Transform3D& rootTransform) const noexcept;
    GCK_ENGINE_API Transform3D GetJointWorldTransform(std::int32_t jointIndex,
        const Transform3D& rootTransform) const noexcept;
#ifndef NDEBUG
    GCK_ENGINE_API void CollectDebugSkeleton(const Transform3D& rootTransform,
        std::vector<DebugBoneSegment>& outBones) const;
#endif

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Updates all active animators concurrently across JobSystem worker threads.
GCK_ENGINE_API void UpdateAnimatorsParallel(JobSystem& jobs, std::span<Animator*> animators, float dt);

} // namespace gck
