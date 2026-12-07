#pragma once

#include "Export.hpp"

#include <flecs.h>

namespace gck::ecs {

struct RegisteredEngineSystems {
    flecs::entity physicsSync;
    flecs::entity navObstacleSync;
    flecs::entity sunOrbit;
    flecs::entity animatorUpdate;
    flecs::entity transformHierarchy;
    flecs::entity renderExtract;
};

GCK_ENGINE_API RegisteredEngineSystems RegisterEngineSystems(flecs::world& world);

} // namespace gck::ecs
