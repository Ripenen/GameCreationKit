#pragma once

#include "Export.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace gck {

// Returns the directory containing the running executable (cached).
GCK_ENGINE_API const std::filesystem::path& ExecutableDirectory();

// Resolves a loose asset file under <exe>/assets/ or ./assets/.
// Throws std::invalid_argument on invalid/escaping paths and std::runtime_error if not found.
GCK_ENGINE_API std::filesystem::path ResolveAssetPath(std::string_view resourceName);

// Non-throwing loose file resolver. Returns std::nullopt if invalid or not present on disk.
GCK_ENGINE_API std::optional<std::filesystem::path> TryResolveLooseAssetPath(
    std::string_view resourceName) noexcept;

// Mounts a .gpack archive for VFS reads (thread-safe). Replaces any previously mounted pack.
// Returns false if packPath cannot be opened or fails header/TOC validation (leaving any
// previously mounted pack untouched).
GCK_ENGINE_API bool MountAssetPack(const std::filesystem::path& packPath);

// Attempts to mount <exe>/assets.gpack, falling back to ./assets.gpack.
// Returns true if an archive was found and mounted.
GCK_ENGINE_API bool TryMountDefaultAssetPack();

// Unmounts the currently mounted .gpack archive (thread-safe).
GCK_ENGINE_API void UnmountAssetPack() noexcept;

// Returns true if a .gpack archive is currently mounted (thread-safe).
GCK_ENGINE_API bool IsAssetPackMounted() noexcept;

// Unified asset VFS byte reader (thread-safe).
// Precedence:
//   1. Loose file override in <exe>/assets/<logicalPath> or ./assets/<logicalPath>
//      (enables fast dev iteration without repacking assets.gpack).
//   2. Mounted .gpack archive (O(log N) lookup in memory-mapped assets.gpack).
// Returns true on success; clears outBytes and returns false if not found.
// Throws std::invalid_argument on empty, absolute, or '..'-escaping paths.
GCK_ENGINE_API bool ReadAssetBytes(
    std::string_view logicalPath, std::vector<std::uint8_t>& outBytes);

// Convenience wrapper around ReadAssetBytes() that throws std::runtime_error when missing.
GCK_ENGINE_API std::vector<std::uint8_t> ReadAssetBytesOrThrow(std::string_view logicalPath);

// Returns true if logicalPath exists as a loose file in assets/ or in the mounted .gpack.
GCK_ENGINE_API bool AssetExists(std::string_view logicalPath) noexcept;

} // namespace gck
