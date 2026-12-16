#include "mid/CharacterController.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace gck {
namespace {

float WrapAnglePi(float radians) noexcept {
    constexpr float kPi = std::numbers::pi_v<float>;
    constexpr float kTwoPi = 2.0f * kPi;
    float wrapped = std::fmod(radians + kPi, kTwoPi);
    if (wrapped < 0.0f) {
        wrapped += kTwoPi;
    }
    return wrapped - kPi;
}

} // namespace

CharacterController::CharacterController(Physics& physics, Vec3 spawnFeetPosition, float initialYawRadians,
    float initialPitchRadians, const CharacterControllerConfig& config)
    : config_(config),
      physics_(&physics),
      yawRadians_(WrapAnglePi(initialYawRadians)),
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
        .allowClimbDynamicBodies = config_.allowClimbDynamicBodies,
        .dynamicStandableMinMass = config_.dynamicStandableMinMass,
    };
    character_ = physics.CreateCharacter(physDesc);
    lastState_ = character_->State();
}

void CharacterController::Teleport(Vec3 feetPosition, float yawRadians, float pitchRadians, Camera3D& camera) {
    crouchToggled_ = false;
    wantCrouch_ = false;
    holdControl_ = false;
    prevHoldControl_ = false;
    holdJump_ = false;
    prevHoldJump_ = false;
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
    sliding_ = false;
    slideFromControl_ = false;
    slideTriggered_ = false;
    slideTimer_ = 0.0f;
    slideCooldownTimer_ = 0.0f;
    slideBufferTimer_ = 0.0f;
    slideSpeed_ = 0.0f;
    wallRunning_ = false;
    wallJumpTriggered_ = false;
    wallRunSide_ = 0.0f;
    wallRunTimer_ = 0.0f;
    wallReattachTimer_ = 0.0f;
    wallRunNormal_ = {};
    lastWallNormal_ = {};
    dashDir_ = {std::sin(yawRadians), 0.0f, -std::cos(yawRadians)};
    lastForwardXZ_ = dashDir_;
    lastRightXZ_ = {std::cos(yawRadians), 0.0f, std::sin(yawRadians)};
    character_->Teleport(feetPosition);
    character_->SetCrouched(false);
    lastState_ = character_->State();
    yawRadians_ = WrapAnglePi(yawRadians);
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
    yawRadians_ = WrapAnglePi(yawRadians_);
    pitchRadians_ = std::clamp(pitchRadians_, -config_.maxPitchRadians, config_.maxPitchRadians);

    // 2. Latch discrete button presses (jump buffer, slide buffer, & crouch toggle) so no press is missed between ticks.
    const bool cPressed = input.WasPressed(Key::C);
    holdControl_ = input.IsDown(Key::Control);
    const bool ctrlPressed = input.WasPressed(Key::Control) || (holdControl_ && !prevHoldControl_);
    prevHoldControl_ = holdControl_;
    holdJump_ = input.IsDown(Key::Space);
    const bool spacePressed = input.WasPressed(Key::Space) || (holdJump_ && !prevHoldJump_);
    prevHoldJump_ = holdJump_;

    if (ctrlPressed || cPressed) {
        if (sliding_ && cPressed) {
            sliding_ = false;
            slideTimer_ = 0.0f;
            crouchToggled_ = false;
        } else {
            slideBufferTimer_ = 0.14f;
            slideFromControl_ = ctrlPressed && !cPressed;
        }
    }
    if (cPressed && !sliding_) {
        crouchToggled_ = !crouchToggled_;
    }
    wantCrouch_ = holdControl_ || crouchToggled_;

    if (spacePressed) {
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
    if (slideCooldownTimer_ > 0.0f) {
        slideCooldownTimer_ = std::max(0.0f, slideCooldownTimer_ - fixedDeltaTime);
    }
    if (slideBufferTimer_ > 0.0f) {
        slideBufferTimer_ = std::max(0.0f, slideBufferTimer_ - fixedDeltaTime);
    }
    if (wallReattachTimer_ > 0.0f) {
        wallReattachTimer_ = std::max(0.0f, wallReattachTimer_ - fixedDeltaTime);
    }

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
            sliding_ = false;
            wallRunning_ = false;
        } else {
            dashBufferTimer_ = std::max(0.0f, dashBufferTimer_ - fixedDeltaTime);
        }
    }

    const CharacterPhysicsState preState = character_->State();
    const bool preOnGround = preState.groundState == CharacterGroundState::OnGround;
    const float preHorizSpeed = std::hypot(preState.velocity.x, preState.velocity.z);

    if (config_.enableParkour && preOnGround && !sliding_ && slideCooldownTimer_ <= 0.0f &&
        dashTimer_ <= 0.0f && slideBufferTimer_ > 0.0f &&
        (preHorizSpeed >= config_.slideMinEntrySpeed || (wantSprint_ && hasMoveInput))) {
        sliding_ = true;
        slideTriggered_ = true;
        slideBufferTimer_ = 0.0f;
        slideTimer_ = config_.slideDuration;
        crouchToggled_ = false;
        const Vec3 velDir = Normalize({preState.velocity.x, 0.0f, preState.velocity.z}, {});
        slideDir_ = (preHorizSpeed > 1.5f) ? velDir : (hasMoveInput ? moveInput_ : lastForwardXZ_);
        slideSpeed_ = std::max(preHorizSpeed + 3.2f, config_.slideInitialSpeed);
        character_->SetCrouched(true);
    }

    if (sliding_) {
        const bool crouchReleased = slideFromControl_ && !holdControl_;
        if (!preOnGround || crouchReleased || slideTimer_ <= 0.0f || slideSpeed_ < config_.slideMinSpeed) {
            sliding_ = false;
            slideTimer_ = 0.0f;
            slideCooldownTimer_ = config_.slideCooldown;
        } else {
            character_->SetCrouched(true);
        }
    } else if (wantCrouch_ && !startingDash && dashTimer_ <= 0.0f) {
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
        wallRunning_ = false;
        wallRunTimer_ = 0.0f;
        wallRunSide_ = 0.0f;
        lastWallNormal_ = {};
        wallReattachTimer_ = 0.0f;
    } else {
        coyoteTimer_ = std::max(0.0f, coyoteTimer_ - fixedDeltaTime);
    }

    // Detect nearby vertical static walls when airborne for Wall-Run and Wall-Jump.
    bool hasNearbyWall = false;
    Vec3 detectedWallNormal{};
    float detectedWallSide = 0.0f;
    if (config_.enableParkour && !onGround && physics_ != nullptr && dashTimer_ <= 0.0f) {
        const Vec3 rayOrigin{state.position.x, state.position.y + 1.05f, state.position.z};
        const std::array<Vec3, 4> probeDirs{{
            {-lastRightXZ_.x, 0.0f, -lastRightXZ_.z},
            { lastRightXZ_.x, 0.0f,  lastRightXZ_.z},
            Normalize(lastForwardXZ_ - lastRightXZ_, lastForwardXZ_),
            Normalize(lastForwardXZ_ + lastRightXZ_, lastForwardXZ_),
        }};
        float bestDist = config_.wallDetectDistance + 1.0f;
        for (const Vec3& pDir : probeDirs) {
            const auto hit = physics_->Raycast(rayOrigin, pDir, config_.wallDetectDistance, {}, false);
            if (!hit || hit->motionType != MotionType::Static || std::abs(hit->normal.y) >= 0.25f) {
                continue;
            }
            const Vec3 flatNorm = Normalize({hit->normal.x, 0.0f, hit->normal.z}, {});
            if (LengthSq(flatNorm) < 0.5f) {
                continue;
            }
            if (wallReattachTimer_ > 0.0f && Dot(flatNorm, lastWallNormal_) > 0.75f) {
                continue;
            }
            if (hit->distance < bestDist) {
                bestDist = hit->distance;
                hasNearbyWall = true;
                detectedWallNormal = flatNorm;
                detectedWallSide = (Dot(flatNorm, lastRightXZ_) > 0.0f) ? -1.0f : 1.0f;
            }
        }
    }

    Vec3 velocity = state.velocity;
    bool dashingThisStep = false;
    if (dashTimer_ > 0.0f) {
        dashingThisStep = true;
        sprinting_ = false;
        wallRunning_ = false;
        const float dur = std::max(config_.dashDuration, 1e-4f);
        const float t = std::clamp(dashTimer_ / dur, 0.0f, 1.0f);
        const float dashSpeed = config_.dashEndSpeed + (config_.dashSpeed - config_.dashEndSpeed) * std::sqrt(t);
        velocity.x = dashDir_.x * dashSpeed + (onGround ? state.groundVelocity.x : 0.0f);
        velocity.z = dashDir_.z * dashSpeed + (onGround ? state.groundVelocity.z : 0.0f);
        dashTimer_ = std::max(0.0f, dashTimer_ - fixedDeltaTime);
    } else if (sliding_) {
        sprinting_ = false;
        if (hasMoveInput) {
            const float steerAlpha = 1.0f - std::exp(-config_.slideSteerRate * fixedDeltaTime);
            slideDir_ = Normalize(slideDir_ + moveInput_ * steerAlpha, slideDir_);
        }
        slideSpeed_ = std::max(0.0f, slideSpeed_ - config_.slideFriction * fixedDeltaTime);
        slideTimer_ = std::max(0.0f, slideTimer_ - fixedDeltaTime);
        const float curSpd = slideSpeed_ * moveSpeedScale_;
        velocity.x = slideDir_.x * curSpd + state.groundVelocity.x;
        velocity.z = slideDir_.z * curSpd + state.groundVelocity.z;
    } else {
        const float horizSpd = std::hypot(velocity.x, velocity.z);
        const bool canEngageWallRun = hasNearbyWall && wallRunTimer_ < config_.wallRunMaxDuration &&
            (horizSpd >= config_.wallRunMinSpeed || (hasMoveInput && (wantSprint_ || holdJump_)));

        if (canEngageWallRun) {
            const bool wasWallRunning = wallRunning_;
            wallRunning_ = true;
            wallRunNormal_ = detectedWallNormal;
            wallRunSide_ = detectedWallSide;
            wallRunTimer_ += fixedDeltaTime;
            sprinting_ = false;

            Vec3 wallTangent = Cross({0.0f, 1.0f, 0.0f}, wallRunNormal_);
            if (Dot(wallTangent, lastForwardXZ_) < 0.0f) {
                wallTangent = -wallTangent;
            }
            wallTangent = Normalize(wallTangent, lastForwardXZ_);

            const float runSpeed = std::max(horizSpd, config_.wallRunSpeed) * moveSpeedScale_;
            velocity.x = wallTangent.x * runSpeed - wallRunNormal_.x * 1.25f;
            velocity.z = wallTangent.z * runSpeed - wallRunNormal_.z * 1.25f;
            if (!wasWallRunning) {
                velocity.y = std::clamp(velocity.y, 1.85f, 2.8f);
            }
        } else {
            if (wallRunning_) {
                wallRunning_ = false;
            }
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
    }

    if (onSteep) {
        velocity = character_->CancelVelocityTowardsSteepSlopes(velocity);
    }

    // 3. Execute buffered jump (ground/coyote or parkour wall-jump), otherwise apply wall-run/dash/normal gravity.
    if (jumpBufferTimer_ > 0.0f && coyoteTimer_ > 0.0f) {
        if (sliding_) {
            sliding_ = false;
            slideTimer_ = 0.0f;
            slideCooldownTimer_ = config_.slideCooldown;
            velocity.x *= 1.06f;
            velocity.z *= 1.06f;
        }
        velocity.y = config_.jumpSpeed + std::max(state.groundVelocity.y, 0.0f);
        coyoteTimer_ = 0.0f;
        jumpBufferTimer_ = 0.0f;
    } else if (config_.enableParkour && jumpBufferTimer_ > 0.0f && (wallRunning_ || hasNearbyWall)) {
        const Vec3 awayDir = wallRunning_ ? wallRunNormal_ : detectedWallNormal;
        Vec3 alongDir = Cross({0.0f, 1.0f, 0.0f}, awayDir);
        if (Dot(alongDir, lastForwardXZ_) < 0.0f) {
            alongDir = -alongDir;
        }
        alongDir = Normalize(alongDir, lastForwardXZ_);
        const float fwdProj = std::max(Dot(velocity, alongDir), config_.wallJumpForwardSpeed) * moveSpeedScale_;
        velocity.x = awayDir.x * config_.wallJumpAwaySpeed + alongDir.x * fwdProj;
        velocity.z = awayDir.z * config_.wallJumpAwaySpeed + alongDir.z * fwdProj;
        velocity.y = config_.wallJumpUpSpeed;

        wallRunning_ = false;
        lastWallNormal_ = awayDir;
        wallReattachTimer_ = config_.wallReattachCooldown;
        wallRunTimer_ = 0.0f;
        jumpBufferTimer_ = 0.0f;
        wallJumpTriggered_ = true;
    } else {
        jumpBufferTimer_ = std::max(0.0f, jumpBufferTimer_ - fixedDeltaTime);
        if (dashingThisStep && !onGround) {
            velocity.y = std::max(velocity.y - config_.gravity * 0.25f * fixedDeltaTime, -1.5f);
        } else if (wallRunning_) {
            velocity.y = std::max(velocity.y - config_.wallRunGravity * fixedDeltaTime, -2.2f);
        } else {
            velocity.y -= config_.gravity * fixedDeltaTime;
        }
    }

    // 4. Step Jolt CharacterVirtual in exact 1-to-1 lockstep with PhysicsSystem::Update.
    character_->Update(velocity, fixedDeltaTime);
    lastState_ = character_->State();
}

void CharacterController::SyncCamera(Camera3D& camera, float interpolationAlpha, float deltaTime) {
    const float targetEyeHeight = sliding_
        ? config_.slideEyeHeight
        : (lastState_.crouched ? config_.crouchEyeHeight : config_.standingEyeHeight);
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
