#include "core/ConfigAsset.hpp"

#include "core/AssetPath.hpp"
#include "core/ConfigCodec.hpp"

#include <cstring>
#include <fstream>
#include <iostream>

namespace gck {
namespace {

bool ReadFileToStringSafe(const std::filesystem::path& path, std::string& outText) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        return false;
    }
    outText.resize(static_cast<std::size_t>(size));
    in.seekg(0, std::ios::beg);
    if (size > 0 && !in.read(outText.data(), size)) {
        outText.clear();
        return false;
    }
    return true;
}

std::string MakeSourceJsonLogicalPath(std::string_view logicalPath) {
    std::string cleaned = CleanAssetPath(logicalPath);
    const std::size_t slashPos = cleaned.find_last_of('/');
    const std::size_t dotPos = cleaned.find_last_of('.');
    if (dotPos != std::string::npos && (slashPos == std::string::npos || dotPos > slashPos)) {
        const std::string_view ext(cleaned.data() + dotPos, cleaned.size() - dotPos);
        if (detail::AsciiEqualsIgnoreCase(ext, ".gcfg")) {
            cleaned.replace(dotPos, ext.size(), ".json");
        }
    } else if (!cleaned.empty()) {
        cleaned += ".json";
    }
    return cleaned;
}

std::filesystem::path ResolveDevSourceJsonPath(std::string_view sourceJsonLogical) {
    if (sourceJsonLogical.empty()) {
        return {};
    }
    if (auto loose = TryResolveLooseAssetPath(sourceJsonLogical)) {
        return *loose;
    }

    // Also check <exe>/../../assets/<path> so running build/Debug/Game.exe or build/Release/Game.exe
    // directly from its output directory still finds the repo's live assets/ source file.
    std::error_code ec;
    const std::u8string_view relU8(
        reinterpret_cast<const char8_t*>(sourceJsonLogical.data()), sourceJsonLogical.size());
    const std::filesystem::path relPath(relU8);
    const std::filesystem::path exeDir = ExecutableDirectory();
    const std::filesystem::path candidates[] = {
        exeDir / ".." / ".." / "assets" / relPath,
        exeDir / ".." / "assets" / relPath,
    };
    for (const std::filesystem::path& cand : candidates) {
        if (std::filesystem::is_regular_file(cand, ec) && !ec) {
            return cand.lexically_normal();
        }
        ec.clear();
    }
    return {};
}

} // namespace

bool ConfigAsset::LoadFromBinary(std::span<const std::uint8_t> bytes) {
    GcfgHeader hdr{};
    std::span<const GcfgEntry> entries{};
    if (!ValidateGcfgBytes(bytes, hdr, entries)) {
        return false;
    }
    storage_.assign(bytes.begin(), bytes.end());
    header_ = hdr;
    loaded_ = true;
    return true;
}

bool ConfigAsset::LoadFromJsonText(std::string_view jsonText, std::string* outError) {
    std::vector<std::uint8_t> compiled;
    if (!CompileJsonToGcfg(jsonText, compiled, outError)) {
        return false;
    }
    return LoadFromBinary(compiled);
}

bool ConfigAsset::Load(std::string_view logicalPath, std::string* outError) {
    const std::string cookedPath = MapSourceToCookedPath(logicalPath);
    std::vector<std::uint8_t> bytes;
    if (ReadAssetBytes(cookedPath, bytes) && LoadFromBinary(bytes)) {
        return true;
    }

    // Fallback: try compiling loose .json source directly if cooked .gcfg was not found.
    const std::string jsonLogical = MakeSourceJsonLogicalPath(logicalPath);
    const std::filesystem::path looseJson = ResolveDevSourceJsonPath(jsonLogical);
    if (!looseJson.empty()) {
        std::string text;
        if (ReadFileToStringSafe(looseJson, text)) {
            return LoadFromJsonText(text, outError);
        }
    }

    if (outError) {
        *outError = "Config asset not found: " + cookedPath;
    }
    return false;
}

void ConfigAsset::Clear() noexcept {
    storage_.clear();
    header_ = {};
    loaded_ = false;
}

const GcfgEntry* ConfigAsset::FindEntry(std::string_view key) const noexcept {
    if (!loaded_ || header_.entryCount == 0) {
        return nullptr;
    }
    const auto* ptr = reinterpret_cast<const GcfgEntry*>(storage_.data() + header_.entriesOffset);
    const std::span<const GcfgEntry> entries(ptr, header_.entryCount);
    return FindGcfgEntry(storage_, header_, entries, key);
}

bool ConfigAsset::HasKey(std::string_view key) const noexcept {
    return FindEntry(key) != nullptr;
}

std::size_t ConfigAsset::GetArrayCount(std::string_view arrayKey) const noexcept {
    if (!loaded_ || arrayKey.empty()) {
        return 0u;
    }
    std::string countKey;
    countKey.reserve(arrayKey.size() + 6u);
    countKey.append(arrayKey);
    countKey.append(".count");
    const std::int64_t count = GetInt(countKey, 0);
    return (count > 0) ? static_cast<std::size_t>(count) : 0u;
}

bool ConfigAsset::GetBool(std::string_view key, bool defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    const auto type = static_cast<GcfgValueType>(e->valueType);
    if (type == GcfgValueType::Bool) {
        std::uint64_t v = 0;
        std::memcpy(&v, e->payload, sizeof(v));
        return v != 0u;
    }
    if (type == GcfgValueType::Int64) {
        std::int64_t v = 0;
        std::memcpy(&v, e->payload, sizeof(v));
        return v != 0;
    }
    return defaultValue;
}

std::int64_t ConfigAsset::GetInt(std::string_view key, std::int64_t defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    const auto type = static_cast<GcfgValueType>(e->valueType);
    if (type == GcfgValueType::Int64) {
        std::int64_t v = 0;
        std::memcpy(&v, e->payload, sizeof(v));
        return v;
    }
    if (type == GcfgValueType::Float) {
        float v = 0.0f;
        std::memcpy(&v, e->payload, sizeof(v));
        return static_cast<std::int64_t>(v);
    }
    if (type == GcfgValueType::Bool) {
        std::uint64_t v = 0;
        std::memcpy(&v, e->payload, sizeof(v));
        return v ? 1 : 0;
    }
    return defaultValue;
}

float ConfigAsset::GetFloat(std::string_view key, float defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    const auto type = static_cast<GcfgValueType>(e->valueType);
    if (type == GcfgValueType::Float) {
        float v = 0.0f;
        std::memcpy(&v, e->payload, sizeof(v));
        return v;
    }
    if (type == GcfgValueType::Int64) {
        std::int64_t v = 0;
        std::memcpy(&v, e->payload, sizeof(v));
        return static_cast<float>(v);
    }
    return defaultValue;
}

std::array<float, 2> ConfigAsset::GetVec2(std::string_view key, std::array<float, 2> defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    const auto type = static_cast<GcfgValueType>(e->valueType);
    if (type == GcfgValueType::Vec2 || type == GcfgValueType::Vec3 || type == GcfgValueType::Vec4) {
        std::array<float, 2> v{};
        std::memcpy(v.data(), e->payload, sizeof(v));
        return v;
    }
    return defaultValue;
}

Vec3 ConfigAsset::GetVec3(std::string_view key, Vec3 defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    const auto type = static_cast<GcfgValueType>(e->valueType);
    if (type == GcfgValueType::Vec3 || type == GcfgValueType::Vec4) {
        float v[3]{};
        std::memcpy(v, e->payload, sizeof(v));
        return {v[0], v[1], v[2]};
    }
    return defaultValue;
}

Vec4 ConfigAsset::GetVec4(std::string_view key, Vec4 defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e) {
        return defaultValue;
    }
    if (static_cast<GcfgValueType>(e->valueType) == GcfgValueType::Vec4) {
        float v[4]{};
        std::memcpy(v, e->payload, sizeof(v));
        return {v[0], v[1], v[2], v[3]};
    }
    return defaultValue;
}

Color3f ConfigAsset::GetColor3f(std::string_view key, Color3f defaultValue) const noexcept {
    const Vec3 v = GetVec3(key, {defaultValue.r, defaultValue.g, defaultValue.b});
    return {v.x, v.y, v.z};
}

std::string_view ConfigAsset::GetString(std::string_view key, std::string_view defaultValue) const noexcept {
    const GcfgEntry* e = FindEntry(key);
    if (!e || static_cast<GcfgValueType>(e->valueType) != GcfgValueType::String) {
        return defaultValue;
    }
    std::uint32_t strOff = kAssetInvalidOffset;
    std::uint32_t strLen = 0;
    std::memcpy(&strOff, e->payload + 0, sizeof(strOff));
    std::memcpy(&strLen, e->payload + 4, sizeof(strLen));
    const std::string_view s = ReadAssetString(storage_, header_.stringTableOffset, header_.stringTableSize, strOff);
    if (s.size() >= strLen) {
        return s.substr(0, strLen);
    }
    return s;
}

bool ConfigWatcher::TryLoadFromSourceJson(std::string* outError) {
    if (sourceJsonPath_.empty()) {
        return false;
    }
    std::string text;
    if (!ReadFileToStringSafe(sourceJsonPath_, text)) {
        return false;
    }
    ConfigAsset candidate;
    std::string err;
    if (!candidate.LoadFromJsonText(text, &err)) {
        if (outError) {
            *outError = err;
        }
        std::cerr << "[GckConfig] Hot-reload parse error (" << logicalPath_ << "): " << err << "\n";
        return false;
    }
    config_ = std::move(candidate);
    std::error_code ec;
    const auto wt = std::filesystem::last_write_time(sourceJsonPath_, ec);
    if (!ec) {
        lastWriteTime_ = wt;
        hasWriteTime_ = true;
    }
    return true;
}

bool ConfigWatcher::Load(std::string_view logicalPath, std::string* outError) {
    logicalPath_ = CleanAssetPath(logicalPath);
    cookedLogicalPath_ = MapSourceToCookedPath(logicalPath_);
    const std::string jsonLogical = MakeSourceJsonLogicalPath(logicalPath_);
    sourceJsonPath_ = ResolveDevSourceJsonPath(jsonLogical);
    hasWriteTime_ = false;
    pollAccumSeconds_ = 0.0f;

    // 1. Prefer live loose source .json during development if present on disk.
    if (!sourceJsonPath_.empty() && TryLoadFromSourceJson(outError)) {
        return true;
    }

    // 2. Otherwise load cooked binary .gcfg from mounted assets.gpack (or loose .gcfg).
    std::vector<std::uint8_t> bytes;
    if (ReadAssetBytes(cookedLogicalPath_, bytes) && config_.LoadFromBinary(bytes)) {
        return true;
    }

    if (outError && outError->empty()) {
        *outError = "Failed to load config: " + cookedLogicalPath_;
    }
    return false;
}

bool ConfigWatcher::PollReload(float dtSeconds, bool forceReload, std::string* outError) {
    constexpr float kPollIntervalSeconds = 0.35f;
    pollAccumSeconds_ += dtSeconds;
    if (!forceReload && pollAccumSeconds_ < kPollIntervalSeconds) {
        return false;
    }
    pollAccumSeconds_ = 0.0f;

    if (sourceJsonPath_.empty()) {
        sourceJsonPath_ = ResolveDevSourceJsonPath(MakeSourceJsonLogicalPath(logicalPath_));
    }

    if (!sourceJsonPath_.empty()) {
        std::error_code ec;
        const auto wt = std::filesystem::last_write_time(sourceJsonPath_, ec);
        if (!ec && (forceReload || !hasWriteTime_ || wt != lastWriteTime_)) {
            return TryLoadFromSourceJson(outError);
        }
        return false;
    }

    if (forceReload && !cookedLogicalPath_.empty()) {
        std::vector<std::uint8_t> bytes;
        if (ReadAssetBytes(cookedLogicalPath_, bytes)) {
            ConfigAsset candidate;
            if (candidate.LoadFromBinary(bytes)) {
                config_ = std::move(candidate);
                return true;
            }
        }
    }
    return false;
}

} // namespace gck
