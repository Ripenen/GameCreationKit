#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gck::cooker {

struct CookCacheEntry {
    std::uint64_t inputHash = 0;
    std::vector<std::string> dependencyLogicalPaths; // relative to --src
    std::vector<std::string> outputLogicalPaths;     // relative to --out
};

class CookCache final {
public:
    static constexpr std::uint32_t kCacheFormatVersion = 1;
    // Bump when cooker algorithms or output format versions change.
    static constexpr std::uint32_t kCookerSchemaVersion = 3;

    bool Load(const std::filesystem::path& cacheFilePath);
    void Save(const std::filesystem::path& cacheFilePath) const;

    // Computes hash of cooker schema + format version + source bytes + optional .import bytes + dependency files.
    // Returns false if any listed dependency file could not be read.
    static bool ComputeInputHash(
        std::uint32_t assetFormatVersion,
        const std::filesystem::path& sourceFile,
        const std::filesystem::path& srcRoot,
        const std::vector<std::string>& dependencyLogicalPaths,
        std::uint64_t& outHash);

    // Checks if a cached entry exists, all cached dependencies still hash identically, and all expected
    // outputs exist on disk under outRoot.
    bool TryReuseCached(
        std::string_view sourceLogicalPath,
        std::uint32_t assetFormatVersion,
        const std::filesystem::path& sourceFile,
        const std::filesystem::path& srcRoot,
        const std::filesystem::path& outRoot,
        std::vector<std::string>& outExistingOutputs) const;

    void Record(
        std::string_view sourceLogicalPath,
        std::uint64_t inputHash,
        std::vector<std::string> dependencyLogicalPaths,
        std::vector<std::string> outputLogicalPaths);

    [[nodiscard]] std::uint64_t GetStoredHash(std::string_view key) const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, CookCacheEntry> entries_;
};

} // namespace gck::cooker
