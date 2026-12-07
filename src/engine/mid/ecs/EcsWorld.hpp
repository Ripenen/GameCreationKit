#pragma once

#include "Export.hpp"
#include "mid/ecs/EcsComponents.hpp"
#include "mid/ecs/EcsSystems.hpp"

#include <cstdint>
#include <span>

namespace gck::ecs {

// RAII Flecs v4 world wrapper owned by the game/scene, registering Engine phases,
// component reflection metadata, core systems, and zero-alloc render extraction buffers.
class EcsWorld final {
public:
    GCK_ENGINE_API EcsWorld();
    GCK_ENGINE_API ~EcsWorld();

    EcsWorld(const EcsWorld&) = delete;
    EcsWorld& operator=(const EcsWorld&) = delete;
    EcsWorld(EcsWorld&&) = delete;
    EcsWorld& operator=(EcsWorld&&) = delete;

    flecs::world& Raw() noexcept { return world_; }
    const flecs::world& Raw() const noexcept { return world_; }

    GCK_ENGINE_API void SetServices(const EngineServices& services);
    GCK_ENGINE_API EngineServices& Services() noexcept;
    GCK_ENGINE_API const EngineServices& Services() const noexcept;

    GCK_ENGINE_API FrameContext& Frame() noexcept;
    GCK_ENGINE_API const FrameContext& Frame() const noexcept;

    GCK_ENGINE_API void Step(float dt);
    GCK_ENGINE_API void SyncNavObstaclesNow(float dt = 0.016f);
    GCK_ENGINE_API void PropagateTransformsNow();
    GCK_ENGINE_API void ExtractRenderNow();

    GCK_ENGINE_API std::span<const Object3D> RenderObjects() const noexcept;
    GCK_ENGINE_API std::span<const Object3D> ViewmodelObjects() const noexcept;
    GCK_ENGINE_API std::span<const LocalLight> LocalLights() const noexcept;

    // Cross-DLL component ID check helper for Game.dll startup assertions.
    GCK_ENGINE_API std::uint64_t EngineComponentIdLocalTransform() const noexcept;

private:
    void RegisterEngineModule();

    flecs::world world_;
    RegisteredEngineSystems systems_{};
};

} // namespace gck::ecs
