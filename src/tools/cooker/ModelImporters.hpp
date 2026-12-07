#pragma once

#include "AnimationCooking.hpp"
#include "CookerCommon.hpp"
#include "MeshCooking.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gck::cooker {

enum class ImportedTextureRole : std::uint8_t {
    Albedo = 0,
    Normal = 1,
    Orm = 2,
};

struct ImportedTextureRef {
    // If non-empty, points to an existing source image inside --src (normalized logical path),
    // which will be cooked to its own .gtex by the texture pipeline (no duplicate sidecar).
    std::string externalSourceLogicalPath;
    // Otherwise embeddedImage is populated and cooked to a sidecar .gtex using suggestedName.
    std::string suggestedName;
    ImportedTextureRole role = ImportedTextureRole::Albedo;
    RawImage embeddedImage;
};

struct ImportedMaterial {
    std::string name;
    float albedo[3]{1.0f, 1.0f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    float ao = 1.0f;
    float normalStrength = 1.0f;
    float emissive[3]{0.0f, 0.0f, 0.0f};
    float uvScale[2]{1.0f, 1.0f};
    bool illuminationEnabled = true;
    bool castShadows = true;
    bool receiveShadows = true;
    std::int32_t albedoTexIndex = -1;
    std::int32_t normalTexIndex = -1;
    std::int32_t ormTexIndex = -1;
};

struct ImportedPart {
    std::string name;
    std::uint32_t meshIndex = 0;
    std::uint32_t materialIndex = 0;
    std::int32_t skinIndex = -1;
    Transform3D localTransform{};
};

struct ModelImportOptions {
    bool optimizeMeshes = true;
    bool optimizeAnimations = true;
    bool generateLods = true;
    bool castShadows = true;
    bool receiveShadows = true;
};

struct ImportedModel {
    std::vector<ImportedTextureRef> textures;
    std::vector<ImportedMaterial> materials;
    std::vector<CookedMesh> meshes;
    std::vector<ImportedPart> parts;
    std::vector<CookedSkeleton> skeletons;
    std::vector<CookedAnimation> animations;
    Vec3 boundsMin{0.0f, 0.0f, 0.0f};
    Vec3 boundsMax{0.0f, 0.0f, 0.0f};
    std::vector<std::filesystem::path> dependencyFiles;
};

ImportedModel ImportModelFromFile(
    const std::filesystem::path& modelPath,
    const std::filesystem::path& srcRoot,
    const ModelImportOptions& options);

// Checks whether an FBX file contains animations but no renderable meshes.
bool IsFbxAnimationOnlyFile(const std::filesystem::path& fbxPath);

// Imports standalone animation clips from an FBX file matched onto an existing CookedSkeleton.
std::vector<CookedAnimation> ImportStandaloneFbxAnimations(
    const std::filesystem::path& fbxPath,
    const CookedSkeleton& targetSkeleton,
    bool optimizeAnimations = true);

} // namespace gck::cooker
