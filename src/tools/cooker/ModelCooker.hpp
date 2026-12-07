#pragma once

#include "CookerCommon.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace gck::cooker {

struct ModelCookResult {
    std::vector<std::string> dependencyLogicalPaths; // relative to --src
    std::vector<std::string> outputLogicalPaths;     // relative to --out (.gmdl, .gskel, .ganim, sidecar .gtex)
};

ModelCookResult CookModelAsset(
    const std::filesystem::path& sourcePath,
    std::string_view logicalSourcePath,
    const std::filesystem::path& srcRoot,
    const std::filesystem::path& outRoot,
    const ImportConfig& importCfg);

ModelCookResult CookStandaloneFbxAnimationAsset(
    const std::filesystem::path& sourcePath,
    std::string_view logicalSourcePath,
    const std::filesystem::path& srcRoot,
    const std::filesystem::path& outRoot,
    const ImportConfig& importCfg);

} // namespace gck::cooker
