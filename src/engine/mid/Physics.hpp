#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "mid/Object3D.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace gck {

class JobSystem;

enum class MotionType : std::uint8_t {
    Static,
    Kinematic,
    Dynamic,
};

enum class ColliderLayer : std::uint8_t {
    Default = 0,       // Standard solid body (collides with world, vehicles, and characters).
    Sensor = 1,        // Raycast-only sensor (never blocks bodies, vehicles, or characters).
    CharacterOnly = 2, // Solid to PhysicsCharacter & Raycast; never pushes vehicles or dynamic bodies.
    Ragdoll = 3,       // Collides with world, vehicles, and ragdoll parts; ignores CharacterVirtual & Raycast.
};

struct BodyId {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t value = Invalid;

    constexpr bool IsValid() const noexcept { return value != Invalid; }
    constexpr bool operator==(const BodyId&) const noexcept = default;
};

// Extension for Object3D binding it to a rigid body in the Physics simulation.
struct RigidBody {
    BodyId bodyId{};
    MotionType motionType = MotionType::Dynamic;
    Vec3 colliderOffset{0.0f, 0.0f, 0.0f};
    bool syncTransform = true;
};

struct BoxColliderDesc {
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};
    Vec3 offset{0.0f, 0.0f, 0.0f};
    MotionType motionType = MotionType::Dynamic;
    float friction = 0.5f;
    float restitution = 0.2f;
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;
    float mass = 0.0f; // <= 0 uses Jolt's automatic mass calculation from shape density.
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    ColliderLayer layer = ColliderLayer::Default;
};

struct SphereColliderDesc {
    float radius = 0.5f;
    Vec3 offset{0.0f, 0.0f, 0.0f};
    MotionType motionType = MotionType::Dynamic;
    float friction = 0.45f;
    float restitution = 0.35f;
    float linearDamping = 0.28f;
    float angularDamping = 0.60f;
    float mass = 0.0f;
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    ColliderLayer layer = ColliderLayer::Default;
};

struct ConvexHullColliderDesc {
    std::span<const Vec3> points;
    Vec3 offset{0.0f, 0.0f, 0.0f};
    MotionType motionType = MotionType::Dynamic;
    float friction = 0.55f;
    float restitution = 0.15f;
    float linearDamping = 0.05f;
    float angularDamping = 0.08f;
    float mass = 0.0f; // <= 0 uses Jolt's automatic mass calculation from shape volume & density.
    float maxConvexRadius = 0.02f;
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    ColliderLayer layer = ColliderLayer::Default;
};

struct HeightFieldColliderDesc {
    std::span<const float> samples;
    std::uint32_t sampleCount = 0; // Grid resolution N (N x N row-major samples, x + z * N).
    Vec3 offset{0.0f, 0.0f, 0.0f}; // World origin of sample (0, 0).
    Vec3 scale{1.0f, 1.0f, 1.0f};  // Horizontal & vertical sample spacing.
    float friction = 0.85f;
    float restitution = 0.05f;
};

struct RaycastHit {
    BodyId bodyId{};
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    float distance = 0.0f;
    MotionType motionType = MotionType::Static;
};

enum class CharacterGroundState : std::uint8_t {
    OnGround,
    OnSteepGround,
    InAir,
};

struct CharacterPhysicsDesc {
    Vec3 position{0.0f, 0.0f, 0.0f}; // World position of the bottom of the capsule (feet).
    float radius = 0.35f;
    float standingHeight = 1.80f;
    float crouchHeight = 1.05f;
    float maxSlopeRadians = 0.785398f; // 45 degrees.
    float maxStepHeight = 0.42f;
    float stickToFloorDistance = 0.45f;
    float mass = 75.0f;
    float maxPushStrength = 160.0f;
    bool allowClimbDynamicBodies = true;
    float dynamicStandableMinMass = 0.0f; // > 0 allows standing/walking on top of heavy dynamic bodies (>= minMass kg).
};

struct CharacterPhysicsState {
    Vec3 position{0.0f, 0.0f, 0.0f}; // Feet position in world space.
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    CharacterGroundState groundState = CharacterGroundState::InAir;
    Vec3 groundVelocity{0.0f, 0.0f, 0.0f};
    Vec3 groundNormal{0.0f, 1.0f, 0.0f};
    bool crouched = false;
};

// RAII virtual character collider backed by Jolt CharacterVirtual (PIMPL hides Jolt headers).
// Must not outlive the Physics instance that created it.
class PhysicsCharacter final {
public:
    GCK_ENGINE_API ~PhysicsCharacter();

    PhysicsCharacter(const PhysicsCharacter&) = delete;
    PhysicsCharacter& operator=(const PhysicsCharacter&) = delete;

    GCK_ENGINE_API CharacterPhysicsState State() const noexcept;
    GCK_ENGINE_API Vec3 InterpolatedPosition(float alpha) const noexcept;
    GCK_ENGINE_API Vec3 CancelVelocityTowardsSteepSlopes(Vec3 desiredVelocity) const noexcept;
    GCK_ENGINE_API void Update(Vec3 desiredVelocity, float deltaTime);

    // Switches between standing and crouched capsule shapes.
    // Standing up verifies headroom and returns false if blocked by a ceiling.
    GCK_ENGINE_API bool SetCrouched(bool crouched);
    GCK_ENGINE_API void Teleport(Vec3 feetPosition);

private:
    friend class Physics;
    struct Impl;
    explicit PhysicsCharacter(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

struct VehicleDesc {
    Vec3 position{0.0f, 1.0f, 0.0f};
    Quat rotation = QuatIdentity();
    Vec3 chassisHalfExtents{0.96f, 0.32f, 2.18f}; // Local -Z = forward, +X = right, +Y = up.
    Vec3 cabinHalfExtents{0.80f, 0.28f, 1.00f};
    Vec3 cabinOffset{0.0f, 0.56f, 0.18f};
    float centerOfMassOffsetY = -0.38f;
    float mass = 1350.0f;

    float wheelRadius = 0.38f;
    float wheelWidth = 0.28f;
    float wheelTrackHalf = 0.96f;
    float wheelBaseHalf = 1.38f;
    float wheelMountY = -0.04f;
    float suspensionMinLength = 0.12f;
    float suspensionMaxLength = 0.48f;
    float suspensionFrequency = 2.65f;
    float suspensionDamping = 0.78f;

    float maxSteerAngleRadians = 0.610865f; // ~35 degrees visual/physical front wheel angle.
    float maxEngineTorque = 780.0f;
    float frontBrakeTorque = 2800.0f;
    float rearBrakeTorque = 2200.0f;
    float handBrakeTorque = 2200.0f;
    float antiRollStiffness = 1400.0f;
    float maxPitchRollRadians = 1.186824f; // ~68 degrees anti-flip (prevents propping on 2 wheels on ramp edges).
    float frontLateralGrip = 2.10f;
    float rearLateralGrip = 2.25f;
};

struct VehicleWheelContact {
    bool grounded = false;
    Vec3 contactPosition{0.0f, 0.0f, 0.0f};
    Vec3 contactNormal{0.0f, 1.0f, 0.0f};
    float lateralSlip = 0.0f;
    float longitudinalSlip = 0.0f;
    float angularVelocity = 0.0f;
    float suspensionCompression = 0.0f; // [0..1]: 0 = full droop, 1 = full compression.
    float supportForce = 0.0f;          // Vertical suspension support force (N).
};

struct VehicleCollisionImpact {
    float impactSpeed = 0.0f;
    Vec3 contactPoint{0.0f, 0.0f, 0.0f};
};

struct VehicleTelemetry {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation = QuatIdentity();
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    float forwardSpeed = 0.0f;
    float speedKmh = 0.0f;
    int currentGear = 0;
    float engineRpm = 0.0f;
    bool anyWheelGrounded = false;
};

// RAII wheeled vehicle backed by Jolt VehicleConstraint + WheeledVehicleController.
// Must not outlive the Physics instance that created it.
// Wheel order: 0 = Front-Left, 1 = Front-Right, 2 = Rear-Left, 3 = Rear-Right.
class PhysicsVehicle final {
public:
    GCK_ENGINE_API ~PhysicsVehicle();

    PhysicsVehicle(const PhysicsVehicle&) = delete;
    PhysicsVehicle& operator=(const PhysicsVehicle&) = delete;

    GCK_ENGINE_API void SetDriverInput(float forward, float right, float brake, float handBrake);
    GCK_ENGINE_API Transform3D InterpolatedChassisTransform(float alpha) const noexcept;
    GCK_ENGINE_API Transform3D InterpolatedWheelTransform(std::size_t wheelIndex, float alpha) const noexcept;
    GCK_ENGINE_API VehicleTelemetry Telemetry() const noexcept;
    GCK_ENGINE_API VehicleWheelContact WheelContact(std::size_t wheelIndex) const noexcept;
    GCK_ENGINE_API std::optional<VehicleCollisionImpact> ConsumeCollisionImpact() noexcept;
    GCK_ENGINE_API BodyId ChassisBodyId() const noexcept;
    GCK_ENGINE_API void Teleport(Vec3 position, Quat rotation = QuatIdentity());

private:
    friend class Physics;
    struct Impl;
    explicit PhysicsVehicle(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

struct PhysicsSettings {
    Vec3 gravity{0.0f, -18.0f, 0.0f};
    float fixedTimeStep = 1.0f / 120.0f;
    std::uint32_t maxSubSteps = 6;
    std::uint32_t maxBodies = 2048;
    std::uint32_t maxBodyPairs = 4096;
    std::uint32_t maxContactConstraints = 2048;
    std::uint32_t tempAllocatorBytes = 8u * 1024u * 1024u;
    JobSystem* jobSystem = nullptr; // Optional shared engine JobSystem; nullptr uses a dedicated pool.
};

enum class RagdollJointType : std::uint8_t {
    SwingTwist = 0,
    Hinge = 1,
};

struct RagdollPartDesc {
    std::int32_t parentPartIndex = -1; // -1 for root; must be < this part's index (parent-before-child).
    RagdollJointType jointType = RagdollJointType::SwingTwist;
    float capsuleHalfHeight = 0.10f;
    float capsuleRadius = 0.08f;
    float mass = 6.0f;
    Vec3 bindPosition{0.0f, 0.0f, 0.0f}; // Ragdoll-local bind pose center in meters (+Y up).
    Quat bindRotation = QuatIdentity();
    Vec3 jointPosition{0.0f, 0.0f, 0.0f}; // Constraint pivot in ragdoll-local meters (ignored for root).
    Vec3 twistAxis{0.0f, 1.0f, 0.0f};     // Child Twist axis (SwingTwist) or Hinge axis (Hinge).
    Vec3 planeAxis{0.0f, 0.0f, 1.0f};     // Child Plane axis (SwingTwist) or Hinge Normal axis (Hinge).
    Vec3 parentTwistAxis{0.0f, 0.0f, 0.0f}; // Optional asymmetric cone center on parent (zero = use twistAxis).
    Vec3 parentPlaneAxis{0.0f, 0.0f, 0.0f}; // Optional plane axis on parent (zero = use planeAxis).
    float normalHalfConeRadians = 0.6f;
    float planeHalfConeRadians = 0.6f;
    float twistMinRadians = -0.5f;
    float twistMaxRadians = 0.5f;
    float hingeMinRadians = -0.05f;
    float hingeMaxRadians = 1.95f;
    float frictionTorque = 2.5f;
};

struct RagdollDesc {
    std::span<const RagdollPartDesc> parts;
    float friction = 0.72f;
    float restitution = 0.06f;
    float linearDamping = 0.12f;
    float angularDamping = 0.25f;
};

#ifndef NDEBUG
struct DebugColliderShape {
    enum class Type : std::uint8_t { Box, Sphere, Capsule, WireSegment };
    Type type = Type::Box;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation = QuatIdentity();
    // Box: halfExtents; Sphere: x=radius; Capsule: x=radius, y=halfCylinderHeight; WireSegment: endPoint.
    Vec3 params{0.5f, 0.5f, 0.5f};
    MotionType motionType = MotionType::Static;
    ColliderLayer layer = ColliderLayer::Default;
    bool isActive = true;
    bool isCharacter = false;
};
#endif

// RAII articulated physics ragdoll backed by JPH::Ragdoll + SwingTwistConstraint (PIMPL hides Jolt headers).
// Must not outlive the Physics instance that created it.
class PhysicsRagdoll final {
public:
    GCK_ENGINE_API ~PhysicsRagdoll();

    PhysicsRagdoll(const PhysicsRagdoll&) = delete;
    PhysicsRagdoll& operator=(const PhysicsRagdoll&) = delete;

    GCK_ENGINE_API void Activate(std::span<const Transform3D> initialPartWorldTransforms,
        Vec3 initialLinearVelocity = {});
    GCK_ENGINE_API void Deactivate();
    GCK_ENGINE_API bool IsActive() const noexcept;
    GCK_ENGINE_API std::size_t PartCount() const noexcept;

    GCK_ENGINE_API void AddImpulse(Vec3 impulse);
    GCK_ENGINE_API void AddPartImpulse(std::size_t partIndex, Vec3 impulse, Vec3 worldPoint);
    GCK_ENGINE_API void AddImpulseAtWorldPoint(Vec3 impulse, Vec3 worldPoint);

    // Copies current (or interpolated) world transforms into caller-owned storage (zero heap allocations).
    GCK_ENGINE_API void ReadPartWorldTransforms(std::span<Transform3D> outTransforms,
        float alpha = 1.0f) const noexcept;
    GCK_ENGINE_API Vec3 RootPosition(float alpha = 1.0f) const noexcept;

private:
    friend class Physics;
    struct Impl;
    explicit PhysicsRagdoll(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

// RAII wrapper around Jolt Physics keeping Jolt headers private to Physics.cpp.
class Physics final {
public:
    GCK_ENGINE_API static std::unique_ptr<Physics> Create(const PhysicsSettings& settings = {});
    GCK_ENGINE_API ~Physics();

    Physics(const Physics&) = delete;
    Physics& operator=(const Physics&) = delete;

    // Creates a box, sphere, or convex hull rigid body from the object's Transform3D and attaches a RigidBody extension.
    GCK_ENGINE_API BodyId AddBox(Object3D& object, const BoxColliderDesc& desc);
    GCK_ENGINE_API BodyId AddSphere(Object3D& object, const SphereColliderDesc& desc);
    GCK_ENGINE_API BodyId AddConvexHull(Object3D& object, const ConvexHullColliderDesc& desc);
    // ECS-friendly overloads creating rigid bodies directly from a Transform3D without Object3D.
    GCK_ENGINE_API BodyId AddBox(const Transform3D& transform, const BoxColliderDesc& desc);
    GCK_ENGINE_API BodyId AddSphere(const Transform3D& transform, const SphereColliderDesc& desc);
    GCK_ENGINE_API BodyId AddConvexHull(const Transform3D& transform, const ConvexHullColliderDesc& desc);
    // Creates a static Jolt HeightFieldShape collider body covering an N x N sample grid.
    GCK_ENGINE_API BodyId AddHeightField(const HeightFieldColliderDesc& desc);
    GCK_ENGINE_API void RemoveBody(BodyId id);
    GCK_ENGINE_API void RemoveBody(Object3D& object);

    GCK_ENGINE_API void SetBodyTransform(BodyId id, Vec3 position, Quat rotation,
        Vec3 linearVelocity = {}, Vec3 angularVelocity = {});
    GCK_ENGINE_API bool TryGetBodyVelocity(BodyId id, Vec3& outLinearVelocity, Vec3& outAngularVelocity) const noexcept;
    GCK_ENGINE_API void ActivateBodiesInBounds(Vec3 boundsMin, Vec3 boundsMax);
    GCK_ENGINE_API void AddImpulse(BodyId id, Vec3 impulse);
    GCK_ENGINE_API void AddImpulseAtPoint(BodyId id, Vec3 impulse, Vec3 worldPoint);

    GCK_ENGINE_API std::optional<RaycastHit> Raycast(Vec3 origin, Vec3 direction, float maxDistance,
        BodyId ignoreBody = {}, bool hitSensors = true) const noexcept;
    GCK_ENGINE_API std::unique_ptr<PhysicsCharacter> CreateCharacter(const CharacterPhysicsDesc& desc);
    GCK_ENGINE_API std::unique_ptr<PhysicsVehicle> CreateVehicle(const VehicleDesc& desc);
    GCK_ENGINE_API std::unique_ptr<PhysicsRagdoll> CreateRagdoll(const RagdollDesc& desc);

    GCK_ENGINE_API void OptimizeBroadPhase();
    GCK_ENGINE_API void Step(float deltaTime, const std::function<void(float)>& onFixedStep = {});
    GCK_ENGINE_API float InterpolationAlpha() const noexcept;
    GCK_ENGINE_API bool TryGetInterpolatedTransform(BodyId id, Vec3& outPosition, Quat& outRotation) const noexcept;
    GCK_ENGINE_API void SyncToObjects(std::span<Object3D> objects) const noexcept;

    GCK_ENGINE_API std::uint32_t BodyCount() const noexcept;
    GCK_ENGINE_API std::uint32_t ActiveBodyCount() const noexcept;

#ifndef NDEBUG
    GCK_ENGINE_API void CollectDebugColliders(std::vector<DebugColliderShape>& outShapes,
        Vec3 cameraPos, float maxDistance = 120.0f) const;
    GCK_ENGINE_API static const Physics* ActiveDebugInstance() noexcept;
#endif

private:
    friend class PhysicsCharacter;
    friend class PhysicsRagdoll;
    friend class PhysicsVehicle;
    struct Impl;
    explicit Physics(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace gck
