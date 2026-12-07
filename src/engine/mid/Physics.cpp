#include "mid/PhysicsInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>

namespace gck {
namespace {

using namespace detail_phys;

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
        if (inNumDependencies == 0 && inNumJobs > 0) {
            std::array<Job*, 64> ptrs{};
            std::size_t ptrCount = 0;
            for (JPH::uint32 i = 0; i < inNumJobs; ++i) {
                Job* job = AllocateJob(inName, inColor, inJobFunction, 0);
                outJobs[i] = JobHandle(job);
                ptrs[ptrCount++] = job;
                if (ptrCount == ptrs.size()) {
                    QueueJobs(ptrs.data(), static_cast<JPH::uint>(ptrCount));
                    ptrCount = 0;
                }
            }
            if (ptrCount > 0) {
                QueueJobs(ptrs.data(), static_cast<JPH::uint>(ptrCount));
            }
        } else {
            for (JPH::uint32 i = 0; i < inNumJobs; ++i) {
                outJobs[i] = JobHandle(AllocateJob(inName, inColor, inJobFunction, inNumDependencies));
            }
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
    const Quat normRot = QuatNormalize(transform.rotation);
    const Vec3 worldPos = transform.position + QuatRotate(normRot, desc.offset);
    JPH::BodyCreationSettings bodySettings(
        shape,
        JPH::RVec3(worldPos.x, worldPos.y, worldPos.z),
        ToJolt(normRot),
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

} // namespace

Physics::Impl::Impl(const PhysicsSettings& settings)
    : tempAllocator(settings.tempAllocatorBytes),
      jobSystem(CreateJoltJobSystem(settings.jobSystem)),
      contactListener(*this),
      fixedTimeStep(std::max(settings.fixedTimeStep, 1.0f / 240.0f)),
      maxSubSteps(std::max<std::uint32_t>(settings.maxSubSteps, 1u)),
      bodyIndexToSnapshot(settings.maxBodies, kInvalidSnapshot),
      sphereGroundedFlags(std::make_unique<std::atomic<std::uint8_t>[]>(settings.maxBodies)),
      maxBodiesCapacity(settings.maxBodies) {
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

Physics::Impl::~Impl() {
    physicsSystem.SetContactListener(nullptr);
}

void Physics::Impl::TrackDynamicBody(JPH::BodyID id, Vec3 pos, Quat rot, bool isSphere) {
    const std::uint32_t bodyIdx = id.GetIndex();
    if (bodyIdx >= bodyIndexToSnapshot.size()) {
        return;
    }
    const auto slot = static_cast<std::uint32_t>(dynamicBodies.size());
    dynamicBodies.push_back({id, pos, rot, pos, rot, isSphere, true});
    bodyIndexToSnapshot[bodyIdx] = slot;
}

void Physics::Impl::UntrackDynamicBody(JPH::BodyID id) noexcept {
    const std::uint32_t bodyIdx = id.GetIndex();
    if (bodyIdx >= bodyIndexToSnapshot.size()) {
        return;
    }
    const std::uint32_t slot = bodyIndexToSnapshot[bodyIdx];
    if (slot == kInvalidSnapshot || dynamicBodies[slot].id != id) {
        return;
    }
    const std::uint32_t lastSlot = static_cast<std::uint32_t>(dynamicBodies.size() - 1u);
    if (slot != lastSlot) {
        dynamicBodies[slot] = dynamicBodies[lastSlot];
        bodyIndexToSnapshot[dynamicBodies[slot].id.GetIndex()] = slot;
    }
    dynamicBodies.pop_back();
    bodyIndexToSnapshot[bodyIdx] = kInvalidSnapshot;
}

void Physics::Impl::ClearSphereGroundedFlags() noexcept {
    for (std::size_t i = 0; i < maxBodiesCapacity; ++i) {
        sphereGroundedFlags[i].store(0, std::memory_order_relaxed);
    }
}

void Physics::Impl::PhysicsContactListener::RecordSphereGround(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold) const noexcept {
    // Jolt manifold normal points from body 1 to body 2:
    // - Body 1 rests on body 2 when mWorldSpaceNormal.y < -0.35 (world +Y push onto body 1).
    // - Body 2 rests on body 1 when mWorldSpaceNormal.y > +0.35 (world +Y push onto body 2).
    const float ny = inManifold.mWorldSpaceNormal.GetY();
    if (ny < -0.35f && inBody1.GetMotionType() == JPH::EMotionType::Dynamic &&
        inBody1.GetShape() && inBody1.GetShape()->GetSubType() == JPH::EShapeSubType::Sphere) {
        const std::uint32_t idx = inBody1.GetID().GetIndex();
        if (idx < physics_.maxBodiesCapacity) {
            physics_.sphereGroundedFlags[idx].store(1, std::memory_order_relaxed);
        }
    }
    if (ny > 0.35f && inBody2.GetMotionType() == JPH::EMotionType::Dynamic &&
        inBody2.GetShape() && inBody2.GetShape()->GetSubType() == JPH::EShapeSubType::Sphere) {
        const std::uint32_t idx = inBody2.GetID().GetIndex();
        if (idx < physics_.maxBodiesCapacity) {
            physics_.sphereGroundedFlags[idx].store(1, std::memory_order_relaxed);
        }
    }
}

void Physics::Impl::PhysicsContactListener::OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold, JPH::ContactSettings&) {
    RecordSphereGround(inBody1, inBody2, inManifold);
}

void Physics::Impl::PhysicsContactListener::OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) {
    RecordSphereGround(inBody1, inBody2, inManifold);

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

    // Fast lock-free early-out when neither body is a tagged vehicle chassis.
    if (inBody1.GetUserData() != kVehicleChassisUserDataTag &&
        inBody2.GetUserData() != kVehicleChassisUserDataTag) {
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
        const Quat normRot = QuatNormalize(transform.rotation);
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + QuatRotate(normRot, desc.offset),
            normRot, false);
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
        const Quat normRot = QuatNormalize(transform.rotation);
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + QuatRotate(normRot, desc.offset),
            normRot, true);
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
    {
        const JPH::BodyLockRead lock(impl_->physicsSystem.GetBodyLockInterface(), joltId);
        if (!lock.Succeeded()) {
            impl_->UntrackDynamicBody(joltId);
            return;
        }
    }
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
        if (slot != kInvalidSnapshot && impl_->dynamicBodies[slot].id == joltId) {
            auto& snap = impl_->dynamicBodies[slot];
            snap.prevPos = snap.currPos = position;
            snap.prevRot = snap.currRot = normRot;
            snap.wasActive = true;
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

void Physics::OptimizeBroadPhase() {
    impl_->physicsSystem.OptimizeBroadPhase();
}

void Physics::Step(float deltaTime, const std::function<void(float)>& onFixedStep) {
    if (!std::isfinite(deltaTime) || deltaTime <= 0.0f) {
        return;
    }
    const float dtFixed = impl_->fixedTimeStep;
    impl_->accumulator += std::min(deltaTime, dtFixed * static_cast<float>(impl_->maxSubSteps));

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterfaceNoLock();
    std::uint32_t steps = 0;
    while (impl_->accumulator >= dtFixed && steps < impl_->maxSubSteps) {
        // 1. Snapshot active dynamic body & vehicle poses for smooth render interpolation.
        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            if (snap.wasActive || bodyInterface.IsActive(snap.id)) {
                snap.prevPos = snap.currPos;
                snap.prevRot = snap.currRot;
            }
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

        // 3. Apply Coulomb-like rolling resistance to grounded rolling spheres only.
        const float linRollDecel = 0.55f * dtFixed;
        const float angRollDecel = 1.45f * dtFixed;
        for (const DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            if (!snap.isSphere || !bodyInterface.IsActive(snap.id)) {
                continue;
            }
            const std::uint32_t bodyIdx = snap.id.GetIndex();
            const bool isGrounded = (bodyIdx < impl_->maxBodiesCapacity) &&
                (impl_->sphereGroundedFlags[bodyIdx].load(std::memory_order_relaxed) != 0);
            if (!isGrounded) {
                continue;
            }
            JPH::Vec3 linVel = bodyInterface.GetLinearVelocity(snap.id);
            JPH::Vec3 angVel = bodyInterface.GetAngularVelocity(snap.id);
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
            if (horizSpeed < 0.045f && angSpeed < 0.14f && std::abs(linVel.GetY()) < 0.05f) {
                linVel = JPH::Vec3::sZero();
                angVel = JPH::Vec3::sZero();
            }
            bodyInterface.SetLinearAndAngularVelocity(snap.id, linVel, angVel);
        }

        // 4. Advance Jolt simulation one fixed step and capture new dynamic & vehicle poses.
        impl_->ClearSphereGroundedFlags();
        const JPH::EPhysicsUpdateError updateErr =
            impl_->physicsSystem.Update(dtFixed, 1, &impl_->tempAllocator, impl_->jobSystem.get());
        if (updateErr != JPH::EPhysicsUpdateError::None) {
            std::fprintf(stderr, "[Physics] Jolt Update returned error flags: 0x%X\n",
                static_cast<unsigned>(updateErr));
        }

        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            const bool activeNow = bodyInterface.IsActive(snap.id);
            if (activeNow) {
                JPH::RVec3 pos;
                JPH::Quat rot;
                bodyInterface.GetPositionAndRotation(snap.id, pos, rot);
                snap.currPos = FromJolt(pos);
                snap.currRot = FromJolt(rot);
                snap.wasActive = true;
            } else if (snap.wasActive) {
                JPH::RVec3 pos;
                JPH::Quat rot;
                bodyInterface.GetPositionAndRotation(snap.id, pos, rot);
                snap.currPos = FromJolt(pos);
                snap.currRot = FromJolt(rot);
                snap.prevPos = snap.currPos;
                snap.prevRot = snap.currRot;
                snap.wasActive = false;
            }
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
        if (slot != kInvalidSnapshot && impl_->dynamicBodies[slot].id == joltId) {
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
            obj.transform.position = pos - QuatRotate(rot, rb->colliderOffset);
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
