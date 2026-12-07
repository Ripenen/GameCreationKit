#pragma once

#include "Export.hpp"
#include "mid/ecs/EcsWorld.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace gck::ecs {

struct SceneSerializeResult {
    bool ok = false;
    std::size_t entityCount = 0;
    std::string error;
};

// Serializes all entities tagged with SerializableTag under sceneRoot using Flecs JSON.
GCK_ENGINE_API std::string SerializeSceneToJson(const EcsWorld& world, flecs::entity sceneRoot);

GCK_ENGINE_API SceneSerializeResult SaveSceneToFile(
    const EcsWorld& world, flecs::entity sceneRoot, const std::filesystem::path& filePath);

// Clears existing children of sceneRoot and deserializes Flecs JSON entities into the world.
GCK_ENGINE_API SceneSerializeResult DeserializeSceneFromJson(
    EcsWorld& world, flecs::entity sceneRoot, std::string_view jsonText);

// Reads a scene JSON asset via the engine VFS (loose assets/ override or mounted assets.gpack).
GCK_ENGINE_API SceneSerializeResult LoadSceneFromAsset(
    EcsWorld& world, flecs::entity sceneRoot, std::string_view assetPath);

GCK_ENGINE_API SceneSerializeResult LoadSceneFromFile(
    EcsWorld& world, flecs::entity sceneRoot, const std::filesystem::path& filePath);

} // namespace gck::ecs
