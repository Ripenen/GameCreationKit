#pragma once

#include "core/Math3D.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <NRI.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace gck {
class GpuContext;
class Object3D;
class Physics;
struct DebugBoneSegment;
struct DebugColliderShape;
struct SkinnedPose;
struct Transform3D;
} // namespace gck

namespace gck::detail3d {

class DebugDraw3D;

#ifndef NDEBUG

// Isolates all Debug-only 3D visualization state and geometry collection
// (bounding boxes, physics colliders, skeletal bones, wireframe, overdraw, and shader debug metadata).
class SceneDebugOverlay3D final {
public:
    SceneDebugOverlay3D(GpuContext& gpu, std::uint8_t msaaSamples) noexcept;
    ~SceneDebugOverlay3D();

    SceneDebugOverlay3D(const SceneDebugOverlay3D&) = delete;
    SceneDebugOverlay3D& operator=(const SceneDebugOverlay3D&) = delete;

    void SetWireframe(bool enabled) noexcept { wireframe_ = enabled; }
    [[nodiscard]] bool Wireframe() const noexcept { return wireframe_; }

    void SetViewMode(DebugViewMode mode) noexcept { viewMode_ = mode; }
    [[nodiscard]] DebugViewMode ViewMode() const noexcept { return viewMode_; }

    void SetPhysics(const Physics* physics) noexcept { physics_ = physics; }
    [[nodiscard]] const Physics* PhysicsWorld() const noexcept { return physics_; }

    void SetMsaaSamples(std::uint8_t samples);
    void BeginFrame();

    void PackObjectMeta(GpuObjectData& dst, const Object3D& obj, std::uint32_t objIdx,
        std::uint32_t lodIdx, std::uint32_t lodCount) const noexcept;

    void CollectWorldObject(const Transform3D& transform, const Mat4& world, const GpuMesh& mesh,
        Vec3 worldCenter, float worldRadius, const SkinnedPose* skin);

    void CollectViewmodelObject(const Transform3D& transform, const SkinnedPose* skin);

    void CollectPhysicsColliders(Vec3 cameraPos);

    [[nodiscard]] float ShaderDebugViewIndex() const noexcept;
    [[nodiscard]] bool UseOverdrawPipeline() const noexcept { return viewMode_ == DebugViewMode::Overdraw; }
    [[nodiscard]] bool DrawSkyboxAndParticles() const noexcept {
        return viewMode_ != DebugViewMode::Overdraw && viewMode_ != DebugViewMode::ObjectId;
    }

    void DrawWorld(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj);
    void DrawViewmodel(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& vmViewProj);

private:
    void EmitSkeleton(DebugDraw3D& targetDraw, const SkinnedPose& skin, const Transform3D& xform,
        float rootSize, float jointSize);

    GpuContext& gpu_;
    std::uint8_t msaaSamples_ = 1;
    std::unique_ptr<DebugDraw3D> worldDraw_;
    std::unique_ptr<DebugDraw3D> viewmodelDraw_;
    const Physics* physics_ = nullptr;
    bool wireframe_ = false;
    DebugViewMode viewMode_ = DebugViewMode::Final;
    std::vector<DebugColliderShape> colliders_;
    std::vector<DebugBoneSegment> bones_;
    std::vector<const void*> seenAnimators_;
};

#else

// Zero-cost Release stub eliminating #ifndef NDEBUG branches from frame building and pass recording.
class SceneDebugOverlay3D final {
public:
    SceneDebugOverlay3D(GpuContext&, std::uint8_t) noexcept {}

    [[nodiscard]] constexpr bool Wireframe() const noexcept { return false; }
    void SetMsaaSamples(std::uint8_t) noexcept {}
    void BeginFrame() noexcept {}
    void PackObjectMeta(GpuObjectData&, const Object3D&, std::uint32_t, std::uint32_t, std::uint32_t) const noexcept {}
    void CollectWorldObject(const Transform3D&, const Mat4&, const GpuMesh&, Vec3, float, const SkinnedPose*) noexcept {}
    void CollectViewmodelObject(const Transform3D&, const SkinnedPose*) noexcept {}
    void CollectPhysicsColliders(Vec3) noexcept {}
    [[nodiscard]] constexpr float ShaderDebugViewIndex() const noexcept { return 0.0f; }
    [[nodiscard]] constexpr bool UseOverdrawPipeline() const noexcept { return false; }
    [[nodiscard]] constexpr bool DrawSkyboxAndParticles() const noexcept { return true; }
    void DrawWorld(nri::CommandBuffer&, std::uint32_t, const Mat4&) noexcept {}
    void DrawViewmodel(nri::CommandBuffer&, std::uint32_t, const Mat4&) noexcept {}
};

#endif

} // namespace gck::detail3d
