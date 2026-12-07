#include "mid/CharacterController.hpp"

#include <algorithm>
#include <cmath>

namespace gck {
namespace {

Vec3 MoveTowardsXZ(Vec3 current, Vec3 target, float maxDelta) noexcept {
    const float dx = target.x - current.x;
    const float dz = target.z - current.z;
    const float distSq = dx * dx + dz * dz;
    if (distSq <= maxDelta * maxDelta || distSq <= 1e-12f) {
        return {target.x, current.y, target.z};
    }
    const float scale = maxDelta / std::sqrt(distSq);
    return {current.x + dx * scale, current.y, current.z + dz * scale};
}

} // namespace

CharacterController::CharacterController(Physics& physics, Vec3 spawnFeetPosition, float initialYawRadians,
    float initialPitchRadians, const CharacterControllerConfig& config)
    : config_(config),
      yawRadians_(initialYawRadians),
      pitchRadians_(std::clamp(initialPitchRadians, -config.maxPitchRadians, config.maxPitchRadians)),
      currentEyeHeight_(config.standingEyeHeight),
      dashCharges_(std::max(config.dashMaxCharges, 1)) {
    const CharacterPhysicsDesc physDesc{
        .position = spawnFeetPosition,
        .radius = config_.radius,
        .standingHeight = config_.standingHeight,
        .crouchHeight = config_.crouchHeight,
        .maxSlopeRadians = config_.maxSlopeRadians,
        .maxStepHeight = config_.maxStepHeight,
        .stickToFloorDistance = config_.stickToFloorDistance,
        .mass = config_.mass,
        .maxPushStrength = config_.maxPushStrength,
    };
    character_ = physics.CreateCharacter(physDesc);
    lastState_ = character_->State();
}

void CharacterController::Teleport(Vec3 feetPosition, float yawRadians, float pitchRadians, Camera3D& camera) {
    crouchToggled_ = false;
    wantCrouch_ = false;
    wantSprint_ = false;
    moveInput_ = {0.0f, 0.0f, 0.0f};
    sprinting_ = false;
    coyoteTimer_ = 0.0f;
    jumpBufferTimer_ = 0.0f;
    dashTimer_ = 0.0f;
    dashBufferTimer_ = 0.0f;
    dashRechargeTimer_ = 0.0f;
    dashLateralSign_ = 0.0f;
    dashCharges_ = std::max(config_.dashMaxCharges, 1);
    dashTriggered_ = false;
    dashDir_ = {std::sin(yawRadians), 0.0f, -std::cos(yawRadians)};
    lastForwardXZ_ = dashDir_;
    lastRightXZ_ = {std::cos(yawRadians), 0.0f, std::sin(yawRadians)};
    character_->SetCrouched(false);
    character_->Teleport(feetPosition);
    lastState_ = character_->State();
    yawRadians_ = yawRadians;
    pitchRadians_ = std::clamp(pitchRadians, -config_.maxPitchRadians, config_.maxPitchRadians);
    currentEyeHeight_ = config_.standingEyeHeight;
    SyncCamera(camera, 1.0f, 0.0f);
}

float CharacterController::HorizontalSpeed() const noexcept {
    return std::sqrt(lastState_.velocity.x * lastState_.velocity.x +
        lastState_.velocity.z * lastState_.velocity.z);
}

void CharacterController::UpdateInput(const InputState& input, bool mouselookEnabled, float deltaTime,
    float sensitivityScale) {
    // 1. Native-framerate look rotation: Raw Input mouse delta (when locked) + arrow key fallback.
    if (mouselookEnabled) {
        const MousePosition delta = input.MouseDelta();
        const float sens = config_.mouseSensitivity * std::max(sensitivityScale, 0.05f);
        yawRadians_ += delta.x * sens;
        pitchRadians_ -= delta.y * sens;
    }
    if (deltaTime > 0.0f) {
        if (input.IsDown(Key::Left)) {
            yawRadians_ -= config_.keyTurnSpeed * deltaTime;
        }
        if (input.IsDown(Key::Right)) {
            yawRadians_ += config_.keyTurnSpeed * deltaTime;
        }
        if (input.IsDown(Key::Up)) {
            pitchRadians_ += config_.keyTurnSpeed * deltaTime;
        }
        if (input.IsDown(Key::Down)) {
            pitchRadians_ -= config_.keyTurnSpeed * deltaTime;
        }
    }
    pitchRadians_ = std::clamp(pitchRadians_, -config_.maxPitchRadians, config_.maxPitchRadians);

    // 2. Latch discrete button presses (jump buffer & crouch toggle) so no press is missed between ticks.
    if (input.WasPressed(Key::C)) {
        crouchToggled_ = !crouchToggled_;
    }
    wantCrouch_ = input.IsDown(Key::Control) || crouchToggled_;

    if (input.WasPressed(Key::Space)) {
        jumpBufferTimer_ = config_.jumpBufferTime;
    }
    if (input.WasPressed(Key::Alt)) {
        dashBufferTimer_ = config_.dashBufferTime;
    }

    // 3. Horizontal movement intent in world XZ aligned with current yaw.
    const Vec3 flatForward{std::sin(yawRadians_), 0.0f, -std::cos(yawRadians_)};
    const Vec3 flatRight{std::cos(yawRadians_), 0.0f, std::sin(yawRadians_)};
    lastForwardXZ_ = flatForward;
    lastRightXZ_ = flatRight;
    Vec3 rawMove{0.0f, 0.0f, 0.0f};
    if (input.IsDown(Key::W)) {
        rawMove += flatForward;
    }
    if (input.IsDown(Key::S)) {
        rawMove -= flatForward;
    }
    if (input.IsDown(Key::D)) {
        rawMove += flatRight;
    }
    if (input.IsDown(Key::A)) {
        rawMove -= flatRight;
    }
    moveInput_ = LengthSq(rawMove) > 1e-6f ? Normalize(rawMove, {}) : Vec3{0.0f, 0.0f, 0.0f};
    wantSprint_ = input.IsDown(Key::Shift);
}

void CharacterController::FixedUpdate(float fixedDeltaTime) {
    if (fixedDeltaTime <= 0.0f) {
        return;
    }

    // 1. Recharge & trigger directional dash (Alt) and apply crouch stance (standing checks headroom).
    const int maxCharges = std::max(config_.dashMaxCharges, 1);
    if (dashCharges_ < maxCharges) {
        const float rechargeDur = std::max(config_.dashRechargeTime, 1e-4f);
        dashRechargeTimer_ += fixedDeltaTime;
        while (dashRechargeTimer_ >= rechargeDur && dashCharges_ < maxCharges) {
            dashRechargeTimer_ -= rechargeDur;
            ++dashCharges_;
        }
        if (dashCharges_ >= maxCharges) {
            dashRechargeTimer_ = 0.0f;
        }
    } else {
        dashRechargeTimer_ = 0.0f;
    }

    const bool hasMoveInput = LengthSq(moveInput_) > 1e-6f;
    bool startingDash = false;
    if (dashBufferTimer_ > 0.0f) {
        if (dashTimer_ <= 0.0f && dashCharges_ > 0) {
            --dashCharges_;
            dashBufferTimer_ = 0.0f;
            dashDir_ = hasMoveInput ? moveInput_ : lastForwardXZ_;
            dashLateralSign_ = std::clamp(Dot(dashDir_, lastRightXZ_), -1.0f, 1.0f);
            dashTimer_ = config_.dashDuration;
            dashTriggered_ = true;
            startingDash = true;
        } else {
            dashBufferTimer_ = std::max(0.0f, dashBufferTimer_ - fixedDeltaTime);
        }
    }

    if (wantCrouch_ && !startingDash && dashTimer_ <= 0.0f) {
        character_->SetCrouched(true);
    } else if (lastState_.crouched) {
        if (character_->SetCrouched(false)) {
            crouchToggled_ = false;
        }
    }

    const CharacterPhysicsState state = character_->State();
    const bool onGround = state.groundState == CharacterGroundState::OnGround;
    const bool onSteep = state.groundState == CharacterGroundState::OnSteepGround;

    // 2. Coyote time & buffered jump countdowns in fixed physics time.
    if (onGround) {
        coyoteTimer_ = config_.coyoteTime;
    } else {
        coyoteTimer_ = std::max(0.0f, coyoteTimer_ - fixedDeltaTime);
    }

    Vec3 velocity = state.velocity;
    bool dashingThisStep = false;
    if (dashTimer_ > 0.0f) {
        dashingThisStep = true;
        sprinting_ = false;
        const float dur = std::max(config_.dashDuration, 1e-4f);
        const float t = std::clamp(dashTimer_ / dur, 0.0f, 1.0f);
        const float dashSpeed = config_.dashEndSpeed + (config_.dashSpeed - config_.dashEndSpeed) * std::sqrt(t);
        velocity.x = dashDir_.x * dashSpeed + (onGround ? state.groundVelocity.x : 0.0f);
        velocity.z = dashDir_.z * dashSpeed + (onGround ? state.groundVelocity.z : 0.0f);
        dashTimer_ = std::max(0.0f, dashTimer_ - fixedDeltaTime);
    } else {
        sprinting_ = hasMoveInput && !state.crouched && wantSprint_;
        const float maxSpeed = (state.crouched ? config_.crouchSpeed
            : (sprinting_ ? config_.sprintSpeed : config_.walkSpeed)) * moveSpeedScale_;
        const Vec3 targetHoriz = moveInput_ * maxSpeed;

        if (onGround) {
            const Vec3 relVel = velocity - state.groundVelocity;
            const float rate = hasMoveInput ? config_.groundAcceleration : config_.groundDeceleration;
            Vec3 nextRel = MoveTowardsXZ(relVel, targetHoriz, rate * fixedDeltaTime);
            nextRel.y = 0.0f;
            velocity = state.groundVelocity + nextRel;
        } else if (hasMoveInput) {
            velocity = MoveTowardsXZ(velocity, targetHoriz, config_.airAcceleration * fixedDeltaTime);
        }
    }

    if (onSteep) {
        velocity = character_->CancelVelocityTowardsSteepSlopes(velocity);
    }

    // 3. Execute buffered jump if within coyote window, otherwise apply dash glide or gravity.
    if (jumpBufferTimer_ > 0.0f && coyoteTimer_ > 0.0f) {
        velocity.y = config_.jumpSpeed + std::max(state.groundVelocity.y, 0.0f);
        coyoteTimer_ = 0.0f;
        jumpBufferTimer_ = 0.0f;
    } else {
        jumpBufferTimer_ = std::max(0.0f, jumpBufferTimer_ - fixedDeltaTime);
        if (dashingThisStep && !onGround) {
            velocity.y = std::max(velocity.y - config_.gravity * 0.25f * fixedDeltaTime, -1.5f);
        } else {
            velocity.y -= config_.gravity * fixedDeltaTime;
        }
    }

    // 4. Step Jolt CharacterVirtual in exact 1-to-1 lockstep with PhysicsSystem::Update.
    character_->Update(velocity, fixedDeltaTime);
    lastState_ = character_->State();
}

void CharacterController::SyncCamera(Camera3D& camera, float interpolationAlpha, float deltaTime) {
    const float targetEyeHeight = lastState_.crouched ? config_.crouchEyeHeight : config_.standingEyeHeight;
    if (deltaTime > 0.0f) {
        const float alpha = 1.0f - std::exp(-config_.eyeHeightLerpSpeed * deltaTime);
        currentEyeHeight_ += (targetEyeHeight - currentEyeHeight_) * alpha;
    }
    const Vec3 feet = character_->InterpolatedPosition(interpolationAlpha);
    camera.position = {feet.x, feet.y + currentEyeHeight_, feet.z};
    camera.yawRadians = yawRadians_;
    camera.pitchRadians = pitchRadians_;
}

} // namespace gck
