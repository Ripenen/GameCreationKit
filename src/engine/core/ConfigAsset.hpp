#pragma once

#include "Export.hpp"
#include "core/AssetFormat.hpp"
#include "core/Math3D.hpp"
#include "mid/Material.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gck {

class ConfigSectionView;

// Runtime read-only typed config asset backed by a cooked binary .gcfg blob.
// All lookups are O(log N) over FNV-1a hashed dot-separated keys (case-insensitive).
class ConfigAsset {
public:
    ConfigAsset() = default;

    // Loads from an in-memory cooked .gcfg buffer.
    GCK_ENGINE_API bool LoadFromBinary(std::span<const std::uint8_t> bytes);

    // Compiles JSON-with-comments text into binary .gcfg in memory and loads it.
    GCK_ENGINE_API bool LoadFromJsonText(std::string_view jsonText, std::string* outError = nullptr);

    // Loads via Asset VFS: tries cooked .gcfg from assets.gpack or loose assets/,
    // falling back to loose .json source compilation if present.
    GCK_ENGINE_API bool Load(std::string_view logicalPath, std::string* outError = nullptr);

    GCK_ENGINE_API void Clear() noexcept;

    [[nodiscard]] bool IsLoaded() const noexcept { return loaded_; }
    [[nodiscard]] std::uint32_t EntryCount() const noexcept { return header_.entryCount; }

    [[nodiscard]] GCK_ENGINE_API bool HasKey(std::string_view key) const noexcept;
    [[nodiscard]] GCK_ENGINE_API std::size_t GetArrayCount(std::string_view arrayKey) const noexcept;
    [[nodiscard]] GCK_ENGINE_API bool GetBool(std::string_view key, bool defaultValue = false) const noexcept;
    [[nodiscard]] GCK_ENGINE_API std::int64_t GetInt(std::string_view key, std::int64_t defaultValue = 0) const noexcept;
    [[nodiscard]] GCK_ENGINE_API float GetFloat(std::string_view key, float defaultValue = 0.0f) const noexcept;
    [[nodiscard]] GCK_ENGINE_API std::array<float, 2> GetVec2(
        std::string_view key, std::array<float, 2> defaultValue = {0.0f, 0.0f}) const noexcept;
    [[nodiscard]] GCK_ENGINE_API Vec3 GetVec3(std::string_view key, Vec3 defaultValue = {}) const noexcept;
    [[nodiscard]] GCK_ENGINE_API Vec4 GetVec4(std::string_view key, Vec4 defaultValue = {}) const noexcept;
    [[nodiscard]] GCK_ENGINE_API Color3f GetColor3f(std::string_view key, Color3f defaultValue = {}) const noexcept;
    [[nodiscard]] GCK_ENGINE_API std::string_view GetString(
        std::string_view key, std::string_view defaultValue = {}) const noexcept;

    [[nodiscard]] inline ConfigSectionView Root() const;

private:
    const GcfgEntry* FindEntry(std::string_view key) const noexcept;

    std::vector<std::uint8_t> storage_;
    GcfgHeader header_{};
    bool loaded_ = false;
};

// Lightweight view scoped to a dot-separated prefix inside a ConfigAsset (header-only).
class ConfigSectionView {
public:
    explicit ConfigSectionView(const ConfigAsset& cfg, std::string prefix = {})
        : cfg_(&cfg), prefix_(std::move(prefix)) {}

    [[nodiscard]] bool HasKey(std::string_view key) const {
        return cfg_->HasKey(JoinKey(key));
    }
    [[nodiscard]] std::size_t GetArrayCount(std::string_view arrayKey = {}) const {
        return arrayKey.empty() ? cfg_->GetArrayCount(prefix_) : cfg_->GetArrayCount(JoinKey(arrayKey));
    }
    [[nodiscard]] bool GetBool(std::string_view key, bool defaultValue = false) const {
        return cfg_->GetBool(JoinKey(key), defaultValue);
    }
    [[nodiscard]] std::int64_t GetInt(std::string_view key, std::int64_t defaultValue = 0) const {
        return cfg_->GetInt(JoinKey(key), defaultValue);
    }
    [[nodiscard]] float GetFloat(std::string_view key, float defaultValue = 0.0f) const {
        return cfg_->GetFloat(JoinKey(key), defaultValue);
    }
    [[nodiscard]] std::array<float, 2> GetVec2(
        std::string_view key, std::array<float, 2> defaultValue = {0.0f, 0.0f}) const {
        return cfg_->GetVec2(JoinKey(key), defaultValue);
    }
    [[nodiscard]] Vec3 GetVec3(std::string_view key, Vec3 defaultValue = {}) const {
        return cfg_->GetVec3(JoinKey(key), defaultValue);
    }
    [[nodiscard]] Vec4 GetVec4(std::string_view key, Vec4 defaultValue = {}) const {
        return cfg_->GetVec4(JoinKey(key), defaultValue);
    }
    [[nodiscard]] Color3f GetColor3f(std::string_view key, Color3f defaultValue = {}) const {
        return cfg_->GetColor3f(JoinKey(key), defaultValue);
    }
    [[nodiscard]] std::string_view GetString(std::string_view key, std::string_view defaultValue = {}) const {
        return cfg_->GetString(JoinKey(key), defaultValue);
    }

    [[nodiscard]] ConfigSectionView Sub(std::string_view subKey) const {
        return ConfigSectionView(*cfg_, JoinKey(subKey));
    }
    [[nodiscard]] ConfigSectionView At(std::string_view arrayKey, std::size_t index) const {
        std::string base = arrayKey.empty() ? prefix_ : JoinKey(arrayKey);
        if (!base.empty()) {
            base.push_back('.');
        }
        base += std::to_string(index);
        return ConfigSectionView(*cfg_, std::move(base));
    }

private:
    [[nodiscard]] std::string JoinKey(std::string_view key) const {
        if (prefix_.empty()) {
            return std::string(key);
        }
        if (key.empty()) {
            return prefix_;
        }
        std::string full;
        full.reserve(prefix_.size() + 1 + key.size());
        full.append(prefix_);
        full.push_back('.');
        full.append(key);
        return full;
    }

    const ConfigAsset* cfg_ = nullptr;
    std::string prefix_;
};

inline ConfigSectionView ConfigAsset::Root() const {
    return ConfigSectionView(*this);
}

// Loads a cooked .gcfg config from assets.gpack (shipping) and automatically hot-reloads
// the loose source .json file from assets/ when saved during development (or on manual forceReload).
class ConfigWatcher {
public:
    ConfigWatcher() = default;

    // Initializes and loads logicalPath (e.g. "configs/post_process.json" or "configs/post_process.gcfg").
    // Returns true if a valid config was loaded (either from loose source .json or cooked .gcfg).
    GCK_ENGINE_API bool Load(std::string_view logicalPath, std::string* outError = nullptr);

    // Checks the watched loose .json file every pollIntervalSeconds (or immediately when forceReload == true).
    // Returns true whenever a fresh valid config was reloaded (invalid edits preserve the previous valid config).
    GCK_ENGINE_API bool PollReload(float dtSeconds, bool forceReload = false, std::string* outError = nullptr);

    [[nodiscard]] const ConfigAsset& Config() const noexcept { return config_; }
    [[nodiscard]] bool IsLoaded() const noexcept { return config_.IsLoaded(); }
    [[nodiscard]] const std::filesystem::path& WatchedSourcePath() const noexcept { return sourceJsonPath_; }

private:
    bool TryLoadFromSourceJson(std::string* outError);

    std::string logicalPath_;
    std::string cookedLogicalPath_;
    std::filesystem::path sourceJsonPath_;
    std::filesystem::file_time_type lastWriteTime_{};
    bool hasWriteTime_ = false;
    float pollAccumSeconds_ = 0.0f;
    ConfigAsset config_{};
};

} // namespace gck
