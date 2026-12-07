#include "mid/ecs/EcsSystems.hpp"

#include "core/JobSystem.hpp"
#include "mid/Navigation.hpp"
#include "mid/ecs/EcsComponents.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace gck::ecs {
namespace {

struct AnimatorScratchState {
    std::vector<Animator*> animators;
};

void ExtractObjectList(
    const WorldTransform& wt,
    const MeshRenderer& mr,
    const SkinnedMeshComponent* skinned,
    std::vector<Object3D>& outObjects) {
    if (!mr.visible || !mr.mesh.IsValid()) {
        return;
    }
    Object3D& obj = outObjects.emplace_back(mr.mesh, wt.value, mr.material, mr.colorTint);
    if (skinned && skinned->active && skinned->pose.skinMatrices != nullptr && skinned->pose.jointCount > 0) {
        obj.AddExtension<SkinnedPose>(skinned->pose);
    }
}

} // namespace

RegisteredEngineSystems RegisterEngineSystems(flecs::world& world) {
    world.component<AnimatorScratchState>();
    world.ensure<AnimatorScratchState>().animators.reserve(32);

    RegisteredEngineSystems sys{};

    // 1. Sync dynamic Jolt rigid body poses into LocalTransform before gameplay/transform pass.
    auto physicsSyncQuery = world.query_builder<LocalTransform, const RigidBodyComponent>().build();
    sys.physicsSync = world.system("gck.ecs.PhysicsSyncSystem")
        .kind<PhasePhysics>()
        .run([physicsSyncQuery](flecs::iter& it) {
            const EngineServices* services = it.world().try_get<EngineServices>();
            if (!services || !services->physics) {
                return;
            }
            const Physics* physics = services->physics;
            physicsSyncQuery.each([physics](LocalTransform& local, const RigidBodyComponent& rb) {
                if (!rb.syncFromPhysics || !rb.bodyId.IsValid()) {
                    return;
                }
                Vec3 pos{};
                Quat rot = QuatIdentity();
                if (physics->TryGetInterpolatedTransform(rb.bodyId, pos, rot)) {
                    local.value.position = pos;
                    local.value.rotation = rot;
                }
            });
        });

    // 1b. Automatic Detour obstacle cleanup when NavObstacleComponent is removed or entity destroyed.
    world.observer<NavObstacleComponent>("gck.ecs.NavObstacleCleanup")
        .event(flecs::OnRemove)
        .each([](flecs::iter& it, std::size_t, NavObstacleComponent& obs) {
            if (!ecs_is_fini(it.world().c_ptr())) {
                const EngineServices* services = it.world().try_get<EngineServices>();
                if (obs.active && obs.obstacleId.IsValid() && services && services->navMesh) {
                    services->navMesh->RemoveObstacle(obs.obstacleId);
                }
            }
            obs.obstacleId = {};
            obs.active = false;
        });

    // 1c. Sync speed-gated dynamic NavObstacleComponent boxes into NavMesh and step DetourCrowd/tile-cache.
    auto navObstacleQuery = world.query_builder<const LocalTransform, NavObstacleComponent>().build();
    sys.navObstacleSync = world.system("gck.ecs.NavObstacleSystem")
        .kind<PhasePhysics>()
        .run([navObstacleQuery](flecs::iter& it) {
            const EngineServices* services = it.world().try_get<EngineServices>();
            if (!services || !services->navMesh) {
                return;
            }
            NavMesh* navMesh = services->navMesh;
            constexpr float TwoPi = 2.0f * std::numbers::pi_v<float>;

            navObstacleQuery.each([navMesh, TwoPi](const LocalTransform& local, NavObstacleComponent& obs) {
                if (obs.currentSpeedMps >= obs.disableAboveSpeedMps) {
                    if (obs.active && obs.obstacleId.IsValid()) {
                        navMesh->RemoveObstacle(obs.obstacleId);
                        obs.obstacleId = {};
                        obs.active = false;
                    }
                    return;
                }

                if (obs.active || obs.currentSpeedMps < obs.enableBelowSpeedMps) {
                    const Vec3 fwd = QuatRotate(local.value.rotation, {0.0f, 0.0f, -1.0f});
                    const float yaw = std::atan2(fwd.x, fwd.z);
                    const float movedDist = Length(local.value.position - obs.lastPosition);
                    const float yawDiff = std::abs(std::remainder(yaw - obs.lastYaw, TwoPi));
                    if (!obs.active || movedDist > obs.moveThreshold || yawDiff > obs.yawThresholdRad) {
                        if (obs.active && obs.obstacleId.IsValid()) {
                            navMesh->RemoveObstacle(obs.obstacleId);
                        }
                        obs.obstacleId = navMesh->AddBoxObstacle(local.value.position, obs.halfExtents, yaw);
                        obs.active = obs.obstacleId.IsValid();
                        obs.lastPosition = local.value.position;
                        obs.lastYaw = yaw;
                    }
                }
            });

            if (it.delta_time() > 0.0f) {
                navMesh->Update(it.delta_time());
            }
        });

    // 2. Optional sun orbit update during gameplay phase.
    sys.sunOrbit = world.system<GlobalLightComponent>("gck.ecs.SunOrbitSystem")
        .kind<PhaseGameplay>()
        .each([](flecs::iter& it, std::size_t i, GlobalLightComponent& sun) {
            if (!sun.orbitEnabled) {
                return;
            }
            sun.sunAngle += 0.0055f * it.delta_time();
            const Vec3 sunDirOrigin{
                std::cos(sun.sunAngle) * 62.0f,
                46.0f,
                std::sin(sun.sunAngle) * 62.0f,
            };
            sun.light.direction = Normalize(-sunDirOrigin, {0.4f, -0.7f, 0.3f});
            (void)i;
        });

    auto worldMeshQuery = world.query_builder<const WorldTransform, const MeshRenderer, const SkinnedMeshComponent*>()
        .without<ViewmodelTag>()
        .without<HiddenTag>()
        .build();
    auto viewmodelMeshQuery = world.query_builder<const WorldTransform, const MeshRenderer, const SkinnedMeshComponent*>()
        .with<ViewmodelTag>()
        .without<HiddenTag>()
        .build();
    auto localLightQuery = world.query_builder<const LocalLightComponent>()
        .without<HiddenTag>()
        .build();
    auto animatorQuery = world.query_builder<AnimatorComponent>().build();

    // 3. Evaluate auto-updated skeletal animators in parallel via JobSystem.
    sys.animatorUpdate = world.system("gck.ecs.AnimatorUpdateSystem")
        .kind<PhaseAnimation>()
        .run([animatorQuery](flecs::iter& it) {
            auto& scratch = it.world().ensure<AnimatorScratchState>();
            scratch.animators.clear();
            animatorQuery.each([&scratch](AnimatorComponent& ac) {
                Animator* anim = ac.animator ? ac.animator : ac.ownedAnimator.get();
                if (ac.autoUpdate && anim) {
                    scratch.animators.push_back(anim);
                }
            });
            if (scratch.animators.empty()) {
                return;
            }
            const EngineServices* services = it.world().try_get<EngineServices>();
            if (services && services->jobs) {
                UpdateAnimatorsParallel(*services->jobs, scratch.animators, it.delta_time());
            } else {
                for (Animator* anim : scratch.animators) {
                    anim->Update(it.delta_time());
                }
            }
        });

    // 4. Topological breadth-first parent->child transform propagation.
    sys.transformHierarchy = world.system<const LocalTransform, WorldTransform, const WorldTransform*>(
            "gck.ecs.TransformHierarchySystem")
        .kind<PhaseTransform>()
        .term_at(2).parent().cascade()
        .each([](const LocalTransform& local, WorldTransform& worldT, const WorldTransform* parentWorld) {
            worldT.value = parentWorld
                ? CombineTransform3D(parentWorld->value, local.value)
                : local.value;
        });

    // 5. Extract visible world meshes, viewmodel meshes, and active local lights into persistent arrays.
    sys.renderExtract = world.system("gck.ecs.RenderExtractSystem")
        .kind<PhaseRenderExtract>()
        .run([worldMeshQuery, viewmodelMeshQuery, localLightQuery](flecs::iter& it) {
            auto& state = it.world().ensure<RenderExtractState>();
            state.worldObjects.clear();
            state.viewmodelObjects.clear();
            state.localLights.clear();

            worldMeshQuery.each([&state](
                const WorldTransform& wt,
                const MeshRenderer& mr,
                const SkinnedMeshComponent* skinned) {
                ExtractObjectList(wt, mr, skinned, state.worldObjects);
            });

            viewmodelMeshQuery.each([&state](
                const WorldTransform& wt,
                const MeshRenderer& mr,
                const SkinnedMeshComponent* skinned) {
                ExtractObjectList(wt, mr, skinned, state.viewmodelObjects);
            });

            localLightQuery.each([&state](const LocalLightComponent& lc) {
                if (lc.active && lc.light.intensity > 0.0f) {
                    state.localLights.push_back(lc.light);
                }
            });
        });

    return sys;
}

} // namespace gck::ecs
