#include "mid/PhysicsInternal.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace gck {

using namespace detail_phys;

PhysicsRagdoll::Impl::Impl(Physics::Impl& phys, const RagdollDesc& desc)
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
        const JPH::ShapeSettings::ShapeResult capRes = JPH::CapsuleShapeSettings(halfH, radius).Create();
        if (capRes.HasError()) {
            throw std::runtime_error("Jolt ragdoll capsule shape failed: " + std::string(capRes.GetError()));
        }
        const JPH::RefConst<JPH::Shape> shape = capRes.Get();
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

PhysicsRagdoll::Impl::~Impl() {
    auto& vec = physics.ragdolls;
    vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
    if (active && ragdoll) {
        ragdoll->RemoveFromPhysicsSystem();
        active = false;
    }
}

void PhysicsRagdoll::Impl::SnapshotPose() noexcept {
    if (active) {
        prevTransforms = currTransforms;
    }
}

void PhysicsRagdoll::Impl::CapturePose() noexcept {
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

} // namespace gck
