#include "mid/PhysicsInternal.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace gck {
namespace {

using namespace detail_phys;

JPH::RefConst<JPH::Shape> BuildFeetOriginCapsule(float totalHeight, float radius) {
    const float clampedRadius = std::max(radius, 0.1f);
    const float halfCylinder = std::max(0.5f * (totalHeight - 2.0f * clampedRadius), 0.05f);
    const JPH::ShapeSettings::ShapeResult innerRes = JPH::CapsuleShapeSettings(halfCylinder, clampedRadius).Create();
    if (innerRes.HasError()) {
        throw std::runtime_error("Jolt capsule inner shape creation failed: " + std::string(innerRes.GetError()));
    }
    const JPH::ShapeSettings::ShapeResult rotRes = JPH::RotatedTranslatedShapeSettings(
        JPH::Vec3(0.0f, halfCylinder + clampedRadius, 0.0f),
        JPH::Quat::sIdentity(),
        innerRes.Get()).Create();
    if (rotRes.HasError()) {
        throw std::runtime_error("Jolt feet-origin capsule creation failed: " + std::string(rotRes.GetError()));
    }
    return rotRes.Get();
}

class CharacterContactListenerImpl final : public JPH::CharacterContactListener {
public:
    const JPH::PhysicsSystem* physicsSystem = nullptr;
    bool allowClimbDynamic = true;
    float standableMinMass = 0.0f;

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
        ConfigureContact(inCharacter, inContact, ioSettings, allowClimbDynamic);
    }

    void OnContactPersisted(const JPH::CharacterVirtual* inCharacter, const JPH::CharacterContact& inContact,
        JPH::CharacterContactSettings& ioSettings) override {
        ConfigureContact(inCharacter, inContact, ioSettings, allowClimbDynamic);
    }

    void OnContactSolve(const JPH::CharacterVirtual*, const JPH::BodyID& inBodyID2, const JPH::SubShapeID&,
        JPH::RVec3Arg, JPH::Vec3Arg inContactNormal, JPH::Vec3Arg, const JPH::PhysicsMaterial*,
        JPH::Vec3Arg inCharacterVelocity, JPH::Vec3& ioNewCharacterVelocity) override {
        if (allowClimbDynamic || physicsSystem == nullptr) {
            return;
        }
        if (physicsSystem->GetBodyInterfaceNoLock().GetMotionType(inBodyID2) != JPH::EMotionType::Dynamic) {
            return;
        }
        if (inContactNormal.GetY() >= 0.76f && standableMinMass > 0.0f) {
            const JPH::BodyLockRead lock(physicsSystem->GetBodyLockInterfaceNoLock(), inBodyID2);
            if (lock.Succeeded() && lock.GetBody().GetMotionProperties() != nullptr) {
                const float invMass = lock.GetBody().GetMotionProperties()->GetInverseMass();
                if (invMass > 0.0f && invMass <= (1.0f / standableMinMass)) {
                    return;
                }
            }
        }
        if (inCharacterVelocity.GetY() <= 0.25f && inContactNormal.GetY() > 0.05f &&
            ioNewCharacterVelocity.GetY() > 0.0f) {
            ioNewCharacterVelocity.SetY(std::min(inCharacterVelocity.GetY(), 0.0f));
        }
    }

private:
    static void ConfigureContact(const JPH::CharacterVirtual* character, const JPH::CharacterContact& contact,
        JPH::CharacterContactSettings& ioSettings, bool allowClimbDynamic) noexcept {
        if (contact.mMotionTypeB != JPH::EMotionType::Dynamic) {
            return;
        }
        // Standing on top or beveled edge of a dynamic body must not inject horizontal/tipping
        // impulses from gravity velocity or motionless grazing contact.
        const float topNormalThreshold = allowClimbDynamic ? 0.35f : 0.76f;
        if (contact.mContactNormal.GetY() > topNormalThreshold) {
            ioSettings.mCanReceiveImpulses = false;
            return;
        }
        const JPH::Vec3 vel = character->GetLinearVelocity();
        const float horizInto = -(vel.GetX() * contact.mContactNormal.GetX() +
            vel.GetZ() * contact.mContactNormal.GetZ());
        const float minPushSpeed = allowClimbDynamic ? 0.15f : 0.12f;
        if (horizInto <= minPushSpeed) {
            ioSettings.mCanReceiveImpulses = false;
        }
    }
};

} // namespace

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
        settings.mMass = std::max(desc.mass, 0.0f);
        settings.mMaxStrength = desc.maxPushStrength;
        settings.mShape = standingShape;
        settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -std::max(desc.radius, 0.1f));
        settings.mEnhancedInternalEdgeRemoval = true;
        settings.mPenetrationRecoverySpeed = 0.45f;

        character = new JPH::CharacterVirtual(
            &settings,
            JPH::RVec3(desc.position.x, desc.position.y, desc.position.z),
            JPH::Quat::sIdentity(),
            0,
            &physics.physicsSystem);
        contactListener.physicsSystem = &physics.physicsSystem;
        contactListener.allowClimbDynamic = desc.allowClimbDynamicBodies;
        contactListener.standableMinMass = std::max(desc.dynamicStandableMinMass, 0.0f);
        character->SetListener(&contactListener);

        updateSettings.mStickToFloorStepDown = JPH::Vec3(0.0f, -std::max(desc.stickToFloorDistance, 0.0f), 0.0f);
        updateSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, std::max(desc.maxStepHeight, 0.0f), 0.0f);
        updateSettings.mWalkStairsMinStepForward = 0.02f;
        updateSettings.mWalkStairsStepForwardTest = 0.18f;
#ifndef NDEBUG
        physics.debugCharacters.push_back(character.GetPtr());
#endif
    }

    ~Impl() {
#ifndef NDEBUG
        if (character) {
            std::erase(physics.debugCharacters, character.GetPtr());
        }
#endif
        if (character) {
            character->SetListener(nullptr);
        }
    }
};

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

std::unique_ptr<PhysicsCharacter> Physics::CreateCharacter(const CharacterPhysicsDesc& desc) {
    return std::unique_ptr<PhysicsCharacter>(
        new PhysicsCharacter(std::make_unique<PhysicsCharacter::Impl>(*impl_, desc)));
}

} // namespace gck
