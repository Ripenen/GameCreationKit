#pragma once

#include <filesystem>
#include <vector>

namespace gck::cooker {

// Optionally override the Blender executable path (from --blender or cooker.cfg).
void SetConfiguredBlenderExecutable(std::filesystem::path blenderExe);

// Resolves blender.exe from config, environment, PATH, or standard install directories.
std::filesystem::path ResolveBlenderExecutable();

// Exports a .blend file headlessly into a temporary .glb via blender.exe --background.
// Populates outExternalImageDeps with any unpacked external texture paths referenced by the .blend.
void ExportBlendFileToGlb(
    const std::filesystem::path& blendPath,
    const std::filesystem::path& outGlbPath,
    std::vector<std::filesystem::path>& outExternalImageDeps);

} // namespace gck::cooker
