#include "core/ConfigCodec.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace gck {
namespace {

struct FlatEntry {
    std::string key;
    std::uint64_t keyHash = 0;
    GcfgValueType type = GcfgValueType::Invalid;
    std::uint8_t payload[16]{};
    std::string strValue;
};

class JsonConfigParser {
public:
    explicit JsonConfigParser(std::string_view text) noexcept : text_(text) {}

    bool ParseRoot(std::vector<FlatEntry>& outEntries, std::string& outError) {
        // Skip UTF-8 BOM if present.
        if (text_.size() >= 3 &&
            static_cast<unsigned char>(text_[0]) == 0xEF &&
            static_cast<unsigned char>(text_[1]) == 0xBB &&
            static_cast<unsigned char>(text_[2]) == 0xBF) {
            pos_ = 3;
        }
        SkipWsAndComments();
        if (Peek() != '{') {
            return Fail("Config JSON root must be an object '{...}'", outError);
        }
        if (!ParseObject("", outEntries, outError, 0)) {
            return false;
        }
        SkipWsAndComments();
        if (pos_ < text_.size()) {
            return Fail("Unexpected trailing characters after root JSON object", outError);
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 32;

    char Peek() const noexcept {
        return (pos_ < text_.size()) ? text_[pos_] : '\0';
    }

    bool Fail(std::string msg, std::string& outError) const {
        int line = 1;
        int col = 1;
        const std::size_t limit = std::min(pos_, text_.size());
        for (std::size_t i = 0; i < limit; ++i) {
            if (text_[i] == '\n') {
                ++line;
                col = 1;
            } else {
                ++col;
            }
        }
        outError = "Line " + std::to_string(line) + ":" + std::to_string(col) + ": " + std::move(msg);
        return false;
    }

    void SkipWsAndComments() noexcept {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
                continue;
            }
            if (c == '/' && pos_ + 1 < text_.size()) {
                if (text_[pos_ + 1] == '/') {
                    pos_ += 2;
                    while (pos_ < text_.size() && text_[pos_] != '\n') {
                        ++pos_;
                    }
                    continue;
                }
                if (text_[pos_ + 1] == '*') {
                    pos_ += 2;
                    while (pos_ + 1 < text_.size() && !(text_[pos_] == '*' && text_[pos_ + 1] == '/')) {
                        ++pos_;
                    }
                    if (pos_ + 1 < text_.size()) {
                        pos_ += 2;
                    } else {
                        pos_ = text_.size();
                    }
                    continue;
                }
            }
            break;
        }
    }

    bool ParseString(std::string& out, std::string& outError) {
        if (Peek() != '"') {
            return Fail("Expected '\"'", outError);
        }
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= text_.size()) {
                    return Fail("Unterminated string escape", outError);
                }
                const char esc = text_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return Fail("Unterminated string literal", outError);
    }

    bool ParseNumberToken(double& outDouble, std::int64_t& outInt, bool& outIsFloat, std::string& outError) {
        const std::size_t start = pos_;
        if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
            ++pos_;
        }
        bool hasDigits = false;
        while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
            hasDigits = true;
            ++pos_;
        }
        bool isFloat = false;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                hasDigits = true;
                ++pos_;
            }
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
                ++pos_;
            }
            bool expDigits = false;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                expDigits = true;
                ++pos_;
            }
            if (!expDigits) {
                return Fail("Invalid exponent in number literal", outError);
            }
        }
        if (!hasDigits) {
            return Fail("Expected number literal", outError);
        }

        const std::string_view token = text_.substr(start, pos_ - start);
        outIsFloat = isFloat;
        if (!isFloat) {
            std::int64_t iv = 0;
            const auto res = std::from_chars(token.data(), token.data() + token.size(), iv);
            if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
                outInt = iv;
                outDouble = static_cast<double>(iv);
                return true;
            }
            isFloat = true;
            outIsFloat = true;
        }

        double dv = 0.0;
        const auto res = std::from_chars(token.data(), token.data() + token.size(), dv);
        if (res.ec != std::errc{} || res.ptr != token.data() + token.size() || !std::isfinite(dv)) {
            return Fail("Failed to parse floating-point literal", outError);
        }
        outDouble = dv;
        outInt = static_cast<std::int64_t>(dv);
        return true;
    }

    bool ParseArray(const std::string& fullKey, std::vector<FlatEntry>& outEntries, std::string& outError, int depth) {
        if (depth > kMaxDepth) {
            return Fail("Config JSON nesting depth exceeds maximum", outError);
        }
        if (Peek() != '[') {
            return Fail("Expected '['", outError);
        }
        ++pos_;

        std::size_t count = 0;
        bool allNumeric = true;
        float numericComps[4]{};
        std::vector<FlatEntry> collected;

        while (true) {
            SkipWsAndComments();
            if (Peek() == ']') {
                ++pos_;
                break;
            }

            const std::string elemKey = fullKey + "." + std::to_string(count);
            std::vector<FlatEntry> elemEntries;
            if (!ParseValue(elemKey, elemEntries, outError, depth + 1)) {
                return false;
            }

            if (allNumeric && count < 4 && elemEntries.size() == 1 && elemEntries[0].key == elemKey) {
                const GcfgValueType elemType = elemEntries[0].type;
                if (elemType == GcfgValueType::Float) {
                    std::memcpy(&numericComps[count], elemEntries[0].payload, sizeof(float));
                } else if (elemType == GcfgValueType::Int64) {
                    std::int64_t iv = 0;
                    std::memcpy(&iv, elemEntries[0].payload, sizeof(iv));
                    numericComps[count] = static_cast<float>(iv);
                } else {
                    allNumeric = false;
                }
            } else {
                allNumeric = false;
            }

            for (FlatEntry& e : elemEntries) {
                collected.push_back(std::move(e));
            }
            ++count;

            SkipWsAndComments();
            if (Peek() == ',') {
                ++pos_;
                continue;
            }
            if (Peek() == ']') {
                ++pos_;
                break;
            }
            return Fail("Expected ',' or ']' in array for \"" + fullKey + "\"", outError);
        }

        // Always emit <fullKey>.count so ConfigAsset::GetArrayCount works for empty, string, and object arrays.
        {
            FlatEntry countEntry{};
            countEntry.key = fullKey + ".count";
            countEntry.keyHash = HashConfigKey(countEntry.key);
            countEntry.type = GcfgValueType::Int64;
            const std::int64_t countVal = static_cast<std::int64_t>(count);
            std::memcpy(countEntry.payload, &countVal, sizeof(countVal));
            outEntries.push_back(std::move(countEntry));
        }

        // Preserve Vec2..Vec4 compatibility at <fullKey> for 2..4-element numeric arrays.
        if (allNumeric && count >= 2 && count <= 4) {
            FlatEntry vecEntry{};
            vecEntry.key = fullKey;
            vecEntry.keyHash = HashConfigKey(fullKey);
            vecEntry.type = (count == 2) ? GcfgValueType::Vec2
                          : (count == 3) ? GcfgValueType::Vec3
                                         : GcfgValueType::Vec4;
            std::memcpy(vecEntry.payload, numericComps, count * sizeof(float));
            outEntries.push_back(std::move(vecEntry));
        }

        for (FlatEntry& e : collected) {
            outEntries.push_back(std::move(e));
        }
        return true;
    }

    bool ParseValue(const std::string& fullKey, std::vector<FlatEntry>& outEntries, std::string& outError, int depth) {
        SkipWsAndComments();
        const char c = Peek();
        if (c == '{') {
            return ParseObject(fullKey, outEntries, outError, depth + 1);
        }
        if (c == '[') {
            return ParseArray(fullKey, outEntries, outError, depth + 1);
        }
        if (c == '"') {
            FlatEntry entry{};
            entry.key = fullKey;
            entry.keyHash = HashConfigKey(fullKey);
            entry.type = GcfgValueType::String;
            if (!ParseString(entry.strValue, outError)) {
                return false;
            }
            outEntries.push_back(std::move(entry));
            return true;
        }
        if (text_.substr(pos_).starts_with("true")) {
            pos_ += 4;
            FlatEntry entry{};
            entry.key = fullKey;
            entry.keyHash = HashConfigKey(fullKey);
            entry.type = GcfgValueType::Bool;
            const std::uint64_t v = 1u;
            std::memcpy(entry.payload, &v, sizeof(v));
            outEntries.push_back(std::move(entry));
            return true;
        }
        if (text_.substr(pos_).starts_with("false")) {
            pos_ += 5;
            FlatEntry entry{};
            entry.key = fullKey;
            entry.keyHash = HashConfigKey(fullKey);
            entry.type = GcfgValueType::Bool;
            const std::uint64_t v = 0u;
            std::memcpy(entry.payload, &v, sizeof(v));
            outEntries.push_back(std::move(entry));
            return true;
        }
        if (text_.substr(pos_).starts_with("null")) {
            pos_ += 4;
            return true; // Skip null entries cleanly.
        }
        if (c == '-' || c == '+' || (c >= '0' && c <= '9')) {
            double dv = 0.0;
            std::int64_t iv = 0;
            bool isFloat = false;
            if (!ParseNumberToken(dv, iv, isFloat, outError)) {
                return false;
            }
            FlatEntry entry{};
            entry.key = fullKey;
            entry.keyHash = HashConfigKey(fullKey);
            if (isFloat) {
                entry.type = GcfgValueType::Float;
                const float fv = static_cast<float>(dv);
                std::memcpy(entry.payload, &fv, sizeof(fv));
            } else {
                entry.type = GcfgValueType::Int64;
                std::memcpy(entry.payload, &iv, sizeof(iv));
            }
            outEntries.push_back(std::move(entry));
            return true;
        }
        return Fail("Unexpected token while parsing config value", outError);
    }

    bool ParseObject(const std::string& prefix, std::vector<FlatEntry>& outEntries, std::string& outError, int depth) {
        if (depth > kMaxDepth) {
            return Fail("Config JSON nesting depth exceeds maximum", outError);
        }
        if (Peek() != '{') {
            return Fail("Expected '{'", outError);
        }
        ++pos_;
        while (true) {
            SkipWsAndComments();
            if (Peek() == '}') {
                ++pos_;
                return true;
            }
            std::string key;
            if (!ParseString(key, outError)) {
                return false;
            }
            if (key.empty()) {
                return Fail("Config key cannot be empty", outError);
            }
            SkipWsAndComments();
            if (Peek() != ':') {
                return Fail("Expected ':' after key \"" + key + "\"", outError);
            }
            ++pos_;

            const std::string fullKey = prefix.empty() ? key : (prefix + "." + key);
            if (!ParseValue(fullKey, outEntries, outError, depth)) {
                return false;
            }
            SkipWsAndComments();
            if (Peek() == ',') {
                ++pos_;
                continue;
            }
            if (Peek() == '}') {
                ++pos_;
                return true;
            }
            return Fail("Expected ',' or '}' after value for \"" + fullKey + "\"", outError);
        }
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

} // namespace

bool CompileJsonToGcfg(
    std::string_view jsonText,
    std::vector<std::uint8_t>& outBytes,
    std::string* outError) {
    outBytes.clear();

    std::vector<FlatEntry> rawEntries;
    std::string parseError;
    JsonConfigParser parser(jsonText);
    if (!parser.ParseRoot(rawEntries, parseError)) {
        if (outError) {
            *outError = std::move(parseError);
        }
        return false;
    }

    // Deduplicate keys (last definition wins, preserving case-insensitive uniqueness).
    std::vector<FlatEntry> entries;
    entries.reserve(rawEntries.size());
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> hashBuckets;
    for (FlatEntry& e : rawEntries) {
        bool replaced = false;
        auto& bucket = hashBuckets[e.keyHash];
        for (std::size_t idx : bucket) {
            if (ConfigKeysEqualCI(entries[idx].key, e.key)) {
                entries[idx] = std::move(e);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            bucket.push_back(entries.size());
            entries.push_back(std::move(e));
        }
    }

    // Sort ascending by keyHash (tie-break lexicographically) for deterministic O(log N) lookup.
    std::sort(entries.begin(), entries.end(), [](const FlatEntry& a, const FlatEntry& b) {
        if (a.keyHash != b.keyHash) {
            return a.keyHash < b.keyHash;
        }
        return a.key < b.key;
    });

    // Build null-terminated UTF-8 string table for keys and string values.
    std::string stringTable;
    const auto appendString = [&](std::string_view s) -> std::uint32_t {
        const std::uint32_t off = static_cast<std::uint32_t>(stringTable.size());
        stringTable.append(s.data(), s.size());
        stringTable.push_back('\0');
        return off;
    };

    std::vector<GcfgEntry> binEntries;
    binEntries.reserve(entries.size());
    for (const FlatEntry& e : entries) {
        GcfgEntry bin{};
        bin.keyHash = e.keyHash;
        bin.keyOffset = appendString(e.key);
        bin.valueType = static_cast<std::uint8_t>(e.type);
        if (e.type == GcfgValueType::String) {
            const std::uint32_t strOff = appendString(e.strValue);
            const std::uint32_t strLen = static_cast<std::uint32_t>(e.strValue.size());
            std::memcpy(bin.payload + 0, &strOff, sizeof(strOff));
            std::memcpy(bin.payload + 4, &strLen, sizeof(strLen));
        } else {
            std::memcpy(bin.payload, e.payload, sizeof(bin.payload));
        }
        binEntries.push_back(bin);
    }

    const std::uint64_t entriesOffset = sizeof(GcfgHeader);
    const std::uint64_t entriesBytes = static_cast<std::uint64_t>(binEntries.size()) * sizeof(GcfgEntry);
    const std::uint64_t stringTableOffset = entriesOffset + entriesBytes;
    const std::uint64_t totalBytes = stringTableOffset + static_cast<std::uint64_t>(stringTable.size());

    GcfgHeader header{};
    header.common = MakeAssetHeader(kGcfgMagic, kGcfgFormatVersion, 0u, sizeof(GcfgHeader));
    header.entryCount = static_cast<std::uint32_t>(binEntries.size());
    header.entriesOffset = entriesOffset;
    header.stringTableOffset = stringTableOffset;
    header.stringTableSize = static_cast<std::uint64_t>(stringTable.size());

    outBytes.resize(static_cast<std::size_t>(totalBytes));
    std::memcpy(outBytes.data(), &header, sizeof(header));
    if (!binEntries.empty()) {
        std::memcpy(outBytes.data() + entriesOffset, binEntries.data(), static_cast<std::size_t>(entriesBytes));
    }
    if (!stringTable.empty()) {
        std::memcpy(outBytes.data() + stringTableOffset, stringTable.data(), stringTable.size());
    }
    return true;
}

bool ValidateGcfgBytes(
    std::span<const std::uint8_t> bytes,
    GcfgHeader& outHeader,
    std::span<const GcfgEntry>& outEntries) noexcept {
    outHeader = {};
    outEntries = {};
    if (bytes.size() < sizeof(GcfgHeader)) {
        return false;
    }
    std::memcpy(&outHeader, bytes.data(), sizeof(GcfgHeader));
    if (!ValidateAssetHeader(outHeader.common, kGcfgMagic, kGcfgFormatVersion, sizeof(GcfgHeader))) {
        return false;
    }
    const std::uint64_t entriesBytes = static_cast<std::uint64_t>(outHeader.entryCount) * sizeof(GcfgEntry);
    if (outHeader.entriesOffset > bytes.size() || entriesBytes > bytes.size() - outHeader.entriesOffset) {
        return false;
    }
    if (outHeader.stringTableOffset > bytes.size() ||
        outHeader.stringTableSize > bytes.size() - outHeader.stringTableOffset) {
        return false;
    }
    if (outHeader.entryCount > 0) {
        const auto* ptr = reinterpret_cast<const GcfgEntry*>(bytes.data() + outHeader.entriesOffset);
        outEntries = std::span<const GcfgEntry>(ptr, outHeader.entryCount);
    }
    return true;
}

const GcfgEntry* FindGcfgEntry(
    std::span<const std::uint8_t> bytes,
    const GcfgHeader& header,
    std::span<const GcfgEntry> entries,
    std::string_view key) noexcept {
    if (entries.empty()) {
        return nullptr;
    }
    const std::uint64_t targetHash = HashConfigKey(key);
    auto it = std::lower_bound(entries.begin(), entries.end(), targetHash,
        [](const GcfgEntry& e, std::uint64_t h) noexcept { return e.keyHash < h; });
    while (it != entries.end() && it->keyHash == targetHash) {
        const std::string_view entryKey =
            ReadAssetString(bytes, header.stringTableOffset, header.stringTableSize, it->keyOffset);
        if (ConfigKeysEqualCI(entryKey, key)) {
            return &(*it);
        }
        ++it;
    }
    return nullptr;
}

} // namespace gck
