#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"
#include "core/Transform3D.hpp"
#include "mid/Animation.hpp"
#include "mid/Illumination.hpp"
#include "mid/Material.hpp"
#include "mid/Navigation.hpp"
#include "mid/Object3D.hpp"
#include "mid/Physics.hpp"

#include <flecs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gck {
class Audio;
class InputState;
class JobSystem;
class NavMesh;
class SceneRenderer3D;
class Window;
} // namespace gck

namespace gck::ecs {

// Custom Flecs pipeline phases in strict per-frame execution order:
// PhaseInput -> PhasePhysics -> PhaseGameplay -> PhaseAnimation -> PhaseTransform -> PhaseRenderExtract.
struct PhaseInput {};
struct PhasePhysics {};
struct PhaseGameplay {};
struct PhaseAnimation {};
struct PhaseTransform {};
struct PhaseRenderExtract {};

// Structural & visibility tags.
struct SceneRootTag {};
struct SerializableTag {};
struct ViewmodelTag {};
struct HiddenTag {};

// Hierarchical transform components (uses native flecs::ChildOf).
struct LocalTransform {
    Transform3D value{};
};

struct WorldTransform {
    Transform3D value{};
};

// Renderable 3D mesh attachment.
struct MeshRenderer {
    MeshHandle mesh{};
    std::shared_ptr<Material> material;
    Color3f colorTint{1.0f, 1.0f, 1.0f};
    bool visible = true;
};

// Per-part GPU skinning matrix binding populated from an Animator.
struct SkinnedMeshComponent {
    SkinnedPose pose{};
    std::int32_t skinIndex = -1;
    bool active = false;
};

// Animator participant for parallel skeletal evaluation (UpdateAnimatorsParallel).
struct AnimatorComponent {
    Animator* animator = nullptr;
    std::shared_ptr<Animator> ownedAnimator;
    float boundsPadding = 0.5f;
    bool autoUpdate = false;
};

// Dynamic point/spot light emitted during RenderExtract.
struct LocalLightComponent {
    LocalLight light{};
    bool active = false;
};

// Directional sun light singleton / scene entity component.
struct GlobalLightComponent {
    GlobalLight light{};
    float sunAngle = 2.15f;
    bool orbitEnabled = false;
};

// Jolt Physics rigid body link.
struct RigidBodyComponent {
    BodyId bodyId{};
    MotionType motionType = MotionType::Static;
    bool syncFromPhysics = false;
};

// Dynamic Detour tile-cache obstacle link managed automatically by NavObstacleSystem.
struct NavObstacleComponent {
    NavObstacleId obstacleId{};
    Vec3 halfExtents{};
    Vec3 lastPosition{};
    float lastYaw = 0.0f;
    float currentSpeedMps = 0.0f;
    float disableAboveSpeedMps = 5.0f;
    float enableBelowSpeedMps = 4.5f;
    float moveThreshold = 0.45f;
    float yawThresholdRad = 0.14f;
    bool active = false;
};

// Serializable declarative metadata & config components (reflected via FLECS_META).
struct SceneEntityMeta {
    std::string kind;
    std::string assetPath;
    std::string tag;
};

struct TerrainConfigComponent {
    std::uint32_t resolution = 257;
    std::uint32_t chunkQuads = 64;
    float worldSizeX = 300.0f;
    float worldSizeZ = 300.0f;
    float duneHeight = 9.5f;
    float flatCenterRadius = 18.0f;
    float flatBlendRadius = 42.0f;
    float rimHeight = 14.0f;
    std::uint32_t seed = 42u;
    float friction = 0.88f;
    float restitution = 0.04f;
};

struct SunConfigComponent {
    Color3f color{1.0f, 0.94f, 0.80f};
    float intensity = 3.2f;
    float iblIntensity = 1.0f;
    float shadowMaxDistance = 140.0f;
    float cascadeSplitLambda = 0.80f;
    float sunAngle = 2.15f;
    bool orbitEnabled = false;
};

struct SpawnPointComponent {
    float yaw = 0.0f;
    float pitch = 0.0f;
    std::string role;
};

// World singletons (non-serialized runtime services & per-frame scratch buffers).
struct EngineServices {
    SceneRenderer3D* renderer = nullptr;
    Physics* physics = nullptr;
    Audio* audio = nullptr;
    JobSystem* jobs = nullptr;
    NavMesh* navMesh = nullptr;
    const InputState* input = nullptr;
    Window* window = nullptr;
};

struct FrameContext {
    float dt = 0.0f;
    float aspect = 16.0f / 9.0f;
    float physicsAlpha = 1.0f;
    bool cursorLocked = false;
    bool controlsEnabled = false;
    bool mcpFreeCamera = false;
};

struct RenderExtractState {
    std::vector<Object3D> worldObjects;
    std::vector<Object3D> viewmodelObjects;
    std::vector<LocalLight> localLights;
};

} // namespace gck::ecs
