#include "mid/ecs/EcsWorld.hpp"

#include "mid/ecs/EcsSystems.hpp"

#include <cstddef>

namespace gck::ecs {

EcsWorld::EcsWorld() {
    RegisterEngineModule();
}

EcsWorld::~EcsWorld() {
    // Clear external service pointers before world_ tears down observers (NavObstacleCleanup).
    if (auto* services = world_.try_get_mut<EngineServices>()) {
        *services = {};
    }
}

void EcsWorld::RegisterEngineModule() {
    // Register custom pipeline phases in deterministic frame order.
    world_.entity<PhaseInput>("gck::ecs::PhaseInput")
        .add(flecs::Phase)
        .depends_on(flecs::OnLoad);
    world_.entity<PhasePhysics>("gck::ecs::PhasePhysics")
        .add(flecs::Phase)
        .depends_on<PhaseInput>();
    world_.entity<PhaseGameplay>("gck::ecs::PhaseGameplay")
        .add(flecs::Phase)
        .depends_on<PhasePhysics>();
    world_.entity<PhaseAnimation>("gck::ecs::PhaseAnimation")
        .add(flecs::Phase)
        .depends_on<PhaseGameplay>();
    world_.entity<PhaseTransform>("gck::ecs::PhaseTransform")
        .add(flecs::Phase)
        .depends_on<PhaseAnimation>();
    world_.entity<PhaseRenderExtract>("gck::ecs::PhaseRenderExtract")
        .add(flecs::Phase)
        .depends_on<PhaseTransform>();

    // Register std::string opaque reflection for Flecs JSON scene serialization.
    world_.component<std::string>()
        .opaque(flecs::String)
        .serialize([](const flecs::serializer* s, const std::string* data) {
            const char* str = data ? data->c_str() : "";
            return s->value(flecs::String, &str);
        })
        .assign_string([](std::string* data, const char* value) {
            *data = value ? value : "";
        });

    // Register reflected math & transform value types.
    world_.component<Vec3>("gck::Vec3")
        .member<float>("x")
        .member<float>("y")
        .member<float>("z");

    world_.component<Quat>("gck::Quat")
        .member<float>("x")
        .member<float>("y")
        .member<float>("z")
        .member<float>("w");

    world_.component<Color3f>("gck::Color3f")
        .member<float>("r")
        .member<float>("g")
        .member<float>("b");

    world_.component<Transform3D>("gck::Transform3D")
        .member<Vec3>("position")
        .member<Quat>("rotation")
        .member<Vec3>("scale");

    // Tags.
    world_.component<SceneRootTag>("gck::ecs::SceneRootTag");
    world_.component<SerializableTag>("gck::ecs::SerializableTag");
    world_.component<ViewmodelTag>("gck::ecs::ViewmodelTag");
    world_.component<HiddenTag>("gck::ecs::HiddenTag");

    // Transform & scene metadata components (reflected for JSON serialization).
    world_.component<LocalTransform>("gck::ecs::LocalTransform")
        .member<Transform3D>("value");

    world_.component<WorldTransform>("gck::ecs::WorldTransform")
        .member<Transform3D>("value");

    world_.component<SceneEntityMeta>("gck::ecs::SceneEntityMeta")
        .member<std::string>("kind")
        .member<std::string>("assetPath")
        .member<std::string>("tag");

    world_.component<TerrainConfigComponent>("gck::ecs::TerrainConfigComponent")
        .member<std::uint32_t>("resolution")
        .member<std::uint32_t>("chunkQuads")
        .member<float>("worldSizeX")
        .member<float>("worldSizeZ")
        .member<float>("duneHeight")
        .member<float>("flatCenterRadius")
        .member<float>("flatBlendRadius")
        .member<float>("rimHeight")
        .member<std::uint32_t>("seed")
        .member<float>("friction")
        .member<float>("restitution");

    world_.component<SunConfigComponent>("gck::ecs::SunConfigComponent")
        .member<Color3f>("color")
        .member<float>("intensity")
        .member<float>("iblIntensity")
        .member<float>("shadowMaxDistance")
        .member<float>("cascadeSplitLambda")
        .member<float>("sunAngle")
        .member<bool>("orbitEnabled");

    world_.component<SpawnPointComponent>("gck::ecs::SpawnPointComponent")
        .member<float>("yaw")
        .member<float>("pitch")
        .member<std::string>("role");

    // Runtime-only components & singletons (explicitly registered inside Engine.dll).
    world_.component<MeshRenderer>("gck::ecs::MeshRenderer");
    world_.component<SkinnedMeshComponent>("gck::ecs::SkinnedMeshComponent");
    world_.component<AnimatorComponent>("gck::ecs::AnimatorComponent");
    world_.component<LocalLightComponent>("gck::ecs::LocalLightComponent");
    world_.component<GlobalLightComponent>("gck::ecs::GlobalLightComponent");
    world_.component<RigidBodyComponent>("gck::ecs::RigidBodyComponent");
    world_.component<NavObstacleComponent>("gck::ecs::NavObstacleComponent");
    world_.component<EngineServices>("gck::ecs::EngineServices");
    world_.component<FrameContext>("gck::ecs::FrameContext");
    world_.component<RenderExtractState>("gck::ecs::RenderExtractState");

    world_.ensure<EngineServices>();
    world_.ensure<FrameContext>();
    auto& renderState = world_.ensure<RenderExtractState>();
    renderState.worldObjects.reserve(512);
    renderState.viewmodelObjects.reserve(32);
    renderState.localLights.reserve(16);

    systems_ = RegisterEngineSystems(world_);
}

void EcsWorld::SetServices(const EngineServices& services) {
    world_.set<EngineServices>(services);
}

EngineServices& EcsWorld::Services() noexcept {
    return world_.ensure<EngineServices>();
}

const EngineServices& EcsWorld::Services() const noexcept {
    return world_.get<EngineServices>();
}

FrameContext& EcsWorld::Frame() noexcept {
    return world_.ensure<FrameContext>();
}

const FrameContext& EcsWorld::Frame() const noexcept {
    return world_.get<FrameContext>();
}

void EcsWorld::Step(float dt) {
    world_.ensure<FrameContext>().dt = dt;
    world_.progress(dt);
}

void EcsWorld::SyncNavObstaclesNow(float dt) {
    if (systems_.navObstacleSync.is_valid()) {
        ecs_run(world_.c_ptr(), systems_.navObstacleSync.id(), dt, nullptr);
    }
}

void EcsWorld::PropagateTransformsNow() {
    if (systems_.transformHierarchy.is_valid()) {
        ecs_run(world_.c_ptr(), systems_.transformHierarchy.id(), 0.0f, nullptr);
    }
}

void EcsWorld::ExtractRenderNow() {
    if (systems_.renderExtract.is_valid()) {
        ecs_run(world_.c_ptr(), systems_.renderExtract.id(), 0.0f, nullptr);
    }
}

std::span<const Object3D> EcsWorld::RenderObjects() const noexcept {
    const RenderExtractState* state = world_.try_get<RenderExtractState>();
    return state ? std::span<const Object3D>{state->worldObjects} : std::span<const Object3D>{};
}

std::span<const Object3D> EcsWorld::ViewmodelObjects() const noexcept {
    const RenderExtractState* state = world_.try_get<RenderExtractState>();
    return state ? std::span<const Object3D>{state->viewmodelObjects} : std::span<const Object3D>{};
}

std::span<const LocalLight> EcsWorld::LocalLights() const noexcept {
    const RenderExtractState* state = world_.try_get<RenderExtractState>();
    return state ? std::span<const LocalLight>{state->localLights} : std::span<const LocalLight>{};
}

std::uint64_t EcsWorld::EngineComponentIdLocalTransform() const noexcept {
    return world_.component<LocalTransform>().id();
}

} // namespace gck::ecs
