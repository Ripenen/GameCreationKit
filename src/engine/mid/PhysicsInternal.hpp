#pragma once

#include "mid/Physics.hpp"
#include "core/JobSystem.hpp"
#include "core/Math3D.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Skeleton/Skeleton.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace gck::detail_phys {

namespace ObjectLayers {
inline constexpr JPH::ObjectLayer NonMoving = 0;
inline constexpr JPH::ObjectLayer Moving = 1;
inline constexpr JPH::ObjectLayer Sensor = 2;
inline constexpr JPH::ObjectLayer CharacterOnly = 3;
inline constexpr JPH::ObjectLayer Ragdoll = 4;
inline constexpr JPH::ObjectLayer Count = 5;
} // namespace ObjectLayers

namespace BroadPhaseLayers {
inline constexpr JPH::BroadPhaseLayer NonMoving(0);
inline constexpr JPH::BroadPhaseLayer Moving(1);
inline constexpr JPH::uint Count = 2;
} // namespace BroadPhaseLayers

inline constexpr JPH::uint64 kVehicleChassisUserDataTag = 0x47434B5F56454831ull;
inline constexpr std::uint32_t kInvalidSnapshot = std::numeric_limits<std::uint32_t>::max();

class BroadPhaseLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BroadPhaseLayerInterfaceImpl() {
        map_[ObjectLayers::NonMoving] = BroadPhaseLayers::NonMoving;
        map_[ObjectLayers::Moving] = BroadPhaseLayers::Moving;
        map_[ObjectLayers::Sensor] = BroadPhaseLayers::Moving;
        map_[ObjectLayers::CharacterOnly] = BroadPhaseLayers::Moving;
        map_[ObjectLayers::Ragdoll] = BroadPhaseLayers::Moving;
    }

    JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return map_[layer];
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        switch (static_cast<JPH::BroadPhaseLayer::Type>(layer)) {
        case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::NonMoving):
            return "NON_MOVING";
        case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::Moving):
            return "MOVING";
        default:
            return "UNKNOWN";
        }
    }
#endif

private:
    JPH::BroadPhaseLayer map_[ObjectLayers::Count];
};

class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer1, JPH::BroadPhaseLayer layer2) const override {
        if (layer1 == ObjectLayers::Sensor || layer1 == ObjectLayers::CharacterOnly) {
            return false;
        }
        if (layer1 == ObjectLayers::NonMoving) {
            return layer2 == BroadPhaseLayers::Moving;
        }
        return true;
    }
};

class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer1, JPH::ObjectLayer layer2) const override {
        if (layer1 == ObjectLayers::Sensor || layer2 == ObjectLayers::Sensor
            || layer1 == ObjectLayers::CharacterOnly || layer2 == ObjectLayers::CharacterOnly) {
            return false;
        }
        if (layer1 == ObjectLayers::NonMoving) {
            return layer2 == ObjectLayers::Moving || layer2 == ObjectLayers::Ragdoll;
        }
        return true;
    }
};

class ExcludeSensorObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer) const override {
        return layer == ObjectLayers::NonMoving || layer == ObjectLayers::Moving;
    }
};

class DefaultRaycastObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer) const override {
        return layer != ObjectLayers::Ragdoll;
    }
};

class CharacterObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer) const override {
        return layer == ObjectLayers::NonMoving || layer == ObjectLayers::Moving
            || layer == ObjectLayers::CharacterOnly;
    }
};

class JoltRuntimeLease final {
public:
    JoltRuntimeLease() {
        std::scoped_lock lock(mutex_);
        if (refCount_++ == 0) {
            JPH::RegisterDefaultAllocator();
            JPH::Factory::sInstance = new JPH::Factory();
            JPH::RegisterTypes();
        }
    }

    ~JoltRuntimeLease() {
        std::scoped_lock lock(mutex_);
        if (--refCount_ == 0) {
            JPH::UnregisterTypes();
            delete JPH::Factory::sInstance;
            JPH::Factory::sInstance = nullptr;
        }
    }

    JoltRuntimeLease(const JoltRuntimeLease&) = delete;
    JoltRuntimeLease& operator=(const JoltRuntimeLease&) = delete;

private:
    static inline std::mutex mutex_;
    static inline std::uint32_t refCount_ = 0;
};

inline JPH::Vec3 ToJolt(Vec3 v) noexcept {
    return JPH::Vec3(v.x, v.y, v.z);
}

inline JPH::Quat ToJolt(Quat q) noexcept {
    const Quat n = QuatNormalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}

inline Vec3 FromJolt(JPH::RVec3Arg v) noexcept {
    return {static_cast<float>(v.GetX()), static_cast<float>(v.GetY()), static_cast<float>(v.GetZ())};
}

inline Quat FromJolt(JPH::QuatArg q) noexcept {
    return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}

inline JPH::EMotionType ToJoltMotionType(MotionType type) noexcept {
    switch (type) {
    case MotionType::Static:    return JPH::EMotionType::Static;
    case MotionType::Kinematic: return JPH::EMotionType::Kinematic;
    case MotionType::Dynamic:   return JPH::EMotionType::Dynamic;
    }
    return JPH::EMotionType::Dynamic;
}

inline MotionType FromJoltMotionType(JPH::EMotionType type) noexcept {
    switch (type) {
    case JPH::EMotionType::Static:    return MotionType::Static;
    case JPH::EMotionType::Kinematic: return MotionType::Kinematic;
    case JPH::EMotionType::Dynamic:   return MotionType::Dynamic;
    }
    return MotionType::Static;
}

inline CharacterGroundState FromJoltGroundState(JPH::CharacterBase::EGroundState state) noexcept {
    switch (state) {
    case JPH::CharacterBase::EGroundState::OnGround:      return CharacterGroundState::OnGround;
    case JPH::CharacterBase::EGroundState::OnSteepGround: return CharacterGroundState::OnSteepGround;
    case JPH::CharacterBase::EGroundState::NotSupported:
    case JPH::CharacterBase::EGroundState::InAir:         return CharacterGroundState::InAir;
    }
    return CharacterGroundState::InAir;
}

struct DynamicBodySnapshot {
    JPH::BodyID id{};
    Vec3 prevPos{};
    Quat prevRot{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 currPos{};
    Quat currRot{0.0f, 0.0f, 0.0f, 1.0f};
    bool isSphere = false;
    bool wasActive = true;
};

} // namespace gck::detail_phys

namespace gck {

struct Physics::Impl final {
    class PhysicsContactListener final : public JPH::ContactListener {
    public:
        explicit PhysicsContactListener(Physics::Impl& phys) noexcept : physics_(phys) {}

        void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
            const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override;
        void OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
            const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override;

    private:
        void RecordSphereGround(const JPH::Body& inBody1, const JPH::Body& inBody2,
            const JPH::ContactManifold& inManifold) const noexcept;

        Physics::Impl& physics_;
    };

    explicit Impl(const PhysicsSettings& settings);
    ~Impl();

    void TrackDynamicBody(JPH::BodyID id, Vec3 pos, Quat rot, bool isSphere);
    void UntrackDynamicBody(JPH::BodyID id) noexcept;
    void MarkSphereGrounded(std::uint32_t bodyIdx) noexcept;
    void ClearSphereGroundedFlags() noexcept;

    // Destruction order: physicsSystem -> jobSystem -> tempAllocator -> runtimeLease.
    detail_phys::JoltRuntimeLease runtimeLease;
    JPH::TempAllocatorImplWithMallocFallback tempAllocator;
    std::unique_ptr<JPH::JobSystem> jobSystem;
    detail_phys::BroadPhaseLayerInterfaceImpl broadPhaseLayerInterface;
    detail_phys::ObjectVsBroadPhaseLayerFilterImpl objectVsBroadPhaseLayerFilter;
    detail_phys::ObjectLayerPairFilterImpl objectLayerPairFilter;
    PhysicsContactListener contactListener;
    JPH::PhysicsSystem physicsSystem;

    float fixedTimeStep = 1.0f / 120.0f;
    float accumulator = 0.0f;
    std::uint32_t maxSubSteps = 6;
    std::vector<detail_phys::DynamicBodySnapshot> dynamicBodies;
    std::vector<std::uint32_t> bodyIndexToSnapshot;
    std::unique_ptr<std::atomic<std::uint8_t>[]> sphereGroundedFlags;
    std::unique_ptr<std::uint32_t[]> groundedDirtyIndices;
    std::atomic<std::uint32_t> groundedDirtyCount{0};
    std::size_t maxBodiesCapacity = 0;
    std::mutex collisionMutex;
    std::vector<PhysicsVehicle::Impl*> vehicles;
    std::vector<PhysicsRagdoll::Impl*> ragdolls;
#ifndef NDEBUG
    std::vector<const JPH::CharacterVirtual*> debugCharacters;
    mutable JPH::BodyIDVector debugBodyIdsScratch;
#endif
    JPH::CollisionGroup::GroupID nextRagdollGroupId = 1u;
};

struct PhysicsVehicle::Impl final {
    static constexpr std::size_t WheelCount = 4;

    Physics::Impl& physics;
    JPH::Body* body = nullptr;
    JPH::Ref<JPH::VehicleConstraint> constraint;
    JPH::WheeledVehicleController* controller = nullptr;

    Transform3D prevChassis{};
    Transform3D currChassis{};
    std::array<Transform3D, WheelCount> prevWheels{};
    std::array<Transform3D, WheelCount> currWheels{};
    VehicleCollisionImpact pendingCollision{};
    bool hasPendingCollision = false;

    Impl(Physics::Impl& phys, const VehicleDesc& desc);
    ~Impl();

    void SnapshotPose() noexcept;
    void CapturePose() noexcept;
};

struct PhysicsRagdoll::Impl final {
    Physics::Impl& physics;
    JPH::Ref<JPH::Ragdoll> ragdoll;
    std::size_t partCount = 0;
    bool active = false;
    std::vector<Transform3D> prevTransforms;
    std::vector<Transform3D> currTransforms;

    Impl(Physics::Impl& phys, const RagdollDesc& desc);
    ~Impl();

    void SnapshotPose() noexcept;
    void CapturePose() noexcept;
};

} // namespace gck
