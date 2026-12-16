#pragma once

#include "Export.hpp"
#include "core/Input.hpp"
#include "core/Math3D.hpp"
#include "mid/Camera3D.hpp"
#include "mid/Physics.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace gck {

struct CharacterControllerConfig {
    // Capsule collision dimensions (origin at feet)
    float radius = 0.35f;
    float standingHeight = 1.80f;
    float crouchHeight = 1.05f;
    float standingEyeHeight = 1.62f;
    float crouchEyeHeight = 0.92f;
    float eyeHeightLerpSpeed = 14.0f;

    // Movement & platforming feel
    float walkSpeed = 5.4f;
    float sprintSpeed = 8.8f;
    float crouchSpeed = 2.8f;
    float groundAcceleration = 42.0f;
    float groundDeceleration = 36.0f;
    float airAcceleration = 13.0f;
    float jumpSpeed = 6.8f;
    float gravity = 18.0f;
    float coyoteTime = 0.10f;
    float jumpBufferTime = 0.10f;

    // Directional dash (Alt) with recharging charges
    float dashSpeed = 19.5f;
    float dashDuration = 0.18f;
    float dashEndSpeed = 7.2f;
    int dashMaxCharges = 2;
    float dashRechargeTime = 1.40f;
    float dashBufferTime = 0.10f;

    // Slopes, stairs & dynamic body interaction
    float maxSlopeRadians = 0.785398f; // 45 degrees
    float maxStepHeight = 0.42f;
    float stickToFloorDistance = 0.45f;
    float mass = 75.0f;
    float maxPushStrength = 260.0f;
    bool allowClimbDynamicBodies = true;
    float dynamicStandableMinMass = 0.0f;

    // Opt-in parkour mechanics (slide, wall-run, wall-jump)
    bool enableParkour = false;
    float slideMinEntrySpeed = 7.5f;
    float slideInitialSpeed = 15.2f;
    float slideMinSpeed = 4.6f;
    float slideDuration = 0.68f;
    float slideFriction = 11.5f;
    float slideSteerRate = 2.6f;
    float slideEyeHeight = 0.68f;
    float slideCooldown = 0.26f;
    float wallDetectDistance = 0.72f;
    float wallRunMinSpeed = 4.5f;
    float wallRunSpeed = 12.2f;
    float wallRunMaxDuration = 1.15f;
    float wallRunGravity = 3.2f;
    float wallJumpUpSpeed = 8.4f;
    float wallJumpAwaySpeed = 8.6f;
    float wallJumpForwardSpeed = 10.8f;
    float wallReattachCooldown = 0.24f;

    // Look controls
    float mouseSensitivity = 0.0022f;
    float keyTurnSpeed = 2.0f;
    float maxPitchRadians = 1.48f;
};

// First-person character controller built on PhysicsCharacter (Jolt CharacterVirtual).
// Handles mouselook + keyboard fallback, WASD movement, sprint, crouch with ceiling check,
// coyote-time & buffered jumping, stairs/slopes, dynamic body pushing, and Camera3D sync.
class CharacterController final {
public:
    GCK_ENGINE_API CharacterController(Physics& physics, Vec3 spawnFeetPosition, float initialYawRadians = 0.0f,
        float initialPitchRadians = 0.0f, const CharacterControllerConfig& config = {});
    ~CharacterController() = default;

    CharacterController(const CharacterController&) = delete;
    CharacterController& operator=(const CharacterController&) = delete;

    // 1. Call once per render frame for zero-latency mouselook & input latching.
    GCK_ENGINE_API void UpdateInput(const InputState& input, bool mouselookEnabled, float deltaTime,
        float sensitivityScale = 1.0f);
    // 2. Call inside Physics::Step's fixed-timestep callback for lockstep rigid-body pushing.
    GCK_ENGINE_API void FixedUpdate(float fixedDeltaTime);
    // 3. Call after Physics::Step to sync interpolated eye position & look angles to Camera3D.
    GCK_ENGINE_API void SyncCamera(Camera3D& camera, float interpolationAlpha, float deltaTime);
    GCK_ENGINE_API void Teleport(Vec3 feetPosition, float yawRadians, float pitchRadians, Camera3D& camera);

    Vec3 FeetPosition() const noexcept { return lastState_.position; }
    Vec3 EyePosition() const noexcept {
        return {lastState_.position.x, lastState_.position.y + currentEyeHeight_, lastState_.position.z};
    }
    Vec3 Velocity() const noexcept { return lastState_.velocity; }
    GCK_ENGINE_API float HorizontalSpeed() const noexcept;
    float YawRadians() const noexcept { return yawRadians_; }
    float PitchRadians() const noexcept { return pitchRadians_; }
    CharacterGroundState GroundState() const noexcept { return lastState_.groundState; }
    bool IsGrounded() const noexcept { return lastState_.groundState == CharacterGroundState::OnGround; }
    bool IsOnSteepSlope() const noexcept { return lastState_.groundState == CharacterGroundState::OnSteepGround; }
    bool IsCrouched() const noexcept { return lastState_.crouched; }
    bool IsSprinting() const noexcept { return sprinting_; }
    bool IsSliding() const noexcept { return sliding_; }
    float SlideProgress() const noexcept {
        return (sliding_ && config_.slideDuration > 1e-4f)
            ? (1.0f - std::clamp(slideTimer_ / config_.slideDuration, 0.0f, 1.0f))
            : 0.0f;
    }
    bool IsWallRunning() const noexcept { return wallRunning_; }
    float WallRunSide() const noexcept { return wallRunning_ ? wallRunSide_ : 0.0f; }
    Vec3 WallNormal() const noexcept { return wallRunNormal_; }
    bool ConsumeWallJumpTriggered() noexcept { return std::exchange(wallJumpTriggered_, false); }
    bool ConsumeSlideTriggered() noexcept { return std::exchange(slideTriggered_, false); }
    bool IsDashing() const noexcept { return dashTimer_ > 0.0f; }
    float DashProgress() const noexcept {
        return (dashTimer_ > 0.0f && config_.dashDuration > 1e-4f)
            ? (1.0f - std::clamp(dashTimer_ / config_.dashDuration, 0.0f, 1.0f))
            : 0.0f;
    }
    float DashLateralSign() const noexcept { return dashLateralSign_; }
    Vec3 DashDirection() const noexcept { return dashDir_; }
    int DashCharges() const noexcept { return dashCharges_; }
    int DashMaxCharges() const noexcept { return std::max(config_.dashMaxCharges, 1); }
    float DashRechargeFraction() const noexcept {
        if (dashCharges_ >= DashMaxCharges()) {
            return 1.0f;
        }
        return std::clamp(dashRechargeTimer_ / std::max(config_.dashRechargeTime, 1e-4f), 0.0f, 1.0f);
    }
    bool ConsumeDashTriggered() noexcept { return std::exchange(dashTriggered_, false); }
    void SetMoveSpeedScale(float scale) noexcept { moveSpeedScale_ = std::clamp(scale, 0.2f, 2.5f); }
    float MoveSpeedScale() const noexcept { return moveSpeedScale_; }
    Vec3 MoveInput() const noexcept { return moveInput_; }

private:
    CharacterControllerConfig config_{};
    const Physics* physics_ = nullptr;
    std::unique_ptr<PhysicsCharacter> character_;
    CharacterPhysicsState lastState_{};

    float yawRadians_ = 0.0f;
    float pitchRadians_ = 0.0f;
    float currentEyeHeight_ = 1.62f;
    float coyoteTimer_ = 0.0f;
    float jumpBufferTimer_ = 0.0f;
    Vec3 moveInput_{0.0f, 0.0f, 0.0f};
    Vec3 lastForwardXZ_{0.0f, 0.0f, -1.0f};
    Vec3 lastRightXZ_{1.0f, 0.0f, 0.0f};
    Vec3 dashDir_{0.0f, 0.0f, -1.0f};
    float dashTimer_ = 0.0f;
    float dashBufferTimer_ = 0.0f;
    float dashRechargeTimer_ = 0.0f;
    float dashLateralSign_ = 0.0f;
    int dashCharges_ = 2;
    bool dashTriggered_ = false;
    bool wantSprint_ = false;
    bool wantCrouch_ = false;
    bool holdControl_ = false;
    bool prevHoldControl_ = false;
    bool holdJump_ = false;
    bool prevHoldJump_ = false;
    bool crouchToggled_ = false;
    bool sprinting_ = false;
    float moveSpeedScale_ = 1.0f;

    // Parkour runtime state
    bool sliding_ = false;
    bool slideFromControl_ = false;
    bool slideTriggered_ = false;
    float slideTimer_ = 0.0f;
    float slideCooldownTimer_ = 0.0f;
    float slideBufferTimer_ = 0.0f;
    float slideSpeed_ = 0.0f;
    Vec3 slideDir_{0.0f, 0.0f, -1.0f};

    bool wallRunning_ = false;
    bool wallJumpTriggered_ = false;
    float wallRunSide_ = 0.0f;
    float wallRunTimer_ = 0.0f;
    float wallReattachTimer_ = 0.0f;
    Vec3 wallRunNormal_{0.0f, 0.0f, 0.0f};
    Vec3 lastWallNormal_{0.0f, 0.0f, 0.0f};
};

} // namespace gck
