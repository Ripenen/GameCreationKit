#include "mid/Physics.hpp"
#include "core/JobSystem.hpp"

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
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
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
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace gck {
namespace {

namespace ObjectLayers {
constexpr JPH::ObjectLayer NonMoving = 0;
constexpr JPH::ObjectLayer Moving = 1;
constexpr JPH::ObjectLayer Sensor = 2;
constexpr JPH::ObjectLayer CharacterOnly = 3;
constexpr JPH::ObjectLayer Ragdoll = 4;
constexpr JPH::ObjectLayer Count = 5;
} // namespace ObjectLayers

namespace BroadPhaseLayers {
constexpr JPH::BroadPhaseLayer NonMoving(0);
constexpr JPH::BroadPhaseLayer Moving(1);
constexpr JPH::uint Count = 2;
} // namespace BroadPhaseLayers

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

inline Vec3 LerpVec3(Vec3 a, Vec3 b, float t) noexcept {
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
    };
}

inline Quat NlerpQuat(Quat a, Quat b, float t) noexcept {
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
    }
    return QuatNormalize({
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t,
    });
}

inline JPH::EMotionType ToJoltMotionType(MotionType type) noexcept {
    switch (type) {
    case MotionType::Static:
        return JPH::EMotionType::Static;
    case MotionType::Kinematic:
        return JPH::EMotionType::Kinematic;
    case MotionType::Dynamic:
        return JPH::EMotionType::Dynamic;
    }
    return JPH::EMotionType::Dynamic;
}

inline MotionType FromJoltMotionType(JPH::EMotionType type) noexcept {
    switch (type) {
    case JPH::EMotionType::Static:
        return MotionType::Static;
    case JPH::EMotionType::Kinematic:
        return MotionType::Kinematic;
    case JPH::EMotionType::Dynamic:
        return MotionType::Dynamic;
    }
    return MotionType::Static;
}

inline CharacterGroundState FromJoltGroundState(JPH::CharacterBase::EGroundState state) noexcept {
    switch (state) {
    case JPH::CharacterBase::EGroundState::OnGround:
        return CharacterGroundState::OnGround;
    case JPH::CharacterBase::EGroundState::OnSteepGround:
        return CharacterGroundState::OnSteepGround;
    case JPH::CharacterBase::EGroundState::NotSupported:
    case JPH::CharacterBase::EGroundState::InAir:
        return CharacterGroundState::InAir;
    }
    return CharacterGroundState::InAir;
}

JPH::RefConst<JPH::Shape> BuildFeetOriginCapsule(float totalHeight, float radius) {
    const float clampedRadius = std::max(radius, 0.1f);
    const float halfCylinder = std::max(0.5f * (totalHeight - 2.0f * clampedRadius), 0.05f);
    const JPH::RefConst<JPH::Shape> capsule = new JPH::CapsuleShape(halfCylinder, clampedRadius);
    return JPH::RotatedTranslatedShapeSettings(
        JPH::Vec3(0.0f, halfCylinder + clampedRadius, 0.0f),
        JPH::Quat::sIdentity(),
        capsule).Create().Get();
}

// Bridges Jolt Physics' barrier/job graph onto the shared engine JobSystem (zero heap allocations).
class JoltJobSystemAdapter final : public JPH::JobSystemWithBarrier {
public:
    JoltJobSystemAdapter(JPH::uint maxJobs, JPH::uint maxBarriers, gck::JobSystem& engineJobs)
        : JPH::JobSystemWithBarrier(maxBarriers), engineJobs_(engineJobs) {
        jobs_.Init(maxJobs, maxJobs);
    }

    ~JoltJobSystemAdapter() override {
        engineJobs_.Wait(inFlightJobs_);
    }

    int GetMaxConcurrency() const override {
        return static_cast<int>(engineJobs_.TotalThreadCount());
    }

    JobHandle CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JPH::uint32 inNumDependencies = 0) override {
        Job* job = AllocateJob(inName, inColor, inJobFunction, inNumDependencies);
        JobHandle handle(job);
        if (inNumDependencies == 0) {
            QueueJob(job);
        }
        return handle;
    }

    void CreateJobs(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JobHandle* outJobs, JPH::uint32 inNumJobs, JPH::uint32 inNumDependencies = 0) override {
        for (JPH::uint32 i = 0; i < inNumJobs; ++i) {
            Job* job = AllocateJob(inName, inColor, inJobFunction, inNumDependencies);
            outJobs[i] = JobHandle(job);
        }
        if (inNumDependencies == 0 && inNumJobs > 0) {
            static_assert(sizeof(JobHandle) == sizeof(Job*));
            QueueJobs(reinterpret_cast<Job**>(outJobs), inNumJobs);
        }
    }

protected:
    void QueueJob(Job* inJob) override {
        engineJobs_.SubmitRaw(MakeJoltWrapperJob(inJob, &inFlightJobs_), JobPriority::Frame);
    }

    void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override {
        std::array<gck::Job, 64> batch{};
        std::size_t batchCount = 0u;
        for (JPH::uint i = 0; i < inNumJobs; ++i) {
            batch[batchCount++] = MakeJoltWrapperJob(inJobs[i], &inFlightJobs_);
            if (batchCount == batch.size()) {
                engineJobs_.SubmitBatchRaw(batch, JobPriority::Frame);
                batchCount = 0u;
            }
        }
        if (batchCount > 0u) {
            engineJobs_.SubmitBatchRaw(std::span<const gck::Job>(batch.data(), batchCount), JobPriority::Frame);
        }
    }

    void FreeJob(Job* inJob) override {
        jobs_.DestructObject(inJob);
    }

private:
    using AvailableJobs = JPH::FixedSizeFreeList<Job>;

    static gck::Job MakeJoltWrapperJob(Job* inJob, JobCounter* counter) noexcept {
        inJob->AddRef();
        return gck::JobSystem::MakeJob([inJob](std::uint32_t) noexcept {
            inJob->Execute();
            inJob->Release();
        }, counter);
    }

    Job* AllocateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JPH::uint32 inNumDependencies) {
        for (;;) {
            const JPH::uint32 index = jobs_.ConstructObject(inName, inColor, this, inJobFunction, inNumDependencies);
            if (index != AvailableJobs::cInvalidObjectIndex) {
                return &jobs_.Get(index);
            }
            if (!engineJobs_.TryHelpOne()) {
                std::this_thread::yield();
            }
        }
    }

    gck::JobSystem& engineJobs_;
    AvailableJobs jobs_;
    JobCounter inFlightJobs_{};
};

std::unique_ptr<JPH::JobSystem> CreateJoltJobSystem(gck::JobSystem* sharedJobs) {
    if (sharedJobs) {
        return std::make_unique<JoltJobSystemAdapter>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, *sharedJobs);
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    const int workerCount = static_cast<int>(hw > 1u ? hw - 1u : 1u);
    return std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, workerCount);
}

struct RigidBodyCommonDesc {
    Vec3 offset{};
    MotionType motionType = MotionType::Dynamic;
    float friction = 0.5f;
    float restitution = 0.2f;
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;
    float mass = 0.0f;
    Vec3 linearVelocity{};
    Vec3 angularVelocity{};
    ColliderLayer layer = ColliderLayer::Default;
};

BodyId AddShapeBody(JPH::PhysicsSystem& system, const Transform3D& transform, const JPH::Shape* shape,
    const RigidBodyCommonDesc& desc) {
    JPH::ObjectLayer layer =
        desc.motionType == MotionType::Static ? ObjectLayers::NonMoving : ObjectLayers::Moving;
    bool isSensor = false;
    if (desc.layer == ColliderLayer::Sensor) {
        layer = ObjectLayers::Sensor;
        isSensor = true;
    } else if (desc.layer == ColliderLayer::CharacterOnly) {
        layer = ObjectLayers::CharacterOnly;
        isSensor = false;
    } else if (desc.layer == ColliderLayer::Ragdoll) {
        layer = ObjectLayers::Ragdoll;
        isSensor = false;
    }
    const Vec3 worldPos = transform.position + desc.offset;
    JPH::BodyCreationSettings bodySettings(
        shape,
        JPH::RVec3(worldPos.x, worldPos.y, worldPos.z),
        ToJolt(transform.rotation),
        ToJoltMotionType(desc.motionType),
        layer);
    bodySettings.mIsSensor = isSensor;
    bodySettings.mFriction = desc.friction;
    bodySettings.mRestitution = desc.restitution;
    bodySettings.mLinearDamping = desc.linearDamping;
    bodySettings.mAngularDamping = desc.angularDamping;
    bodySettings.mLinearVelocity = ToJolt(desc.linearVelocity);
    bodySettings.mAngularVelocity = ToJolt(desc.angularVelocity);
    if (desc.motionType == MotionType::Dynamic && desc.mass > 0.0f) {
        bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        bodySettings.mMassPropertiesOverride.mMass = desc.mass;
    }

    JPH::BodyInterface& bodyInterface = system.GetBodyInterface();
    const JPH::EActivation activation =
        desc.motionType == MotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
    const JPH::BodyID joltId = bodyInterface.CreateAndAddBody(bodySettings, activation);
    if (joltId.IsInvalid()) {
        throw std::runtime_error("Jolt physics body capacity exceeded");
    }

    return BodyId{joltId.GetIndexAndSequenceNumber()};
}

BodyId AddShapeBody(JPH::PhysicsSystem& system, Object3D& object, const JPH::Shape* shape,
    const RigidBodyCommonDesc& desc) {
    const BodyId id = AddShapeBody(system, object.transform, shape, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

struct DynamicBodySnapshot {
    JPH::BodyID id{};
    Vec3 prevPos{};
    Quat prevRot{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 currPos{};
    Quat currRot{0.0f, 0.0f, 0.0f, 1.0f};
    bool isSphere = false;
};

constexpr std::uint32_t InvalidSnapshot = std::numeric_limits<std::uint32_t>::max();

} // namespace

struct Physics::Impl final {
    class VehicleContactListener final : public JPH::ContactListener {
    public:
        explicit VehicleContactListener(Physics::Impl& phys) noexcept : physics_(phys) {}

        void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
            const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override;

    private:
        Physics::Impl& physics_;
    };

    explicit Impl(const PhysicsSettings& settings)
        : tempAllocator(settings.tempAllocatorBytes),
          jobSystem(CreateJoltJobSystem(settings.jobSystem)),
          contactListener(*this),
          fixedTimeStep(std::max(settings.fixedTimeStep, 1.0f / 240.0f)),
          maxSubSteps(std::max<std::uint32_t>(settings.maxSubSteps, 1u)),
          bodyIndexToSnapshot(settings.maxBodies, InvalidSnapshot) {
        physicsSystem.Init(
            settings.maxBodies,
            0, // default body mutex count
            settings.maxBodyPairs,
            settings.maxContactConstraints,
            broadPhaseLayerInterface,
            objectVsBroadPhaseLayerFilter,
            objectLayerPairFilter);
        physicsSystem.SetGravity(ToJolt(settings.gravity));
        physicsSystem.SetContactListener(&contactListener);

        // Slightly higher sleep threshold lets slow-rolling spheres & settling crates rest cleanly.
        JPH::PhysicsSettings joltSettings = physicsSystem.GetPhysicsSettings();
        joltSettings.mPointVelocitySleepThreshold = 0.06f;
        joltSettings.mTimeBeforeSleep = 0.35f;
        physicsSystem.SetPhysicsSettings(joltSettings);

        dynamicBodies.reserve(128);
    }

    ~Impl() {
        physicsSystem.SetContactListener(nullptr);
    }

    void TrackDynamicBody(JPH::BodyID id, Vec3 pos, Quat rot, bool isSphere) {
        const std::uint32_t bodyIdx = id.GetIndex();
        if (bodyIdx >= bodyIndexToSnapshot.size()) {
            return;
        }
        const auto slot = static_cast<std::uint32_t>(dynamicBodies.size());
        dynamicBodies.push_back({id, pos, rot, pos, rot, isSphere});
        bodyIndexToSnapshot[bodyIdx] = slot;
    }

    void UntrackDynamicBody(JPH::BodyID id) noexcept {
        const std::uint32_t bodyIdx = id.GetIndex();
        if (bodyIdx >= bodyIndexToSnapshot.size()) {
            return;
        }
        const std::uint32_t slot = bodyIndexToSnapshot[bodyIdx];
        if (slot == InvalidSnapshot) {
            return;
        }
        const std::uint32_t lastSlot = static_cast<std::uint32_t>(dynamicBodies.size() - 1u);
        if (slot != lastSlot) {
            dynamicBodies[slot] = dynamicBodies[lastSlot];
            bodyIndexToSnapshot[dynamicBodies[slot].id.GetIndex()] = slot;
        }
        dynamicBodies.pop_back();
        bodyIndexToSnapshot[bodyIdx] = InvalidSnapshot;
    }

    // Destruction order: physicsSystem -> jobSystem -> tempAllocator -> runtimeLease.
    JoltRuntimeLease runtimeLease;
    JPH::TempAllocatorImpl tempAllocator;
    std::unique_ptr<JPH::JobSystem> jobSystem;
    BroadPhaseLayerInterfaceImpl broadPhaseLayerInterface;
    ObjectVsBroadPhaseLayerFilterImpl objectVsBroadPhaseLayerFilter;
    ObjectLayerPairFilterImpl objectLayerPairFilter;
    VehicleContactListener contactListener;
    JPH::PhysicsSystem physicsSystem;

    float fixedTimeStep = 1.0f / 120.0f;
    float accumulator = 0.0f;
    std::uint32_t maxSubSteps = 6;
    std::vector<DynamicBodySnapshot> dynamicBodies;
    std::vector<std::uint32_t> bodyIndexToSnapshot;
    std::mutex collisionMutex;
    std::vector<PhysicsVehicle::Impl*> vehicles;
    std::vector<PhysicsRagdoll::Impl*> ragdolls;
    JPH::CollisionGroup::GroupID nextRagdollGroupId = 1u;
};

class CharacterContactListenerImpl final : public JPH::CharacterContactListener {
public:
    void OnAdjustBodyVelocity(const JPH::CharacterVirtual*, const JPH::Body& inBody2,
        JPH::Vec3&, JPH::Vec3& ioAngularVelocity) override {
        // Ignore angular surface velocity of rolling spheres and tipping dynamic crates so the
        // upward-moving back surface of a forward-rolling sphere never jerks/launches the player.
        if (inBody2.GetMotionType() == JPH::EMotionType::Dynamic) {
            ioAngularVelocity = JPH::Vec3::sZero();
        }
    }

    void OnContactAdded(const JPH::CharacterVirtual* inCharacter, const JPH::CharacterContact& inContact,
        JPH::CharacterContactSettings& ioSettings) override {
        ConfigureContact(inCharacter, inContact, ioSettings);
    }

    void OnContactPersisted(const JPH::CharacterVirtual* inCharacter, const JPH::CharacterContact& inContact,
        JPH::CharacterContactSettings& ioSettings) override {
        ConfigureContact(inCharacter, inContact, ioSettings);
    }

private:
    static void ConfigureContact(const JPH::CharacterVirtual* character, const JPH::CharacterContact& contact,
        JPH::CharacterContactSettings& ioSettings) noexcept {
        if (contact.mMotionTypeB != JPH::EMotionType::Dynamic) {
            return;
        }
        // Standing on top or beveled edge of a dynamic body must not inject horizontal/tipping
        // impulses from gravity velocity or motionless grazing contact.
        if (contact.mContactNormal.GetY() > 0.35f) {
            ioSettings.mCanReceiveImpulses = false;
            return;
        }
        const JPH::Vec3 vel = character->GetLinearVelocity();
        const float horizInto = -(vel.GetX() * contact.mContactNormal.GetX() +
            vel.GetZ() * contact.mContactNormal.GetZ());
        if (horizInto <= 0.15f) {
            ioSettings.mCanReceiveImpulses = false;
        }
    }
};

struct PhysicsCharacter::Impl final {
    Physics::Impl& physics;
    CharacterContactListenerImpl contactListener;
    JPH::Ref<JPH::CharacterVirtual> character;
    JPH::RefConst<JPH::Shape> standingShape;
    JPH::RefConst<JPH::Shape> crouchShape;
    JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings{};
    Vec3 prevPosition{};
    Vec3 currPosition{};
    bool crouched = false;

    Impl(Physics::Impl& phys, const CharacterPhysicsDesc& desc)
        : physics(phys),
          standingShape(BuildFeetOriginCapsule(desc.standingHeight, desc.radius)),
          crouchShape(BuildFeetOriginCapsule(desc.crouchHeight, desc.radius)),
          prevPosition(desc.position),
          currPosition(desc.position) {
        JPH::CharacterVirtualSettings settings{};
        settings.mUp = JPH::Vec3::sAxisY();
        settings.mMaxSlopeAngle = desc.maxSlopeRadians;
        // CharacterVirtual::mMass only injects an off-center downward point-impulse (mMass * g * dt)
        // at mGroundPosition, which tips and shakes lighter crates when standing on their edges;
        // horizontal pushing is governed independently by mMaxStrength.
        settings.mMass = 0.0f;
        settings.mMaxStrength = desc.maxPushStrength;
        settings.mShape = standingShape;
        // Accept ground support contacts only on the lower hemisphere of the feet-origin capsule.
        settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -std::max(desc.radius, 0.1f));
        settings.mEnhancedInternalEdgeRemoval = true;
        // Smooth penetration recovery prevents sharp 1-tick camera snaps when pushing rigid bodies.
        settings.mPenetrationRecoverySpeed = 0.45f;

        character = new JPH::CharacterVirtual(
            &settings,
            JPH::RVec3(desc.position.x, desc.position.y, desc.position.z),
            JPH::Quat::sIdentity(),
            0,
            &physics.physicsSystem);
        character->SetListener(&contactListener);

        updateSettings.mStickToFloorStepDown = JPH::Vec3(0.0f, -std::max(desc.stickToFloorDistance, 0.0f), 0.0f);
        updateSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, std::max(desc.maxStepHeight, 0.0f), 0.0f);
        updateSettings.mWalkStairsMinStepForward = 0.02f;
        updateSettings.mWalkStairsStepForwardTest = 0.18f;
    }

    ~Impl() {
        if (character) {
            character->SetListener(nullptr);
        }
    }
};

// Sphere-cast wheel collision tester that rejects vertical/steep faces (walls, crate sides,
// pylons, stair risers) and light dynamic props so hitting obstacles in front of a wheel never
// snaps suspension upward or fires a horizontal bounce impulse.
class SlopeFilteredWheelTester final : public JPH::VehicleCollisionTesterCastSphere {
public:
    SlopeFilteredWheelTester(JPH::ObjectLayer objectLayer, float radius, float maxSlopeRadians,
        float minDynamicSupportMass)
        : JPH::VehicleCollisionTesterCastSphere(objectLayer, radius, JPH::Vec3::sAxisY(), maxSlopeRadians),
          radius_(radius),
          cosMaxSlope_(std::cos(maxSlopeRadians)),
          maxDynamicInvMass_(minDynamicSupportMass > 0.0f ? (1.0f / minDynamicSupportMass) : 0.0f) {}

    bool Collide(JPH::PhysicsSystem& physicsSystem, const JPH::VehicleConstraint& vehicleConstraint,
        JPH::uint wheelIndex, JPH::RVec3Arg origin, JPH::Vec3Arg direction, const JPH::BodyID& vehicleBodyId,
        JPH::Body*& outBody, JPH::SubShapeID& outSubShapeId, JPH::RVec3& outContactPosition,
        JPH::Vec3& outContactNormal, float& outSuspensionLength) const override {
        const JPH::DefaultBroadPhaseLayerFilter defaultBpFilter =
            physicsSystem.GetDefaultBroadPhaseLayerFilter(mObjectLayer);
        const JPH::BroadPhaseLayerFilter& bpFilter = mBroadPhaseLayerFilter ? *mBroadPhaseLayerFilter : defaultBpFilter;

        const JPH::DefaultObjectLayerFilter defaultObjFilter = physicsSystem.GetDefaultLayerFilter(mObjectLayer);
        const JPH::ObjectLayerFilter& objFilter = mObjectLayerFilter ? *mObjectLayerFilter : defaultObjFilter;

        const JPH::IgnoreSingleBodyFilter defaultBodyFilter(vehicleBodyId);
        const JPH::BodyFilter& bodyFilter = mBodyFilter ? *mBodyFilter : defaultBodyFilter;

        JPH::SphereShape sphere(radius_);
        sphere.SetEmbedded();

        const JPH::WheelSettings* wheelSettings = vehicleConstraint.GetWheel(wheelIndex)->GetSettings();
        const float wheelRadius = wheelSettings->mRadius;
        const float castLength = std::max(0.01f, wheelSettings->mSuspensionMaxLength + wheelRadius - radius_);
        const JPH::RShapeCast shapeCast(&sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(origin),
            direction * castLength);

        JPH::ShapeCastSettings settings;
        settings.mUseShrunkenShapeAndConvexRadius = true;
        settings.mReturnDeepestPoint = true;

        class Collector final : public JPH::CastShapeCollector {
        public:
            Collector(JPH::PhysicsSystem& sys, const JPH::RShapeCast& cast, float cosMaxSlope, float maxDynInvMass)
                : sys_(sys), cast_(cast), cosMaxSlope_(cosMaxSlope), maxDynInvMass_(maxDynInvMass) {}

            void AddHit(const JPH::ShapeCastResult& result) override {
                const float earlyOut = result.GetEarlyOutFraction();
                if (earlyOut >= GetEarlyOutFraction()) {
                    return;
                }
                const JPH::BodyLockRead lock(sys_.GetBodyLockInterfaceNoLock(), result.mBodyID2);
                if (!lock.Succeeded()) {
                    return;
                }
                const JPH::Body& hitBody = lock.GetBody();
                if (hitBody.IsSensor() || hitBody.GetObjectLayer() == ObjectLayers::Ragdoll) {
                    return;
                }
                if (!hitBody.IsStatic()) {
                    if (result.mFraction <= 1e-4f) {
                        return;
                    }
                    const JPH::MotionProperties* mp = hitBody.GetMotionPropertiesUnchecked();
                    if (mp && mp->GetInverseMass() > maxDynInvMass_) {
                        return;
                    }
                }
                const float penLenSq = result.mPenetrationAxis.LengthSq();
                if (penLenSq <= 1e-10f) {
                    return;
                }
                const JPH::Vec3 normal = -result.mPenetrationAxis / std::sqrt(penLenSq);
                if (normal.GetY() <= cosMaxSlope_) {
                    return;
                }

                UpdateEarlyOutFraction(earlyOut);
                body = &hitBody;
                subShapeId = result.mSubShapeID2;
                contactPosition = cast_.mCenterOfMassStart.GetTranslation() + result.mContactPointOn2;
                contactNormal = normal;
                fraction = result.mFraction;
            }

            const JPH::Body* body = nullptr;
            JPH::SubShapeID subShapeId;
            JPH::RVec3 contactPosition = JPH::RVec3::sZero();
            JPH::Vec3 contactNormal = JPH::Vec3::sAxisY();
            float fraction = 1.0f;

        private:
            JPH::PhysicsSystem& sys_;
            const JPH::RShapeCast& cast_;
            float cosMaxSlope_;
            float maxDynInvMass_;
        };

        Collector collector(physicsSystem, shapeCast, cosMaxSlope_, maxDynamicInvMass_);
        physicsSystem.GetNarrowPhaseQueryNoLock().CastShape(shapeCast, settings,
            shapeCast.mCenterOfMassStart.GetTranslation(), collector, bpFilter, objFilter, bodyFilter);
        if (!collector.body) {
            return false;
        }

        outBody = const_cast<JPH::Body*>(collector.body);
        outSubShapeId = collector.subShapeId;
        outContactPosition = collector.contactPosition;
        outContactNormal = collector.contactNormal;
        outSuspensionLength = std::max(0.0f, castLength * collector.fraction + radius_ - wheelRadius);
        return true;
    }

private:
    float radius_;
    float cosMaxSlope_;
    float maxDynamicInvMass_;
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

    Impl(Physics::Impl& phys, const VehicleDesc& desc) : physics(phys) {
        const Vec3 chassisHalf{
            std::max(desc.chassisHalfExtents.x, 0.25f),
            std::max(desc.chassisHalfExtents.y, 0.15f),
            std::max(desc.chassisHalfExtents.z, 0.45f),
        };
        const Vec3 cabinHalf{
            std::max(desc.cabinHalfExtents.x, 0.20f),
            std::max(desc.cabinHalfExtents.y, 0.12f),
            std::max(desc.cabinHalfExtents.z, 0.25f),
        };
        const float chassisConvex = std::min({JPH::cDefaultConvexRadius,
            chassisHalf.x * 0.2f, chassisHalf.y * 0.2f, chassisHalf.z * 0.2f});
        const float cabinConvex = std::min({JPH::cDefaultConvexRadius,
            cabinHalf.x * 0.2f, cabinHalf.y * 0.2f, cabinHalf.z * 0.2f});

        JPH::Ref<JPH::StaticCompoundShapeSettings> compound = new JPH::StaticCompoundShapeSettings();
        compound->AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(),
            new JPH::BoxShapeSettings(ToJolt(chassisHalf), chassisConvex));
        compound->AddShape(ToJolt(desc.cabinOffset), JPH::Quat::sIdentity(),
            new JPH::BoxShapeSettings(ToJolt(cabinHalf), cabinConvex));

        const JPH::OffsetCenterOfMassShapeSettings comSettings(
            JPH::Vec3(0.0f, desc.centerOfMassOffsetY, 0.0f), compound.GetPtr());
        const JPH::ShapeSettings::ShapeResult shapeResult = comSettings.Create();
        if (shapeResult.HasError()) {
            throw std::runtime_error("Jolt vehicle shape creation failed: " + std::string(shapeResult.GetError()));
        }

        const Quat spawnRot = QuatNormalize(desc.rotation);
        JPH::BodyCreationSettings bodySettings(
            shapeResult.Get(),
            JPH::RVec3(desc.position.x, desc.position.y, desc.position.z),
            ToJolt(spawnRot),
            JPH::EMotionType::Dynamic,
            ObjectLayers::Moving);
        bodySettings.mFriction = 0.15f;
        bodySettings.mRestitution = 0.02f;
        bodySettings.mLinearDamping = 0.03f;
        bodySettings.mAngularDamping = 0.18f;
        bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        bodySettings.mMassPropertiesOverride.mMass = std::max(desc.mass, 150.0f);

        // Build all VehicleConstraint settings before creating/adding the body so any allocation
        // exception cannot leave an orphaned body inside PhysicsSystem.
        JPH::VehicleConstraintSettings vehicleSettings{};
        vehicleSettings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
        vehicleSettings.mForward = JPH::Vec3(0.0f, 0.0f, -1.0f); // Engine convention: local -Z is forward.
        vehicleSettings.mMaxPitchRollAngle = std::clamp(desc.maxPitchRollRadians, 0.25f, 3.14159f);

        const std::array<JPH::Vec3, WheelCount> mountPoints{{
            {-desc.wheelTrackHalf, desc.wheelMountY, -desc.wheelBaseHalf}, // Front-Left
            {+desc.wheelTrackHalf, desc.wheelMountY, -desc.wheelBaseHalf}, // Front-Right
            {-desc.wheelTrackHalf, desc.wheelMountY, +desc.wheelBaseHalf}, // Rear-Left
            {+desc.wheelTrackHalf, desc.wheelMountY, +desc.wheelBaseHalf}, // Rear-Right
        }};
        const float frontLat = std::max(desc.frontLateralGrip, 0.5f);
        const float rearLat = std::max(desc.rearLateralGrip, 0.5f);
        const JPH::Vec3 actualCom = shapeResult.Get()->GetCenterOfMass();
        for (std::size_t i = 0; i < WheelCount; ++i) {
            const bool isFront = i < 2;
            JPH::Ref<JPH::WheelSettingsWV> w = new JPH::WheelSettingsWV();
            w->mPosition = mountPoints[i];
            // Apply tire forces at the exact vertical height of the shape's true COM so lateral grip & drifts
            // produce zero tipping torque (no wheel-lift/two-wheeling), while vertical bumps still work physically.
            w->mEnableSuspensionForcePoint = true;
            w->mSuspensionForcePoint = JPH::Vec3(mountPoints[i].GetX(), actualCom.GetY(), mountPoints[i].GetZ());
            w->mSuspensionDirection = JPH::Vec3(0.0f, -1.0f, 0.0f);
            w->mSteeringAxis = JPH::Vec3(0.0f, 1.0f, 0.0f);
            w->mWheelUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
            w->mWheelForward = JPH::Vec3(0.0f, 0.0f, -1.0f);
            w->mRadius = std::max(desc.wheelRadius, 0.15f);
            w->mWidth = std::max(desc.wheelWidth, 0.10f);
            w->mSuspensionMinLength = std::max(desc.suspensionMinLength, 0.05f);
            w->mSuspensionMaxLength = std::max(desc.suspensionMaxLength, w->mSuspensionMinLength + 0.05f);
            w->mSuspensionPreloadLength = 0.0f;
            w->mSuspensionSpring = JPH::SpringSettings(
                JPH::ESpringMode::FrequencyAndDamping, desc.suspensionFrequency, desc.suspensionDamping);
            w->mInertia = 1.5f;
            w->mAngularDamping = 0.18f;
            w->mMaxSteerAngle = isFront ? desc.maxSteerAngleRadians : 0.0f;
            w->mMaxBrakeTorque = isFront ? desc.frontBrakeTorque : desc.rearBrakeTorque;
            w->mMaxHandBrakeTorque = isFront ? 0.0f : desc.handBrakeTorque;

            // High longitudinal traction peak exceeds 1st-gear per-wheel torque so AWD launches
            // hook up immediately with brisk acceleration and no runaway burnout wheelspin.
            w->mLongitudinalFriction.Clear();
            w->mLongitudinalFriction.Reserve(3);
            w->mLongitudinalFriction.AddPoint(0.0f, 0.0f);
            w->mLongitudinalFriction.AddPoint(0.05f, 2.45f);
            w->mLongitudinalFriction.AddPoint(0.25f, 2.25f);

            const float latPeak = isFront ? frontLat : rearLat;
            w->mLateralFriction.Clear();
            w->mLateralFriction.Reserve(4);
            w->mLateralFriction.AddPoint(0.0f, 0.0f);
            w->mLateralFriction.AddPoint(3.0f, latPeak);
            w->mLateralFriction.AddPoint(14.0f, latPeak * 0.94f);
            w->mLateralFriction.AddPoint(35.0f, latPeak * 0.85f);
            vehicleSettings.mWheels.push_back(w.GetPtr());
        }

        auto* ctrlSettings = new JPH::WheeledVehicleControllerSettings();
        ctrlSettings->mEngine.mMaxTorque = std::max(desc.maxEngineTorque, 100.0f);
        ctrlSettings->mEngine.mMinRPM = 1000.0f;
        ctrlSettings->mEngine.mMaxRPM = 6800.0f;
        ctrlSettings->mEngine.mInertia = 0.42f;
        ctrlSettings->mEngine.mAngularDamping = 0.25f;

        ctrlSettings->mTransmission.mMode = JPH::ETransmissionMode::Auto;
        ctrlSettings->mTransmission.mGearRatios = {3.15f, 2.08f, 1.46f, 1.08f, 0.82f};
        ctrlSettings->mTransmission.mReverseGearRatios = {-3.15f};
        ctrlSettings->mTransmission.mSwitchTime = 0.06f;
        ctrlSettings->mTransmission.mClutchReleaseTime = 0.05f;
        ctrlSettings->mTransmission.mSwitchLatency = 0.16f;
        ctrlSettings->mTransmission.mShiftUpRPM = 5200.0f;
        ctrlSettings->mTransmission.mShiftDownRPM = 2200.0f;
        ctrlSettings->mTransmission.mClutchStrength = 14.0f;

        // Balanced AWD (45/55) distributes launch torque across all 4 wheels for brisk grip launches.
        ctrlSettings->mDifferentials.resize(2);
        ctrlSettings->mDifferentials[0].mLeftWheel = 0;
        ctrlSettings->mDifferentials[0].mRightWheel = 1;
        ctrlSettings->mDifferentials[0].mDifferentialRatio = 3.65f;
        ctrlSettings->mDifferentials[0].mEngineTorqueRatio = 0.45f;
        ctrlSettings->mDifferentials[0].mLimitedSlipRatio = 1.4f;

        ctrlSettings->mDifferentials[1].mLeftWheel = 2;
        ctrlSettings->mDifferentials[1].mRightWheel = 3;
        ctrlSettings->mDifferentials[1].mDifferentialRatio = 3.65f;
        ctrlSettings->mDifferentials[1].mEngineTorqueRatio = 0.55f;
        ctrlSettings->mDifferentials[1].mLimitedSlipRatio = 1.4f;
        vehicleSettings.mController = ctrlSettings;

        if (desc.antiRollStiffness > 0.0f) {
            vehicleSettings.mAntiRollBars.resize(2);
            vehicleSettings.mAntiRollBars[0] = JPH::VehicleAntiRollBar(0, 1, desc.antiRollStiffness);
            vehicleSettings.mAntiRollBars[1] = JPH::VehicleAntiRollBar(2, 3, desc.antiRollStiffness);
        }

        JPH::BodyInterface& bodyInterface = physics.physicsSystem.GetBodyInterface();
        body = bodyInterface.CreateBody(bodySettings);
        if (!body) {
            throw std::runtime_error("Jolt vehicle body capacity exceeded");
        }
        bodyInterface.AddBody(body->GetID(), JPH::EActivation::Activate);

        const float wheelRadius = std::max(desc.wheelRadius, 0.15f);
        const float wheelCastRadius = std::min(std::max(desc.wheelWidth, 0.10f) * 0.60f, wheelRadius * 0.45f);
        constraint = new JPH::VehicleConstraint(*body, vehicleSettings);
        constraint->SetVehicleCollisionTester(new SlopeFilteredWheelTester(
            ObjectLayers::Moving, wheelCastRadius, JPH::DegreesToRadians(58.0f), 250.0f));
        controller = static_cast<JPH::WheeledVehicleController*>(constraint->GetController());

        // Dynamic tire grip combine: pulling handbrake breaks rear lateral grip for smooth arcade drifts.
        JPH::WheeledVehicleController* wvController = controller;
        constraint->SetCombineFriction(
            [wvController](JPH::uint wheelIndex, float& ioLongitudinalFriction, float& ioLateralFriction,
                const JPH::Body& body2, const JPH::SubShapeID&) {
                const float bodyFriction = body2.GetFriction();
                ioLongitudinalFriction = std::sqrt(ioLongitudinalFriction * bodyFriction);
                ioLateralFriction = std::sqrt(ioLateralFriction * bodyFriction);

                if (wheelIndex < 2u && std::abs(wvController->GetRightInput()) > 0.05f &&
                    std::abs(wvController->GetForwardInput()) > 0.05f) {
                    // Reduce front-tire sideways scrub drag when accelerating through a turn
                    // (arcadeYawRate + arcadeGripAlign handle crisp cornering without snowplow braking).
                    ioLateralFriction *= 0.42f;
                }

                if (wheelIndex >= 2u && wvController->GetHandBrakeInput() > 0.1f) {
                    ioLateralFriction *= 0.20f;
                    // While drifting (throttle or steering + handbrake), reduce rear braking drag so the car slides.
                    if (std::abs(wvController->GetForwardInput()) > 0.1f || std::abs(wvController->GetRightInput()) > 0.1f) {
                        ioLongitudinalFriction *= 0.28f;
                    }
                }
            });

        const float airGravity = std::max(desc.airborneGravityFactor, 1.0f);
        const float fallGravity = std::max(desc.fallingGravityFactor, airGravity);
        const float arcadeYawRate = std::max(desc.arcadeYawRate, 0.0f);
        const float arcadeGripAlign = std::max(desc.arcadeGripAlignRate, 0.0f);
        constraint->SetPostStepCallback(
            [airGravity, fallGravity, arcadeYawRate, arcadeGripAlign, wheelRadius](JPH::VehicleConstraint& vc,
                const JPH::PhysicsStepListenerContext& ctx) {
                JPH::Body* vehBody = vc.GetVehicleBody();
                if (!vehBody || !vehBody->IsActive()) {
                    return;
                }
                const float dt = ctx.mDeltaTime;
                if (dt <= 0.0f) {
                    return;
                }

                JPH::MotionProperties* mp = vehBody->GetMotionProperties();
                const auto& wheels = vc.GetWheels();
                int groundedWheels = 0;
                int frontGrounded = 0;
                int rearGrounded = 0;
                int leftGrounded = 0;
                int rightGrounded = 0;
                float avgNormalY = 0.0f;
                for (std::size_t i = 0; i < wheels.size(); ++i) {
                    if (wheels[i]->HasContact()) {
                        ++groundedWheels;
                        avgNormalY += wheels[i]->GetContactNormal().GetY();
                        if (i < 2u) {
                            ++frontGrounded;
                        } else {
                            ++rearGrounded;
                        }
                        if ((i % 2u) == 0u) {
                            ++leftGrounded;
                        } else {
                            ++rightGrounded;
                        }
                    }
                }
                if (groundedWheels > 0) {
                    avgNormalY /= static_cast<float>(groundedWheels);
                }

                const JPH::Quat rot = vehBody->GetRotation();
                const JPH::Vec3 localRight = rot * JPH::Vec3(1.0f, 0.0f, 0.0f);
                const JPH::Vec3 localUp = rot * JPH::Vec3(0.0f, 1.0f, 0.0f);
                const JPH::Vec3 localFwd = rot * JPH::Vec3(0.0f, 0.0f, -1.0f);

                // 1. Snappy airborne gravity ONLY when all 4 wheels leave the ground (prevents rear lip kick-up!).
                JPH::Vec3 vel = vehBody->GetLinearVelocity();
                float gravityFactor = 1.0f;
                if (groundedWheels == 0) {
                    gravityFactor = (vel.GetY() < 0.0f) ? fallGravity : airGravity;
                }
                mp->SetGravityFactor(gravityFactor);

                // 2. High-speed ramp-exit rear-kick-up suppression & natural slow-drop pitch behavior.
                JPH::Vec3 angVel = vehBody->GetAngularVelocity();
                const float horizSpeedRaw = std::sqrt(vel.GetX() * vel.GetX() + vel.GetZ() * vel.GetZ());
                if (frontGrounded == 0 && rearGrounded > 0) {
                    // Only suppress sudden rear-spring lip kick-up during fast upward ramp launches;
                    // when slowly rolling off a ledge/ramp, let gravity naturally pitch the nose downward.
                    if (horizSpeedRaw > 9.5f && vel.GetY() > 0.6f) {
                        const float pitchRate = angVel.Dot(localRight);
                        if (pitchRate < -0.65f) {
                            const float excess = pitchRate + 0.65f;
                            const float dampedExcess = excess * std::exp(-16.0f * dt);
                            angVel += localRight * (dampedExcess - excess);
                            vehBody->SetAngularVelocity(angVel);
                        }
                    }
                } else if (groundedWheels == 0) {
                    // In full flight: damp only extreme tumbling (> 1.8 rad/s) and gently recover only severe
                    // tilt (> ~35 deg) so natural nose-down drops off ledges are preserved.
                    const float pitchRate = angVel.Dot(localRight);
                    const float rollRate = angVel.Dot(localFwd);
                    constexpr float kMaxFreeSpin = 1.8f;
                    if (std::abs(pitchRate) > kMaxFreeSpin) {
                        const float excess = pitchRate - std::copysign(kMaxFreeSpin, pitchRate);
                        angVel += localRight * (excess * (std::exp(-5.0f * dt) - 1.0f));
                    }
                    if (std::abs(rollRate) > kMaxFreeSpin) {
                        const float excess = rollRate - std::copysign(kMaxFreeSpin, rollRate);
                        angVel += localFwd * (excess * (std::exp(-5.0f * dt) - 1.0f));
                    }
                    if (localUp.GetY() < 0.82f) {
                        const JPH::Vec3 tiltAxis = localUp.Cross(JPH::Vec3::sAxisY());
                        angVel += tiltAxis * (2.0f * dt);
                    }
                    vehBody->SetAngularVelocity(angVel);
                    return;
                }

                // 3. Prevent hanging/perching on 2 wheels along a ramp edge when one whole side is in thin air
                //    (only when genuinely tilted > ~16 deg at low speed, so flat speed bumps are unaffected).
                const bool oneSideAirborne = (leftGrounded > 0) != (rightGrounded > 0);
                if (oneSideAirborne && horizSpeedRaw < 4.5f && localUp.GetY() < 0.96f) {
                    JPH::Vec3 sideHoriz = localRight;
                    sideHoriz.SetY(0.0f);
                    const float sideLenSq = sideHoriz.LengthSq();
                    if (sideLenSq > 1e-6f) {
                        sideHoriz /= std::sqrt(sideLenSq);
                        const float toAirSign = (rightGrounded == 0) ? 1.0f : -1.0f;
                        vel += sideHoriz * (toAirSign * 4.5f * dt);
                        vel.SetY(vel.GetY() - 5.0f * dt);
                        vehBody->SetLinearVelocity(vel);
                    }
                }

                if (groundedWheels < 2) {
                    return;
                }

                // 4. Strictly orthonormal XZ basis (fwdAxis perp rightAxis even when pitched + rolled on a ramp!).
                JPH::Vec3 fwdAxis = localFwd;
                fwdAxis.SetY(0.0f);
                const float fwdLenSq = fwdAxis.LengthSq();
                if (fwdLenSq <= 1e-6f) {
                    return;
                }
                fwdAxis /= std::sqrt(fwdLenSq);
                const JPH::Vec3 rightAxis(-fwdAxis.GetZ(), 0.0f, fwdAxis.GetX());

                const auto* wvCtrl = static_cast<const JPH::WheeledVehicleController*>(vc.GetController());
                const float fwdIn = wvCtrl->GetForwardInput();
                const float rightIn = wvCtrl->GetRightInput();
                const float brakeIn = wvCtrl->GetBrakeInput();
                const float handBrakeIn = wvCtrl->GetHandBrakeInput();
                const bool handbraking = handBrakeIn > 0.1f;

                float fwdVel = vel.Dot(fwdAxis);
                float latVel = vel.Dot(rightAxis);
                const float horizSpeed = std::sqrt(fwdVel * fwdVel + latVel * latVel);
                const bool stablySupported = (groundedWheels >= 3) && (avgNormalY > 0.90f) && (localUp.GetY() > 0.92f);

                // 5. Clean low-speed full stop ONLY when stably supported on flat ground (never freeze perched on a ramp!).
                const bool noThrottle = std::abs(fwdIn) < 0.05f;
                const bool braking = brakeIn > 0.1f || (handbraking && noThrottle);
                const float stopThreshold = braking ? 0.85f : 0.42f;
                if (stablySupported && noThrottle && horizSpeed < stopThreshold) {
                    vel.SetX(0.0f);
                    vel.SetZ(0.0f);
                    vehBody->SetLinearVelocity(vel);
                    angVel.SetY(0.0f);
                    vehBody->SetAngularVelocity(angVel);
                    for (JPH::Wheel* wheel : wheels) {
                        wheel->SetAngularVelocity(0.0f);
                    }
                    return;
                }

                // Smooth coasting / braking deceleration on flat ground (never fight gravity pulling car off a ramp edge).
                const bool activeDriftSlide = handbraking && std::abs(rightIn) > 0.1f && horizSpeed > 4.5f;
                if (stablySupported && noThrottle && horizSpeed > 1e-3f) {
                    const float decel = activeDriftSlide ? 4.2f : (braking ? 12.5f : 3.2f);
                    const float newSpeed = std::max(0.0f, horizSpeed - decel * dt);
                    const float scale = newSpeed / horizSpeed;
                    fwdVel *= scale;
                    latVel *= scale;
                }

                // 6. Bounded arcade yaw assist (keyed on |fwdVel| with deadzone so wall collisions never chatter).
                if (arcadeYawRate > 0.0f && !oneSideAirborne) {
                    const float absFwd = std::abs(fwdVel);
                    const float moveRatio = std::clamp((absFwd - 0.25f) / 2.8f, 0.0f, 1.0f);
                    const float highSpeedTaper = 1.0f - 0.36f * std::clamp((horizSpeed - 12.0f) / 24.0f, 0.0f, 1.0f);
                    const float dirSign = (fwdVel >= 0.0f) ? 1.0f : -1.0f;
                    const float driftYawBoost = (handbraking && horizSpeed > 4.0f) ? 1.45f : 1.0f;
                    const float targetYaw = -rightIn * dirSign * arcadeYawRate * driftYawBoost * moveRatio * highSpeedTaper;

                    const bool steeringActive = std::abs(rightIn) > 0.03f && moveRatio > 0.01f;
                    const float yawResponse = steeringActive ? 7.5f : 6.0f;
                    const float desiredDelta = (targetYaw - angVel.GetY()) * (1.0f - std::exp(-yawResponse * dt));
                    const float maxDelta = (steeringActive ? 14.0f : 9.0f) * dt;
                    angVel.SetY(angVel.GetY() + std::clamp(desiredDelta, -maxDelta, maxDelta));
                    vehBody->SetAngularVelocity(angVel);
                }

                // 7. Energy-safe velocity alignment ONLY when stably supported (so 2-wheel ramp perches slide off freely).
                const float alignRate = handbraking ? 0.55f : arcadeGripAlign;
                if (stablySupported && alignRate > 0.0f && horizSpeed > 0.35f) {
                    const float prevSpeed = std::sqrt(fwdVel * fwdVel + latVel * latVel);
                    const float newLat = latVel * std::exp(-alignRate * dt);
                    if (!handbraking && std::abs(fwdIn) > 0.1f && std::abs(rightIn) > 0.05f && std::abs(fwdVel) > 0.25f) {
                        const float shedSq = std::max(0.0f, prevSpeed * prevSpeed - (fwdVel * fwdVel + newLat * newLat));
                        const float nextFwdSq = std::min(prevSpeed * prevSpeed - newLat * newLat,
                            fwdVel * fwdVel + shedSq * 0.85f);
                        fwdVel = (fwdVel >= 0.0f ? 1.0f : -1.0f) * std::sqrt(std::max(0.0f, nextFwdSq));
                    }
                    latVel = newLat;

                    const float postSpeed = std::sqrt(fwdVel * fwdVel + latVel * latVel);
                    if (postSpeed > prevSpeed && postSpeed > 1e-5f) {
                        const float clampScale = prevSpeed / postSpeed;
                        fwdVel *= clampScale;
                        latVel *= clampScale;
                    }
                }

                const JPH::Vec3 newHoriz = fwdAxis * fwdVel + rightAxis * latVel;
                const JPH::Vec3 finalVel(newHoriz.GetX(), vel.GetY(), newHoriz.GetZ());
                vehBody->SetLinearVelocity(finalVel);

                // 8. Non-intrusive runaway wheelspin ceiling: only caps extreme burnout spin
                //    (>14 rad/s above chassis speed, e.g. pushing into a wall) so normal launch
                //    and cornering acceleration keep full engine RPM and torque.
                const float chassisOmega = fwdVel / wheelRadius;
                constexpr float kRunawaySlipOmega = 14.0f;
                for (std::size_t i = 0; i < wheels.size(); ++i) {
                    JPH::Wheel* wheel = wheels[i];
                    if (!wheel->HasContact() || (handbraking && i >= 2u)) {
                        continue;
                    }
                    const float omega = wheel->GetAngularVelocity();
                    const float clampedOmega = std::clamp(omega,
                        chassisOmega - kRunawaySlipOmega, chassisOmega + kRunawaySlipOmega);
                    if (clampedOmega != omega) {
                        wheel->SetAngularVelocity(clampedOmega);
                    }
                }
            });

        physics.physicsSystem.AddConstraint(constraint.GetPtr());
        physics.physicsSystem.AddStepListener(constraint.GetPtr());
        {
            std::lock_guard<std::mutex> lock(physics.collisionMutex);
            physics.vehicles.push_back(this);
        }

        CapturePose();
        SnapshotPose();
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(physics.collisionMutex);
            auto& vec = physics.vehicles;
            vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
        }

        if (constraint) {
            physics.physicsSystem.RemoveStepListener(constraint.GetPtr());
            physics.physicsSystem.RemoveConstraint(constraint.GetPtr());
            constraint = nullptr;
            controller = nullptr;
        }
        if (body) {
            JPH::BodyInterface& bodyInterface = physics.physicsSystem.GetBodyInterface();
            const JPH::BodyID id = body->GetID();
            if (bodyInterface.IsAdded(id)) {
                bodyInterface.RemoveBody(id);
            }
            bodyInterface.DestroyBody(id);
            body = nullptr;
        }
    }

    void SnapshotPose() noexcept {
        prevChassis = currChassis;
        prevWheels = currWheels;
    }

    void CapturePose() noexcept {
        if (!body || !constraint) {
            return;
        }
        const JPH::RMat44 worldMat = body->GetWorldTransform();
        currChassis = Transform3D{
            .position = FromJolt(worldMat.GetTranslation()),
            .rotation = QuatNormalize(FromJolt(worldMat.GetQuaternion())),
            .scale = {1.0f, 1.0f, 1.0f},
        };

        for (std::size_t i = 0; i < WheelCount; ++i) {
            const bool isLeft = (i % 2u) == 0u;
            const JPH::Vec3 wheelRight = isLeft ? JPH::Vec3(0.0f, -1.0f, 0.0f) : JPH::Vec3(0.0f, 1.0f, 0.0f);
            const JPH::Vec3 wheelUp(1.0f, 0.0f, 0.0f);
            const JPH::RMat44 wheelMat = constraint->GetWheelWorldTransform(
                static_cast<JPH::uint>(i), wheelRight, wheelUp);
            currWheels[i] = Transform3D{
                .position = FromJolt(wheelMat.GetTranslation()),
                .rotation = QuatNormalize(FromJolt(wheelMat.GetQuaternion())),
                .scale = {1.0f, 1.0f, 1.0f},
            };
        }
    }
};

void Physics::Impl::VehicleContactListener::OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) {
    const bool isRagdoll1 = inBody1.GetObjectLayer() == ObjectLayers::Ragdoll;
    const bool isRagdoll2 = inBody2.GetObjectLayer() == ObjectLayers::Ragdoll;
    if (isRagdoll1 || isRagdoll2) {
        // Heavy vehicles plow through ragdoll corpses without deflecting or playing metallic crash impacts.
        if (isRagdoll1 && inBody2.GetMotionType() == JPH::EMotionType::Dynamic) {
            if (const JPH::MotionProperties* mp = inBody2.GetMotionPropertiesUnchecked();
                mp && mp->GetInverseMass() < 0.005f) {
                ioSettings.mInvMassScale2 = 0.0f;
                ioSettings.mInvInertiaScale2 = 0.0f;
            }
        }
        if (isRagdoll2 && inBody1.GetMotionType() == JPH::EMotionType::Dynamic) {
            if (const JPH::MotionProperties* mp = inBody1.GetMotionPropertiesUnchecked();
                mp && mp->GetInverseMass() < 0.005f) {
                ioSettings.mInvMassScale1 = 0.0f;
                ioSettings.mInvInertiaScale1 = 0.0f;
            }
        }
        return;
    }

    const JPH::BodyID id1 = inBody1.GetID();
    const JPH::BodyID id2 = inBody2.GetID();
    const JPH::Vec3 relVel = inBody1.GetLinearVelocity() - inBody2.GetLinearVelocity();
    const float normalSpeed = std::abs(relVel.Dot(inManifold.mWorldSpaceNormal));
    const float impactSpeed = std::max(normalSpeed, relVel.Length() * 0.35f);
    if (impactSpeed < 1.5f) {
        return;
    }

    const Vec3 contactPt = !inManifold.mRelativeContactPointsOn1.empty()
        ? FromJolt(inManifold.GetWorldSpaceContactPointOn1(0))
        : FromJolt(inManifold.mBaseOffset);

    std::lock_guard<std::mutex> lock(physics_.collisionMutex);
    for (PhysicsVehicle::Impl* v : physics_.vehicles) {
        if (!v || !v->body) {
            continue;
        }
        const JPH::BodyID vid = v->body->GetID();
        if (vid != id1 && vid != id2) {
            continue;
        }
        if (!v->hasPendingCollision || impactSpeed > v->pendingCollision.impactSpeed) {
            v->pendingCollision = {impactSpeed, contactPt};
            v->hasPendingCollision = true;
        }
    }
}

PhysicsCharacter::PhysicsCharacter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

PhysicsCharacter::~PhysicsCharacter() = default;

CharacterPhysicsState PhysicsCharacter::State() const noexcept {
    const JPH::CharacterVirtual& c = *impl_->character;
    return {
        .position = FromJolt(c.GetPosition()),
        .velocity = FromJolt(c.GetLinearVelocity()),
        .groundState = FromJoltGroundState(c.GetGroundState()),
        .groundVelocity = FromJolt(c.GetGroundVelocity()),
        .groundNormal = FromJolt(c.GetGroundNormal()),
        .crouched = impl_->crouched,
    };
}

Vec3 PhysicsCharacter::InterpolatedPosition(float alpha) const noexcept {
    return LerpVec3(impl_->prevPosition, impl_->currPosition, std::clamp(alpha, 0.0f, 1.0f));
}

Vec3 PhysicsCharacter::CancelVelocityTowardsSteepSlopes(Vec3 desiredVelocity) const noexcept {
    return FromJolt(impl_->character->CancelVelocityTowardsSteepSlopes(ToJolt(desiredVelocity)));
}

void PhysicsCharacter::Update(Vec3 desiredVelocity, float deltaTime) {
    if (deltaTime <= 0.0f) {
        return;
    }
    impl_->prevPosition = impl_->currPosition;
    impl_->character->SetLinearVelocity(ToJolt(desiredVelocity));
    const JPH::DefaultBroadPhaseLayerFilter bpFilter =
        impl_->physics.physicsSystem.GetDefaultBroadPhaseLayerFilter(ObjectLayers::Moving);
    const CharacterObjectLayerFilter objFilter{};
    const JPH::BodyFilter bodyFilter{};
    const JPH::ShapeFilter shapeFilter{};

    impl_->character->ExtendedUpdate(
        deltaTime,
        impl_->physics.physicsSystem.GetGravity(),
        impl_->updateSettings,
        bpFilter,
        objFilter,
        bodyFilter,
        shapeFilter,
        impl_->physics.tempAllocator);
    impl_->currPosition = FromJolt(impl_->character->GetPosition());
}

bool PhysicsCharacter::SetCrouched(bool crouched) {
    if (impl_->crouched == crouched) {
        return true;
    }
    const JPH::Shape* targetShape = crouched ? impl_->crouchShape.GetPtr() : impl_->standingShape.GetPtr();
    const JPH::DefaultBroadPhaseLayerFilter bpFilter =
        impl_->physics.physicsSystem.GetDefaultBroadPhaseLayerFilter(ObjectLayers::Moving);
    const CharacterObjectLayerFilter objFilter{};
    const JPH::BodyFilter bodyFilter{};
    const JPH::ShapeFilter shapeFilter{};

    // Standing up verifies overhead headroom; crouching always fits inside standing volume.
    const float maxPenetration = crouched ? 0.05f : (1.5f * impl_->physics.physicsSystem.GetPhysicsSettings().mPenetrationSlop);
    if (impl_->character->SetShape(targetShape, maxPenetration, bpFilter, objFilter, bodyFilter, shapeFilter,
        impl_->physics.tempAllocator)) {
        impl_->crouched = crouched;
        return true;
    }
    return false;
}

void PhysicsCharacter::Teleport(Vec3 feetPosition) {
    impl_->character->SetPosition(JPH::RVec3(feetPosition.x, feetPosition.y, feetPosition.z));
    impl_->character->SetLinearVelocity(JPH::Vec3::sZero());
    impl_->prevPosition = feetPosition;
    impl_->currPosition = feetPosition;
    const JPH::DefaultBroadPhaseLayerFilter bpFilter =
        impl_->physics.physicsSystem.GetDefaultBroadPhaseLayerFilter(ObjectLayers::Moving);
    const CharacterObjectLayerFilter objFilter{};
    const JPH::BodyFilter bodyFilter{};
    const JPH::ShapeFilter shapeFilter{};
    impl_->character->RefreshContacts(bpFilter, objFilter, bodyFilter, shapeFilter, impl_->physics.tempAllocator);
}

Physics::Physics(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Physics::~Physics() = default;

std::unique_ptr<Physics> Physics::Create(const PhysicsSettings& settings) {
    return std::unique_ptr<Physics>(new Physics(std::make_unique<Impl>(settings)));
}

BodyId Physics::AddBox(const Transform3D& transform, const BoxColliderDesc& desc) {
    const Vec3 halfExtents{
        std::max(desc.halfExtents.x, 0.02f),
        std::max(desc.halfExtents.y, 0.02f),
        std::max(desc.halfExtents.z, 0.02f),
    };

    const float convexRadius = std::min({JPH::cDefaultConvexRadius, halfExtents.x * 0.25f,
        halfExtents.y * 0.25f, halfExtents.z * 0.25f});
    const JPH::ShapeSettings::ShapeResult shapeResult =
        JPH::BoxShapeSettings(ToJolt(halfExtents), convexRadius).Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt BoxShape creation failed: " + std::string(shapeResult.GetError()));
    }

    const BodyId id = AddShapeBody(impl_->physicsSystem, transform, shapeResult.Get(), RigidBodyCommonDesc{
        .offset = desc.offset,
        .motionType = desc.motionType,
        .friction = desc.friction,
        .restitution = desc.restitution,
        .linearDamping = desc.linearDamping,
        .angularDamping = desc.angularDamping,
        .mass = desc.mass,
        .linearVelocity = desc.linearVelocity,
        .angularVelocity = desc.angularVelocity,
        .layer = desc.layer,
    });
    if (desc.motionType == MotionType::Dynamic) {
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + desc.offset,
            QuatNormalize(transform.rotation), false);
    }
    return id;
}

BodyId Physics::AddSphere(const Transform3D& transform, const SphereColliderDesc& desc) {
    const float radius = std::max(desc.radius, 0.05f);
    const JPH::ShapeSettings::ShapeResult shapeResult = JPH::SphereShapeSettings(radius).Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt SphereShape creation failed: " + std::string(shapeResult.GetError()));
    }

    const BodyId id = AddShapeBody(impl_->physicsSystem, transform, shapeResult.Get(), RigidBodyCommonDesc{
        .offset = desc.offset,
        .motionType = desc.motionType,
        .friction = desc.friction,
        .restitution = desc.restitution,
        .linearDamping = desc.linearDamping,
        .angularDamping = desc.angularDamping,
        .mass = desc.mass,
        .linearVelocity = desc.linearVelocity,
        .angularVelocity = desc.angularVelocity,
        .layer = desc.layer,
    });
    if (desc.motionType == MotionType::Dynamic) {
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + desc.offset,
            QuatNormalize(transform.rotation), true);
    }
    return id;
}

BodyId Physics::AddBox(Object3D& object, const BoxColliderDesc& desc) {
    const BodyId id = AddBox(object.transform, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

BodyId Physics::AddSphere(Object3D& object, const SphereColliderDesc& desc) {
    const BodyId id = AddSphere(object.transform, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

BodyId Physics::AddHeightField(const HeightFieldColliderDesc& desc) {
    if (desc.sampleCount < 4u ||
        desc.samples.size() < static_cast<std::size_t>(desc.sampleCount) * desc.sampleCount) {
        throw std::invalid_argument("HeightFieldColliderDesc requires at least sampleCount * sampleCount samples (N >= 4)");
    }

    JPH::HeightFieldShapeSettings settings(
        desc.samples.data(), ToJolt(desc.offset), ToJolt(desc.scale), desc.sampleCount);
    settings.mBlockSize = 2;
    settings.mBitsPerSample = 16;

    const JPH::ShapeSettings::ShapeResult shapeResult = settings.Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt HeightFieldShape creation failed: " + std::string(shapeResult.GetError()));
    }

    JPH::BodyCreationSettings bodySettings(
        shapeResult.Get(),
        JPH::RVec3::sZero(),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Static,
        ObjectLayers::NonMoving);
    bodySettings.mFriction = desc.friction;
    bodySettings.mRestitution = desc.restitution;

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    const JPH::BodyID joltId = bodyInterface.CreateAndAddBody(bodySettings, JPH::EActivation::DontActivate);
    if (joltId.IsInvalid()) {
        throw std::runtime_error("Jolt heightfield physics body capacity exceeded");
    }
    return BodyId{joltId.GetIndexAndSequenceNumber()};
}

void Physics::RemoveBody(BodyId id) {
    if (!id.IsValid()) {
        return;
    }
    const JPH::BodyID joltId(id.value);
    impl_->UntrackDynamicBody(joltId);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    if (bodyInterface.IsAdded(joltId)) {
        bodyInterface.RemoveBody(joltId);
    }
    bodyInterface.DestroyBody(joltId);
}

void Physics::RemoveBody(Object3D& object) {
    if (const RigidBody* rb = object.GetExtension<RigidBody>()) {
        RemoveBody(rb->bodyId);
        object.RemoveExtension<RigidBody>();
    }
}

void Physics::SetBodyTransform(BodyId id, Vec3 position, Quat rotation, Vec3 linearVelocity, Vec3 angularVelocity) {
    if (!id.IsValid()) {
        return;
    }
    const JPH::BodyID joltId(id.value);
    const Quat normRot = QuatNormalize(rotation);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    bodyInterface.SetPositionAndRotation(joltId, JPH::RVec3(position.x, position.y, position.z),
        ToJolt(normRot), JPH::EActivation::Activate);
    bodyInterface.SetLinearAndAngularVelocity(joltId, ToJolt(linearVelocity), ToJolt(angularVelocity));

    const std::uint32_t bodyIdx = joltId.GetIndex();
    if (bodyIdx < impl_->bodyIndexToSnapshot.size()) {
        const std::uint32_t slot = impl_->bodyIndexToSnapshot[bodyIdx];
        if (slot != InvalidSnapshot) {
            auto& snap = impl_->dynamicBodies[slot];
            snap.prevPos = snap.currPos = position;
            snap.prevRot = snap.currRot = normRot;
        }
    }
}

void Physics::AddImpulse(BodyId id, Vec3 impulse) {
    if (!id.IsValid()) {
        return;
    }
    impl_->physicsSystem.GetBodyInterface().AddImpulse(JPH::BodyID(id.value), ToJolt(impulse));
}

void Physics::AddImpulseAtPoint(BodyId id, Vec3 impulse, Vec3 worldPoint) {
    if (!id.IsValid()) {
        return;
    }
    impl_->physicsSystem.GetBodyInterface().AddImpulse(
        JPH::BodyID(id.value), ToJolt(impulse), JPH::RVec3(worldPoint.x, worldPoint.y, worldPoint.z));
}

std::optional<RaycastHit> Physics::Raycast(Vec3 origin, Vec3 direction, float maxDistance,
    BodyId ignoreBody, bool hitSensors) const noexcept {
    if (maxDistance <= 0.0f || LengthSq(direction) <= 1e-12f) {
        return std::nullopt;
    }
    const Vec3 dir = Normalize(direction);
    const JPH::RRayCast ray(
        JPH::RVec3(origin.x, origin.y, origin.z),
        ToJolt(dir * maxDistance));
    JPH::RayCastResult hit{};
    const auto& narrowPhase = impl_->physicsSystem.GetNarrowPhaseQuery();
    const JPH::BroadPhaseLayerFilter bpFilter{};
    const DefaultRaycastObjectLayerFilter defaultFilter{};
    const ExcludeSensorObjectLayerFilter noSensorFilter{};
    const JPH::ObjectLayerFilter& objFilter = hitSensors
        ? static_cast<const JPH::ObjectLayerFilter&>(defaultFilter)
        : static_cast<const JPH::ObjectLayerFilter&>(noSensorFilter);
    bool hasHit = false;
    if (ignoreBody.IsValid()) {
        const JPH::IgnoreSingleBodyFilter bodyFilter(JPH::BodyID(ignoreBody.value));
        hasHit = narrowPhase.CastRay(ray, hit, bpFilter, objFilter, bodyFilter);
    } else {
        hasHit = narrowPhase.CastRay(ray, hit, bpFilter, objFilter);
    }
    if (!hasHit) {
        return std::nullopt;
    }

    const JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
    Vec3 hitNormal{0.0f, 1.0f, 0.0f};
    MotionType motionType = MotionType::Static;
    {
        const JPH::BodyLockRead lock(impl_->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body = lock.GetBody();
            hitNormal = FromJolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos));
            motionType = FromJoltMotionType(body.GetMotionType());
        }
    }

    return RaycastHit{
        .bodyId = BodyId{hit.mBodyID.GetIndexAndSequenceNumber()},
        .position = FromJolt(hitPos),
        .normal = hitNormal,
        .distance = hit.mFraction * maxDistance,
        .motionType = motionType,
    };
}

std::unique_ptr<PhysicsCharacter> Physics::CreateCharacter(const CharacterPhysicsDesc& desc) {
    return std::unique_ptr<PhysicsCharacter>(
        new PhysicsCharacter(std::make_unique<PhysicsCharacter::Impl>(*impl_, desc)));
}

PhysicsVehicle::PhysicsVehicle(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

PhysicsVehicle::~PhysicsVehicle() = default;

void PhysicsVehicle::SetDriverInput(float forward, float right, float brake, float handBrake) {
    if (!impl_->body || !impl_->controller) {
        return;
    }
    const float f = std::clamp(forward, -1.0f, 1.0f);
    const float r = std::clamp(right, -1.0f, 1.0f);
    const float b = std::clamp(brake, 0.0f, 1.0f);
    const float hb = std::clamp(handBrake, 0.0f, 1.0f);
    // Only wake a sleeping vehicle on active propulsion or steering (parked brake/handbrake lets it sleep).
    if (std::abs(f) > 0.01f || std::abs(r) > 0.01f) {
        impl_->physics.physicsSystem.GetBodyInterface().ActivateBody(impl_->body->GetID());
    }
    impl_->controller->SetDriverInput(f, r, b, hb);
}

Transform3D PhysicsVehicle::InterpolatedChassisTransform(float alpha) const noexcept {
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    return {
        .position = LerpVec3(impl_->prevChassis.position, impl_->currChassis.position, t),
        .rotation = NlerpQuat(impl_->prevChassis.rotation, impl_->currChassis.rotation, t),
        .scale = {1.0f, 1.0f, 1.0f},
    };
}

Transform3D PhysicsVehicle::InterpolatedWheelTransform(std::size_t wheelIndex, float alpha) const noexcept {
    if (wheelIndex >= Impl::WheelCount) {
        return {};
    }
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    return {
        .position = LerpVec3(impl_->prevWheels[wheelIndex].position, impl_->currWheels[wheelIndex].position, t),
        .rotation = NlerpQuat(impl_->prevWheels[wheelIndex].rotation, impl_->currWheels[wheelIndex].rotation, t),
        .scale = {1.0f, 1.0f, 1.0f},
    };
}

VehicleTelemetry PhysicsVehicle::Telemetry() const noexcept {
    VehicleTelemetry out{};
    if (!impl_->body || !impl_->constraint || !impl_->controller) {
        return out;
    }
    out.position = impl_->currChassis.position;
    out.rotation = impl_->currChassis.rotation;

    const JPH::Vec3 joltVel = impl_->body->GetLinearVelocity();
    out.linearVelocity = FromJolt(joltVel);
    const Vec3 forwardWorld = Normalize(QuatRotate(out.rotation, {0.0f, 0.0f, -1.0f}), {0.0f, 0.0f, -1.0f});
    out.forwardSpeed = Dot(out.linearVelocity, forwardWorld);
    out.speedKmh = Length(out.linearVelocity) * 3.6f;
    out.currentGear = impl_->controller->GetTransmission().GetCurrentGear();
    out.engineRpm = impl_->controller->GetEngine().GetCurrentRPM();

    for (const JPH::Wheel* w : impl_->constraint->GetWheels()) {
        if (w->HasContact()) {
            out.anyWheelGrounded = true;
            break;
        }
    }
    return out;
}

VehicleWheelContact PhysicsVehicle::WheelContact(std::size_t wheelIndex) const noexcept {
    VehicleWheelContact out{};
    if (!impl_->constraint || wheelIndex >= impl_->constraint->GetWheels().size()) {
        return out;
    }
    const auto* w = static_cast<const JPH::WheelWV*>(impl_->constraint->GetWheel(static_cast<JPH::uint>(wheelIndex)));
    out.grounded = w->HasContact();
    out.angularVelocity = w->GetAngularVelocity();
    out.lateralSlip = w->mLateralSlip;
    out.longitudinalSlip = w->mLongitudinalSlip;
    if (out.grounded) {
        out.contactPosition = FromJolt(w->GetContactPosition());
        out.contactNormal = FromJolt(w->GetContactNormal());
        if (const JPH::WheelSettings* ws = w->GetSettings()) {
            const float span = std::max(1e-4f, ws->mSuspensionMaxLength - ws->mSuspensionMinLength);
            out.suspensionCompression =
                std::clamp(1.0f - (w->GetSuspensionLength() - ws->mSuspensionMinLength) / span, 0.0f, 1.0f);
        }
        out.supportForce = std::max(0.0f, w->GetSuspensionLambda() / std::max(1e-5f, impl_->physics.fixedTimeStep));
    }
    return out;
}

std::optional<VehicleCollisionImpact> PhysicsVehicle::ConsumeCollisionImpact() noexcept {
    std::lock_guard<std::mutex> lock(impl_->physics.collisionMutex);
    if (!impl_->hasPendingCollision) {
        return std::nullopt;
    }
    const VehicleCollisionImpact impact = impl_->pendingCollision;
    impl_->hasPendingCollision = false;
    impl_->pendingCollision = {};
    return impact;
}

BodyId PhysicsVehicle::ChassisBodyId() const noexcept {
    return impl_->body ? BodyId{impl_->body->GetID().GetIndexAndSequenceNumber()} : BodyId{};
}

void PhysicsVehicle::Teleport(Vec3 position, Quat rotation) {
    if (!impl_->body || !impl_->constraint || !impl_->controller) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->physics.collisionMutex);
        impl_->hasPendingCollision = false;
        impl_->pendingCollision = {};
    }
    const Quat normRot = QuatNormalize(rotation);
    JPH::BodyInterface& bodyInterface = impl_->physics.physicsSystem.GetBodyInterface();
    const JPH::BodyID id = impl_->body->GetID();
    bodyInterface.SetPositionAndRotation(id, JPH::RVec3(position.x, position.y, position.z),
        ToJolt(normRot), JPH::EActivation::Activate);
    bodyInterface.SetLinearAndAngularVelocity(id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
    impl_->body->GetMotionProperties()->SetGravityFactor(1.0f);

    for (JPH::Wheel* w : impl_->constraint->GetWheels()) {
        w->SetAngularVelocity(0.0f);
        w->SetSteerAngle(0.0f);
    }
    impl_->controller->SetDriverInput(0.0f, 0.0f, 0.0f, 0.0f);
    impl_->controller->GetTransmission().Set(0, 1.0f);
    impl_->controller->GetEngine().SetCurrentRPM(impl_->controller->GetEngine().mMinRPM);
    impl_->constraint->ResetWarmStart();

    impl_->CapturePose();
    impl_->SnapshotPose();
}

std::unique_ptr<PhysicsVehicle> Physics::CreateVehicle(const VehicleDesc& desc) {
    return std::unique_ptr<PhysicsVehicle>(
        new PhysicsVehicle(std::make_unique<PhysicsVehicle::Impl>(*impl_, desc)));
}

struct PhysicsRagdoll::Impl final {
    Physics::Impl& physics;
    JPH::Ref<JPH::Ragdoll> ragdoll;
    std::size_t partCount = 0;
    bool active = false;
    std::vector<Transform3D> prevTransforms;
    std::vector<Transform3D> currTransforms;

    Impl(Physics::Impl& phys, const RagdollDesc& desc)
        : physics(phys), partCount(desc.parts.size()) {
        if (partCount == 0) {
            throw std::invalid_argument("Physics::CreateRagdoll requires at least one part");
        }

        JPH::Ref<JPH::Skeleton> skeleton = new JPH::Skeleton();
        skeleton->GetJoints().reserve(partCount);
        for (std::size_t i = 0; i < partCount; ++i) {
            const RagdollPartDesc& part = desc.parts[i];
            if (part.parentPartIndex >= static_cast<std::int32_t>(i) || part.parentPartIndex < -1) {
                throw std::invalid_argument("RagdollPartDesc parentPartIndex must reference an earlier part or -1");
            }
            skeleton->AddJoint("part_" + std::to_string(i), part.parentPartIndex);
        }

        JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings();
        settings->mSkeleton = skeleton;
        settings->mParts.resize(partCount);
        std::vector<JPH::Mat44> bindMatrices(partCount, JPH::Mat44::sIdentity());

        const float friction = std::clamp(desc.friction, 0.0f, 2.0f);
        const float restitution = std::clamp(desc.restitution, 0.0f, 1.0f);
        const float linearDamping = std::max(desc.linearDamping, 0.0f);
        const float angularDamping = std::max(desc.angularDamping, 0.0f);

        for (std::size_t i = 0; i < partCount; ++i) {
            const RagdollPartDesc& p = desc.parts[i];
            const float halfH = std::max(p.capsuleHalfHeight, 0.02f);
            const float radius = std::max(p.capsuleRadius, 0.03f);
            const JPH::RefConst<JPH::Shape> shape = new JPH::CapsuleShape(halfH, radius);
            const JPH::RVec3 bindPos(p.bindPosition.x, p.bindPosition.y, p.bindPosition.z);
            const JPH::Quat bindRot = ToJolt(p.bindRotation);
            bindMatrices[i] = JPH::Mat44::sRotationTranslation(bindRot, JPH::Vec3(bindPos));

            JPH::RagdollSettings::Part& rp = settings->mParts[i];
            static_cast<JPH::BodyCreationSettings&>(rp) = JPH::BodyCreationSettings(
                shape,
                bindPos,
                bindRot,
                JPH::EMotionType::Dynamic,
                ObjectLayers::Ragdoll);
            rp.mFriction = friction;
            rp.mRestitution = restitution;
            rp.mLinearDamping = linearDamping;
            rp.mAngularDamping = angularDamping;
            rp.mAllowSleeping = true;
            rp.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            rp.mMassPropertiesOverride.mMass = std::max(p.mass, 0.5f);

            if (p.parentPartIndex >= 0) {
                const auto orthonormalizeAxes = [](Vec3 primary, Vec3 secondary) noexcept {
                    const Vec3 pN = Normalize(primary, {0.0f, 1.0f, 0.0f});
                    Vec3 sProj = secondary - pN * Dot(secondary, pN);
                    if (LengthSq(sProj) <= 1e-6f) {
                        const Vec3 fallback = std::abs(pN.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
                        sProj = Cross(pN, fallback);
                    }
                    return std::pair<Vec3, Vec3>{pN, Normalize(sProj, {0.0f, 0.0f, 1.0f})};
                };

                const auto [axisN, secN] = orthonormalizeAxes(p.twistAxis, p.planeAxis);
                if (p.jointType == RagdollJointType::Hinge) {
                    auto* h = new JPH::HingeConstraintSettings();
                    h->mSpace = JPH::EConstraintSpace::WorldSpace;
                    h->mPoint1 = h->mPoint2 = JPH::RVec3(p.jointPosition.x, p.jointPosition.y, p.jointPosition.z);
                    h->mHingeAxis1 = h->mHingeAxis2 = ToJolt(axisN);
                    h->mNormalAxis1 = h->mNormalAxis2 = ToJolt(secN);
                    h->mLimitsMin = std::clamp(p.hingeMinRadians, -3.14f, 0.0f);
                    h->mLimitsMax = std::clamp(p.hingeMaxRadians, 0.0f, 3.14f);
                    if (h->mLimitsMax - h->mLimitsMin < 0.02f) {
                        h->mLimitsMax = std::min(3.14f, h->mLimitsMin + 0.05f);
                    }
                    h->mMaxFrictionTorque = std::max(p.frictionTorque, 0.0f);
                    rp.mToParent = h;
                } else {
                    const auto [pTwistN, pPlaneN] = LengthSq(p.parentTwistAxis) > 1e-6f
                        ? orthonormalizeAxes(p.parentTwistAxis,
                            LengthSq(p.parentPlaneAxis) > 1e-6f ? p.parentPlaneAxis : secN)
                        : std::pair<Vec3, Vec3>{axisN, secN};

                    auto* st = new JPH::SwingTwistConstraintSettings();
                    st->mSpace = JPH::EConstraintSpace::WorldSpace;
                    st->mPosition1 = st->mPosition2 = JPH::RVec3(p.jointPosition.x, p.jointPosition.y, p.jointPosition.z);
                    st->mTwistAxis1 = ToJolt(pTwistN);
                    st->mPlaneAxis1 = ToJolt(pPlaneN);
                    st->mTwistAxis2 = ToJolt(axisN);
                    st->mPlaneAxis2 = ToJolt(secN);
                    st->mSwingType = JPH::ESwingType::Cone;
                    st->mNormalHalfConeAngle = std::clamp(p.normalHalfConeRadians, 0.02f, 3.05f);
                    st->mPlaneHalfConeAngle = std::clamp(p.planeHalfConeRadians, 0.02f, 3.05f);
                    st->mTwistMinAngle = std::clamp(p.twistMinRadians, -3.14f, 0.0f);
                    st->mTwistMaxAngle = std::max(st->mTwistMinAngle, std::clamp(p.twistMaxRadians, 0.0f, 3.14f));
                    st->mMaxFrictionTorque = std::max(p.frictionTorque, 0.0f);
                    rp.mToParent = st;
                }
            }
        }

        settings->DisableParentChildCollisions(bindMatrices.data(), 0.02f);
        settings->Stabilize();
        settings->CalculateConstraintPriorities();

        const JPH::CollisionGroup::GroupID groupId = physics.nextRagdollGroupId++;
        ragdoll = settings->CreateRagdoll(groupId, 0u, &physics.physicsSystem);
        if (!ragdoll) {
            throw std::runtime_error("Jolt PhysicsRagdoll creation exceeded body capacity");
        }

        prevTransforms.resize(partCount);
        currTransforms.resize(partCount);
        for (std::size_t i = 0; i < partCount; ++i) {
            const Transform3D initT{
                .position = desc.parts[i].bindPosition,
                .rotation = QuatNormalize(desc.parts[i].bindRotation),
                .scale = {1.0f, 1.0f, 1.0f},
            };
            prevTransforms[i] = initT;
            currTransforms[i] = initT;
        }

        physics.ragdolls.push_back(this);
    }

    ~Impl() {
        auto& vec = physics.ragdolls;
        vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
        if (active && ragdoll) {
            ragdoll->RemoveFromPhysicsSystem();
            active = false;
        }
    }

    void SnapshotPose() noexcept {
        if (active) {
            prevTransforms = currTransforms;
        }
    }

    void CapturePose() noexcept {
        if (!active || !ragdoll) {
            return;
        }
        const JPH::BodyInterface& bodyInterface = physics.physicsSystem.GetBodyInterfaceNoLock();
        const JPH::Array<JPH::BodyID>& bodyIds = ragdoll->GetBodyIDs();
        const std::size_t count = std::min(partCount, static_cast<std::size_t>(bodyIds.size()));
        for (std::size_t i = 0; i < count; ++i) {
            JPH::RVec3 pos;
            JPH::Quat rot;
            bodyInterface.GetPositionAndRotation(bodyIds[static_cast<int>(i)], pos, rot);
            currTransforms[i] = Transform3D{
                .position = FromJolt(pos),
                .rotation = QuatNormalize(FromJolt(rot)),
                .scale = {1.0f, 1.0f, 1.0f},
            };
        }
    }
};

PhysicsRagdoll::PhysicsRagdoll(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

PhysicsRagdoll::~PhysicsRagdoll() = default;

void PhysicsRagdoll::Activate(std::span<const Transform3D> initialPartWorldTransforms, Vec3 initialLinearVelocity) {
    if (!impl_ || !impl_->ragdoll || initialPartWorldTransforms.size() != impl_->partCount) {
        return;
    }

    JPH::BodyInterface& bodyInterface = impl_->physics.physicsSystem.GetBodyInterface();
    const JPH::Array<JPH::BodyID>& bodyIds = impl_->ragdoll->GetBodyIDs();
    const JPH::Vec3 initVel = ToJolt(initialLinearVelocity);
    const JPH::EActivation setAct = impl_->active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;

    for (std::size_t i = 0; i < impl_->partCount; ++i) {
        const JPH::BodyID id = bodyIds[static_cast<int>(i)];
        const Quat normRot = QuatNormalize(initialPartWorldTransforms[i].rotation);
        const Vec3 pos = initialPartWorldTransforms[i].position;
        bodyInterface.SetPositionAndRotation(id, JPH::RVec3(pos.x, pos.y, pos.z), ToJolt(normRot), setAct);
        bodyInterface.SetLinearAndAngularVelocity(id, initVel, JPH::Vec3::sZero());

        const Transform3D cleanT{
            .position = pos,
            .rotation = normRot,
            .scale = {1.0f, 1.0f, 1.0f},
        };
        impl_->prevTransforms[i] = cleanT;
        impl_->currTransforms[i] = cleanT;
    }

    impl_->ragdoll->ResetWarmStart();
    if (!impl_->active) {
        impl_->ragdoll->AddToPhysicsSystem(JPH::EActivation::Activate);
        impl_->active = true;
    } else {
        impl_->ragdoll->Activate();
    }
}

void PhysicsRagdoll::Deactivate() {
    if (!impl_ || !impl_->active || !impl_->ragdoll) {
        return;
    }
    impl_->ragdoll->RemoveFromPhysicsSystem();
    impl_->active = false;
}

bool PhysicsRagdoll::IsActive() const noexcept {
    return impl_ && impl_->active;
}

std::size_t PhysicsRagdoll::PartCount() const noexcept {
    return impl_ ? impl_->partCount : 0u;
}

void PhysicsRagdoll::AddImpulse(Vec3 impulse) {
    if (!impl_ || !impl_->active || !impl_->ragdoll) {
        return;
    }
    impl_->ragdoll->AddImpulse(ToJolt(impulse));
}

void PhysicsRagdoll::AddPartImpulse(std::size_t partIndex, Vec3 impulse, Vec3 worldPoint) {
    if (!impl_ || !impl_->active || !impl_->ragdoll || partIndex >= impl_->partCount) {
        return;
    }
    const JPH::BodyID id = impl_->ragdoll->GetBodyID(static_cast<int>(partIndex));
    impl_->physics.physicsSystem.GetBodyInterface().AddImpulse(
        id, ToJolt(impulse), JPH::RVec3(worldPoint.x, worldPoint.y, worldPoint.z));
}

void PhysicsRagdoll::AddImpulseAtWorldPoint(Vec3 impulse, Vec3 worldPoint) {
    if (!impl_ || !impl_->active || !impl_->ragdoll || impl_->partCount == 0) {
        return;
    }
    std::size_t bestIdx = 0;
    float bestDistSq = LengthSq(impl_->currTransforms[0].position - worldPoint);
    for (std::size_t i = 1; i < impl_->partCount; ++i) {
        const float dSq = LengthSq(impl_->currTransforms[i].position - worldPoint);
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            bestIdx = i;
        }
    }

    JPH::BodyInterface& bodyInterface = impl_->physics.physicsSystem.GetBodyInterface();
    const JPH::BodyID hitId = impl_->ragdoll->GetBodyID(static_cast<int>(bestIdx));
    bodyInterface.AddImpulse(hitId, ToJolt(impulse * 0.65f), JPH::RVec3(worldPoint.x, worldPoint.y, worldPoint.z));

    // Distribute remaining momentum into root/torso so whole-body momentum feels connected.
    const Vec3 shareImpulse = impulse * (0.35f / static_cast<float>(impl_->partCount));
    impl_->ragdoll->AddImpulse(ToJolt(shareImpulse));
}

void PhysicsRagdoll::ReadPartWorldTransforms(std::span<Transform3D> outTransforms, float alpha) const noexcept {
    if (!impl_) {
        return;
    }
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    const std::size_t count = std::min(outTransforms.size(), impl_->partCount);
    for (std::size_t i = 0; i < count; ++i) {
        outTransforms[i] = Transform3D{
            .position = LerpVec3(impl_->prevTransforms[i].position, impl_->currTransforms[i].position, t),
            .rotation = NlerpQuat(impl_->prevTransforms[i].rotation, impl_->currTransforms[i].rotation, t),
            .scale = {1.0f, 1.0f, 1.0f},
        };
    }
}

Vec3 PhysicsRagdoll::RootPosition(float alpha) const noexcept {
    if (!impl_ || impl_->partCount == 0) {
        return {};
    }
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    return LerpVec3(impl_->prevTransforms[0].position, impl_->currTransforms[0].position, t);
}

std::unique_ptr<PhysicsRagdoll> Physics::CreateRagdoll(const RagdollDesc& desc) {
    return std::unique_ptr<PhysicsRagdoll>(
        new PhysicsRagdoll(std::make_unique<PhysicsRagdoll::Impl>(*impl_, desc)));
}

void Physics::OptimizeBroadPhase() {
    impl_->physicsSystem.OptimizeBroadPhase();
}

void Physics::Step(float deltaTime, const std::function<void(float)>& onFixedStep) {
    if (deltaTime <= 0.0f) {
        return;
    }
    const float dtFixed = impl_->fixedTimeStep;
    impl_->accumulator += std::min(deltaTime, dtFixed * static_cast<float>(impl_->maxSubSteps));

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterfaceNoLock();
    std::uint32_t steps = 0;
    while (impl_->accumulator >= dtFixed && steps < impl_->maxSubSteps) {
        // 1. Snapshot current dynamic body & vehicle poses for smooth render interpolation.
        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            snap.prevPos = snap.currPos;
            snap.prevRot = snap.currRot;
        }
        for (PhysicsVehicle::Impl* vehicle : impl_->vehicles) {
            vehicle->SnapshotPose();
        }
        for (PhysicsRagdoll::Impl* ragdoll : impl_->ragdolls) {
            ragdoll->SnapshotPose();
        }

        // 2. Step lockstep gameplay controllers (e.g., CharacterVirtual) in sync with physics ticks.
        if (onFixedStep) {
            onFixedStep(dtFixed);
        }

        // 3. Apply Coulomb-like rolling resistance to ground-rolling spheres so they settle cleanly
        // instead of rolling/spinning indefinitely on flat surfaces.
        const float linRollDecel = 0.55f * dtFixed;
        const float angRollDecel = 1.45f * dtFixed;
        for (const DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            if (!snap.isSphere || !bodyInterface.IsActive(snap.id)) {
                continue;
            }
            JPH::Vec3 linVel = bodyInterface.GetLinearVelocity(snap.id);
            JPH::Vec3 angVel = bodyInterface.GetAngularVelocity(snap.id);
            if (std::abs(linVel.GetY()) < 0.25f) {
                const float horizSpeed = std::sqrt(linVel.GetX() * linVel.GetX() + linVel.GetZ() * linVel.GetZ());
                const float angSpeed = angVel.Length();
                if (horizSpeed <= 1e-5f && angSpeed <= 1e-5f) {
                    continue;
                }
                if (horizSpeed > 1e-5f) {
                    const float newHoriz = std::max(0.0f, horizSpeed - linRollDecel);
                    const float scale = newHoriz / horizSpeed;
                    linVel.SetX(linVel.GetX() * scale);
                    linVel.SetZ(linVel.GetZ() * scale);
                }
                if (angSpeed > 1e-5f) {
                    const float newAng = std::max(0.0f, angSpeed - angRollDecel);
                    angVel *= (newAng / angSpeed);
                }
                // Snap tiny residual creep to zero so Jolt puts the resting sphere cleanly to sleep.
                if (horizSpeed < 0.045f && angSpeed < 0.14f && std::abs(linVel.GetY()) < 0.05f) {
                    linVel = JPH::Vec3::sZero();
                    angVel = JPH::Vec3::sZero();
                }
                bodyInterface.SetLinearAndAngularVelocity(snap.id, linVel, angVel);
            }
        }

        // 4. Advance Jolt simulation one fixed step and capture new dynamic & vehicle poses.
        impl_->physicsSystem.Update(dtFixed, 1, &impl_->tempAllocator, impl_->jobSystem.get());
        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            JPH::RVec3 pos;
            JPH::Quat rot;
            bodyInterface.GetPositionAndRotation(snap.id, pos, rot);
            snap.currPos = FromJolt(pos);
            snap.currRot = FromJolt(rot);
        }
        for (PhysicsVehicle::Impl* vehicle : impl_->vehicles) {
            vehicle->CapturePose();
        }
        for (PhysicsRagdoll::Impl* ragdoll : impl_->ragdolls) {
            ragdoll->CapturePose();
        }

        impl_->accumulator -= dtFixed;
        ++steps;
    }
}

float Physics::InterpolationAlpha() const noexcept {
    return std::clamp(impl_->accumulator / impl_->fixedTimeStep, 0.0f, 1.0f);
}

bool Physics::TryGetInterpolatedTransform(BodyId id, Vec3& outPosition, Quat& outRotation) const noexcept {
    if (!id.IsValid()) {
        return false;
    }
    const JPH::BodyID joltId(id.value);
    const std::uint32_t bodyIdx = joltId.GetIndex();
    if (bodyIdx < impl_->bodyIndexToSnapshot.size()) {
        const std::uint32_t slot = impl_->bodyIndexToSnapshot[bodyIdx];
        if (slot != InvalidSnapshot) {
            const float alpha = InterpolationAlpha();
            const DynamicBodySnapshot& snap = impl_->dynamicBodies[slot];
            outPosition = LerpVec3(snap.prevPos, snap.currPos, alpha);
            outRotation = NlerpQuat(snap.prevRot, snap.currRot, alpha);
            return true;
        }
    }
    const JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterfaceNoLock();
    if (!bodyInterface.IsAdded(joltId)) {
        return false;
    }
    JPH::RVec3 pos;
    JPH::Quat rot;
    bodyInterface.GetPositionAndRotation(joltId, pos, rot);
    outPosition = FromJolt(pos);
    outRotation = FromJolt(rot);
    return true;
}

void Physics::SyncToObjects(std::span<Object3D> objects) const noexcept {
    for (Object3D& obj : objects) {
        const RigidBody* rb = obj.GetExtension<RigidBody>();
        if (!rb || !rb->syncTransform || !rb->bodyId.IsValid()) {
            continue;
        }
        Vec3 pos{};
        Quat rot{};
        if (TryGetInterpolatedTransform(rb->bodyId, pos, rot)) {
            obj.transform.position = pos - rb->colliderOffset;
            obj.transform.rotation = rot;
        }
    }
}

std::uint32_t Physics::BodyCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->physicsSystem.GetNumBodies());
}

std::uint32_t Physics::ActiveBodyCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->physicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody));
}

} // namespace gck
