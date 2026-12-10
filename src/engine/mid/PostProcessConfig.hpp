#pragma once

#include "Export.hpp"
#include "core/ConfigAsset.hpp"
#include "mid/Illumination.hpp"

#include <string>
#include <string_view>

namespace gck {

// Applies keys from a cooked .gcfg ConfigAsset onto PostProcessSettings (unspecified keys keep existing values).
GCK_ENGINE_API void ApplyPostProcessConfig(const ConfigAsset& config, PostProcessSettings& outSettings) noexcept;

// Convenience one-shot loader for a cooked post-process config (e.g. "configs/post_process.gcfg").
GCK_ENGINE_API bool LoadPostProcessConfig(
    std::string_view logicalPath, PostProcessSettings& outSettings, std::string* outError = nullptr);

} // namespace gck
