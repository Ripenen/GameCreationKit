#include "mid/ecs/SceneSerializer.hpp"

#include "core/AssetPath.hpp"
#include "mid/ecs/EcsComponents.hpp"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace gck::ecs {
namespace {

bool IsSerializableReflectedComponent(const ecs_world_t* w, ecs_entity_t id) {
    if (!w || !id) {
        return false;
    }
    const ecs_entity_t serializableTagId =
        ecs_lookup_path_w_sep(w, 0, "gck::ecs::SerializableTag", "::", "::", false);
    if (serializableTagId && id == serializableTagId) {
        return true;
    }
    const ecs_entity_t worldTransformId = ecs_lookup_path_w_sep(w, 0, "gck::ecs::WorldTransform", "::", "::", false);
    if (worldTransformId && id == worldTransformId) {
        return false;
    }
    // Only serialize components that have Flecs reflection metadata (Struct / Primitive / Opaque / Enum / Bitmask).
    return ecs_has_id(w, id, ecs_id(EcsStruct)) ||
           ecs_has_id(w, id, ecs_id(EcsPrimitive)) ||
           ecs_has_id(w, id, ecs_id(EcsOpaque)) ||
           ecs_has_id(w, id, ecs_id(EcsEnum)) ||
           ecs_has_id(w, id, ecs_id(EcsBitmask));
}

bool IsDescendantOf(flecs::entity entity, flecs::entity ancestor) noexcept {
    if (!entity.is_valid() || !ancestor.is_valid()) {
        return false;
    }
    if (entity == ancestor) {
        return true;
    }
    flecs::entity cur = entity.parent();
    while (cur.is_valid()) {
        if (cur == ancestor) {
            return true;
        }
        cur = cur.parent();
    }
    return false;
}

void DestroyChildren(flecs::entity parent) {
    if (!parent.is_valid()) {
        return;
    }
    std::vector<flecs::entity> children;
    parent.children([&children](flecs::entity child) {
        children.push_back(child);
    });
    for (flecs::entity child : children) {
        if (child.is_alive()) {
            child.destruct();
        }
    }
}

} // namespace

std::string SerializeSceneToJson(const EcsWorld& world, flecs::entity sceneRoot) {
    if (!sceneRoot.is_valid()) {
        return "{}";
    }
    const ecs_world_t* cWorld = world.Raw().c_ptr();
    auto* mutWorld = const_cast<ecs_world_t*>(cWorld);

    const ecs_entity_t serializableId = world.Raw().component<SerializableTag>().id();
    ecs_query_desc_t qDesc{};
    qDesc.terms[0].id = serializableId;
    qDesc.terms[1].first.id = EcsChildOf;
    qDesc.terms[1].second.id = sceneRoot.id();
    qDesc.terms[1].trav = EcsChildOf;
    qDesc.terms[1].src.id = EcsSelf | EcsUp;
    qDesc.flags = EcsQueryMatchDisabled | EcsQueryMatchPrefab;

    ecs_query_t* q = ecs_query_init(mutWorld, &qDesc);
    if (!q) {
        return "{}";
    }

    ecs_iter_to_json_desc_t jsonDesc = ECS_ITER_TO_JSON_INIT;
    jsonDesc.serialize_table = true;
    jsonDesc.serialize_entity_ids = false;
    jsonDesc.serialize_full_paths = true;
    jsonDesc.serialize_values = true;
    jsonDesc.serialize_parents_before_children = true;
    jsonDesc.component_filter = &IsSerializableReflectedComponent;

    ecs_iter_t it = ecs_query_iter(mutWorld, q);
    char* rawJson = ecs_iter_to_json(&it, &jsonDesc);
    ecs_query_fini(q);

    if (!rawJson) {
        return "{}";
    }
    std::string result(rawJson);
    ecs_os_free(rawJson);
    return result;
}

SceneSerializeResult SaveSceneToFile(
    const EcsWorld& world, flecs::entity sceneRoot, const std::filesystem::path& filePath) {
    SceneSerializeResult res{};
    if (!sceneRoot.is_valid()) {
        res.error = "Invalid scene root entity";
        return res;
    }

    const std::string json = SerializeSceneToJson(world, sceneRoot);
    std::error_code ec;
    if (filePath.has_parent_path()) {
        std::filesystem::create_directories(filePath.parent_path(), ec);
    }

    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out) {
        res.error = "Failed to open scene file for writing: " + filePath.string();
        return res;
    }
    out.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!out.good()) {
        res.error = "Failed to write scene JSON to: " + filePath.string();
        return res;
    }

    std::size_t count = 0;
    const auto q = world.Raw().query_builder().with<SerializableTag>().build();
    q.each([sceneRoot, &count](flecs::entity e) {
        if (IsDescendantOf(e, sceneRoot)) {
            ++count;
        }
    });

    res.ok = true;
    res.entityCount = count;
    return res;
}

SceneSerializeResult DeserializeSceneFromJson(
    EcsWorld& world, flecs::entity sceneRoot, std::string_view jsonText) {
    SceneSerializeResult res{};
    if (!sceneRoot.is_valid()) {
        res.error = "Invalid scene root entity";
        return res;
    }
    if (jsonText.empty()) {
        res.error = "Empty scene JSON";
        return res;
    }

    std::string nullTerminated(jsonText);
    ecs_from_json_desc_t desc{};
    desc.name = "scene.json";
    desc.expr = nullTerminated.c_str();

    // Validate JSON against a staging world before destroying the live scene's entities.
    {
        EcsWorld staging;
        const char* probeEnd = ecs_world_from_json(staging.Raw().c_ptr(), nullTerminated.c_str(), &desc);
        if (!probeEnd) {
            res.error = "Flecs JSON scene validation failed (existing scene preserved)";
            return res;
        }
    }

    DestroyChildren(sceneRoot);

    const char* parsedEnd = ecs_world_from_json(world.Raw().c_ptr(), nullTerminated.c_str(), &desc);
    if (!parsedEnd) {
        res.error = "Flecs JSON scene deserialization failed";
        return res;
    }

    std::size_t count = 0;
    const auto q = world.Raw().query_builder().with<SerializableTag>().build();
    q.each([sceneRoot, &count](flecs::entity e) {
        if (IsDescendantOf(e, sceneRoot)) {
            ++count;
        }
    });

    res.ok = true;
    res.entityCount = count;
    return res;
}

SceneSerializeResult LoadSceneFromAsset(
    EcsWorld& world, flecs::entity sceneRoot, std::string_view assetPath) {
    SceneSerializeResult res{};
    std::vector<std::uint8_t> bytes;
    try {
        if (!ReadAssetBytes(assetPath, bytes)) {
            res.error = "Scene asset not found: " + std::string(assetPath);
            return res;
        }
    } catch (const std::exception& e) {
        res.error = e.what();
        return res;
    }
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return DeserializeSceneFromJson(world, sceneRoot, text);
}

SceneSerializeResult LoadSceneFromFile(
    EcsWorld& world, flecs::entity sceneRoot, const std::filesystem::path& filePath) {
    SceneSerializeResult res{};
    std::ifstream in(filePath, std::ios::binary);
    if (!in) {
        res.error = "Failed to open scene file: " + filePath.string();
        return res;
    }
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return DeserializeSceneFromJson(world, sceneRoot, json);
}

} // namespace gck::ecs
