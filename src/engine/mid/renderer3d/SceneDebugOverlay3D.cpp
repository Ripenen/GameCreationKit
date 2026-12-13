#include "mid/renderer3d/SceneDebugOverlay3D.hpp"

#ifndef NDEBUG

#include "mid/Animation.hpp"
#include "mid/Object3D.hpp"
#include "mid/Physics.hpp"
#include "mid/mcp/McpProfiler.hpp"
#include "mid/renderer3d/DebugDraw3D.hpp"

#include <algorithm>

namespace gck::detail3d {

SceneDebugOverlay3D::SceneDebugOverlay3D(GpuContext& gpu, std::uint8_t msaaSamples) noexcept
    : gpu_(gpu), msaaSamples_(msaaSamples) {}

SceneDebugOverlay3D::~SceneDebugOverlay3D() = default;

void SceneDebugOverlay3D::SetMsaaSamples(std::uint8_t samples) {
    msaaSamples_ = samples;
    if (worldDraw_) {
        worldDraw_->SetMsaaSamples(samples);
    }
    if (viewmodelDraw_) {
        viewmodelDraw_->SetMsaaSamples(samples);
    }
}

void SceneDebugOverlay3D::BeginFrame() {
    if (worldDraw_) {
        worldDraw_->BeginFrame();
    }
    if (viewmodelDraw_) {
        viewmodelDraw_->BeginFrame();
    }
    const bool needsWorldDraw =
        viewMode_ == DebugViewMode::BoundingBoxes ||
        viewMode_ == DebugViewMode::Collision ||
        viewMode_ == DebugViewMode::Skeleton;
    if (needsWorldDraw && !worldDraw_) {
        worldDraw_ = std::make_unique<DebugDraw3D>(gpu_, msaaSamples_);
    }
    if (viewMode_ == DebugViewMode::Skeleton) {
        seenAnimators_.clear();
    }
}

void SceneDebugOverlay3D::PackObjectMeta(GpuObjectData& dst, const Object3D& obj, std::uint32_t objIdx,
    std::uint32_t lodIdx, std::uint32_t lodCount) const noexcept {
    dst.textureIndices[3] = (lodIdx & 0xFFu) | ((lodCount & 0xFFu) << 8u);
#ifdef GCK_ENABLE_MCP
    const std::uint32_t debugObjId = static_cast<std::uint32_t>(
        obj.mcpId.value ? (obj.mcpId.value ^ (obj.mcpId.value >> 32u)) : (objIdx + 1u));
#else
    (void)obj;
    const std::uint32_t debugObjId = objIdx + 1u;
#endif
    dst.slopeTextureIndices[2] = debugObjId;
}

void SceneDebugOverlay3D::EmitSkeleton(DebugDraw3D& targetDraw, const SkinnedPose& skin, const Transform3D& xform,
    float rootSize, float jointSize) {
    if (!skin.debugAnimator) {
        return;
    }
    if (std::find(seenAnimators_.begin(), seenAnimators_.end(), skin.debugAnimator) != seenAnimators_.end()) {
        return;
    }
    seenAnimators_.push_back(skin.debugAnimator);
    bones_.clear();
    skin.debugAnimator->CollectDebugSkeleton(xform, bones_);
    for (const DebugBoneSegment& bone : bones_) {
        if (bone.isRoot) {
            targetDraw.AddJointMarker(bone.childPos, rootSize, {1.25f, 0.25f, 1.25f, 1.0f});
        } else {
            targetDraw.AddBone(bone.parentPos, bone.childPos, {0.20f, 1.15f, 1.25f, 1.0f});
            targetDraw.AddJointMarker(bone.childPos, jointSize, {1.30f, 1.10f, 0.20f, 1.0f});
        }
    }
}

void SceneDebugOverlay3D::CollectWorldObject(const Transform3D& transform, const Mat4& world, const GpuMesh& mesh,
    Vec3 worldCenter, float worldRadius, const SkinnedPose* skin) {
    if (viewMode_ == DebugViewMode::BoundingBoxes && worldDraw_) {
        worldDraw_->AddBox(world, mesh.boundsMin, mesh.boundsMax, {0.15f, 1.05f, 0.30f, 1.0f}, true);
        worldDraw_->AddSphere(worldCenter, worldRadius, {0.15f, 0.85f, 1.10f, 0.70f}, 16, true);
    }
    if (viewMode_ == DebugViewMode::Skeleton && skin && worldDraw_) {
        EmitSkeleton(*worldDraw_, *skin, transform, 0.06f, 0.025f);
    }
}

void SceneDebugOverlay3D::CollectViewmodelObject(const Transform3D& transform, const SkinnedPose* skin) {
    if (viewMode_ == DebugViewMode::Skeleton && skin) {
        if (!viewmodelDraw_) {
            viewmodelDraw_ = std::make_unique<DebugDraw3D>(gpu_, msaaSamples_);
        }
        EmitSkeleton(*viewmodelDraw_, *skin, transform, 0.03f, 0.015f);
    }
}

void SceneDebugOverlay3D::CollectPhysicsColliders(Vec3 cameraPos) {
    if (viewMode_ != DebugViewMode::Collision || !worldDraw_) {
        return;
    }
    const Physics* phys = physics_ ? physics_ : Physics::ActiveDebugInstance();
    if (!phys) {
        return;
    }
    phys->CollectDebugColliders(colliders_, cameraPos, 120.0f);
    for (const DebugColliderShape& col : colliders_) {
        Vec4 color{0.18f, 1.05f, 0.32f, 1.0f}; // Static default: green
        if (col.isCharacter) {
            color = {0.10f, 1.05f, 1.25f, 1.0f}; // Character virtual capsule: cyan
        } else if (col.layer == ColliderLayer::Sensor) {
            color = {1.15f, 0.20f, 1.15f, 1.0f}; // Sensor: magenta
        } else if (col.layer == ColliderLayer::Ragdoll) {
            color = {1.20f, 0.28f, 0.22f, 1.0f}; // Ragdoll: coral red
        } else if (col.layer == ColliderLayer::CharacterOnly) {
            color = {1.20f, 0.55f, 0.12f, 1.0f}; // CharacterOnly: orange
        } else if (col.motionType == MotionType::Dynamic) {
            color = col.isActive
                ? Vec4{1.20f, 1.00f, 0.12f, 1.0f}   // Dynamic active: yellow
                : Vec4{0.68f, 0.58f, 0.28f, 1.0f};  // Dynamic sleeping: muted amber
        } else if (col.motionType == MotionType::Kinematic) {
            color = {0.18f, 0.90f, 1.15f, 1.0f};    // Kinematic: cyan
        }

        switch (col.type) {
        case DebugColliderShape::Type::Box:
            worldDraw_->AddOrientedBox(col.position, col.params, col.rotation, color, true);
            break;
        case DebugColliderShape::Type::Sphere:
            worldDraw_->AddSphere(col.position, col.params.x, color, 16, true);
            break;
        case DebugColliderShape::Type::Capsule:
            worldDraw_->AddCapsule(col.position, col.params.y, col.params.x, col.rotation, color, 12, true);
            break;
        case DebugColliderShape::Type::WireSegment:
            worldDraw_->AddDualDepthLine(col.position, col.params, color, 0.12f);
            break;
        }
    }
}

float SceneDebugOverlay3D::ShaderDebugViewIndex() const noexcept {
    const bool isOverlayDebugMode =
        viewMode_ == DebugViewMode::Collision ||
        viewMode_ == DebugViewMode::BoundingBoxes ||
        viewMode_ == DebugViewMode::Skeleton;
    if (isOverlayDebugMode || viewMode_ == DebugViewMode::Overdraw) {
        return 0.0f;
    }
    return static_cast<float>(viewMode_);
}

void SceneDebugOverlay3D::DrawWorld(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj) {
    if (worldDraw_ && !worldDraw_->Empty()) {
        const ScopedGpuProfileScope dbgScope(gpu_, commands, "Debug Overlay");
        worldDraw_->Draw(commands, frameSlot, viewProj);
    }
}

void SceneDebugOverlay3D::DrawViewmodel(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& vmViewProj) {
    if (viewmodelDraw_ && !viewmodelDraw_->Empty()) {
        const ScopedGpuProfileScope dbgScope(gpu_, commands, "Debug Overlay");
        viewmodelDraw_->Draw(commands, frameSlot, vmViewProj);
    }
}

} // namespace gck::detail3d

#endif // !NDEBUG
