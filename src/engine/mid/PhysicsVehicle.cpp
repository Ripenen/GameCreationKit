#include "mid/PhysicsInternal.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace gck {
namespace {

using namespace detail_phys;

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

} // namespace

PhysicsVehicle::Impl::Impl(Physics::Impl& phys, const VehicleDesc& desc) : physics(phys) {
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
    bodySettings.mUserData = kVehicleChassisUserDataTag;
    bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    bodySettings.mMassPropertiesOverride.mMass = std::max(desc.mass, 150.0f);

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

    physics.physicsSystem.AddConstraint(constraint.GetPtr());
    physics.physicsSystem.AddStepListener(constraint.GetPtr());
    {
        std::lock_guard<std::mutex> lock(physics.collisionMutex);
        physics.vehicles.push_back(this);
    }

    CapturePose();
    SnapshotPose();
}

PhysicsVehicle::Impl::~Impl() {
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

void PhysicsVehicle::Impl::SnapshotPose() noexcept {
    prevChassis = currChassis;
    prevWheels = currWheels;
}

void PhysicsVehicle::Impl::CapturePose() noexcept {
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

} // namespace gck
