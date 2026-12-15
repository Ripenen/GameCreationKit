#pragma once

// Pure C++20 JSON-with-comments -> binary .gcfg compiler and zero-allocation key hashing,
// shared between GckCooker.exe (offline) and Engine.dll (runtime + dev hot-reload).

#include "core/AssetFormat.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck {

// Lowercase ASCII FNV-1a 64-bit hash for dot-separated config keys (e.g. "colorAdjustments.gamma").
constexpr std::uint64_t HashConfigKey(std::string_view key) noexcept {
    std::uint64_t hash = detail::kFnv1a64OffsetBasis;
    for (char ch : key) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>(ch));
    }
    return hash;
}

constexpr bool ConfigKeysEqualCI(std::string_view a, std::string_view b) noexcept {
    return detail::AsciiEqualsIgnoreCase(a, b);
}

// Compiles a UTF-8 JSON document (with optional // and /* */ comments and trailing commas)
// into a sorted binary .gcfg blob. Nested objects flatten via dot notation ("section.key");
// arrays flatten via "<key>.count" + "<key>.0", "<key>.1", ... (and "<key>.0.field" for objects),
// while numeric arrays of length 2..4 also emit Vec2..Vec4 entries directly at "<key>".
bool CompileJsonToGcfg(
    std::string_view jsonText,
    std::vector<std::uint8_t>& outBytes,
    std::string* outError = nullptr);

// Validates a binary .gcfg buffer header, entry table bounds, and string table bounds.
bool ValidateGcfgBytes(
    std::span<const std::uint8_t> bytes,
    GcfgHeader& outHeader,
    std::span<const GcfgEntry>& outEntries) noexcept;

// Finds an entry by case-insensitive key using O(log N) binary search over keyHash.
const GcfgEntry* FindGcfgEntry(
    std::span<const std::uint8_t> bytes,
    const GcfgHeader& header,
    std::span<const GcfgEntry> entries,
    std::string_view key) noexcept;

} // namespace gck
