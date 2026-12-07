#include "CookerCommon.hpp"

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#pragma warning(push, 0)
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#pragma warning(pop)

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>

namespace gck::cooker {
namespace {

std::string_view TrimView(std::string_view sv) noexcept {
    std::size_t begin = 0;
    while (begin < sv.size() && std::isspace(static_cast<unsigned char>(sv[begin]))) {
        ++begin;
    }
    std::size_t end = sv.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return sv.substr(begin, end - begin);
}

std::string UnquoteString(std::string_view sv) {
    sv = TrimView(sv);
    if (sv.size() >= 2 && ((sv.front() == '"' && sv.back() == '"') || (sv.front() == '\'' && sv.back() == '\''))) {
        sv = sv.substr(1, sv.size() - 2);
    }
    std::string out;
    out.reserve(sv.size());
    for (std::size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '\\' && i + 1 < sv.size()) {
            const char next = sv[++i];
            switch (next) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case '\\': out.push_back('\\'); break;
            case '"': out.push_back('"'); break;
            default: out.push_back(next); break;
            }
        } else {
            out.push_back(sv[i]);
        }
    }
    return out;
}

RawImage WrapStbiImage(stbi_uc* rawPixels, int width, int height, std::string_view debugName) {
    struct StbiDeleter {
        void operator()(stbi_uc* p) const noexcept {
            if (p) {
                stbi_image_free(p);
            }
        }
    };
    std::unique_ptr<stbi_uc, StbiDeleter> guard(rawPixels);
    const std::string label = debugName.empty() ? std::string("<image>") : std::string(debugName);
    if (!guard) {
        const char* reason = stbi_failure_reason();
        throw std::runtime_error("Could not decode image '" + label + "': " +
            (reason ? reason : "unknown error"));
    }
    if (width <= 0 || height <= 0 ||
        width > std::numeric_limits<std::uint16_t>::max() ||
        height > std::numeric_limits<std::uint16_t>::max()) {
        throw std::runtime_error("Image dimensions out of range: " + label);
    }

    RawImage img;
    img.width = static_cast<std::uint16_t>(width);
    img.height = static_cast<std::uint16_t>(height);
    const std::size_t byteCount = static_cast<std::size_t>(img.width) * img.height * 4u;
    img.rgba.assign(guard.get(), guard.get() + byteCount);
    return img;
}

template <typename Container>
bool ReadWholeFile(const std::filesystem::path& filePath, Container& out) {
    out.clear();
    std::FILE* rawFile = nullptr;
    if (_wfopen_s(&rawFile, filePath.c_str(), L"rb") != 0 || !rawFile) {
        return false;
    }
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);

    if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
        return false;
    }
    const __int64 fileSize = _ftelli64(file.get());
    if (fileSize < 0 || _fseeki64(file.get(), 0, SEEK_SET) != 0) {
        return false;
    }

    out.resize(static_cast<std::size_t>(fileSize));
    if (fileSize > 0 && std::fread(out.data(), 1, out.size(), file.get()) != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

} // namespace

std::optional<std::string_view> ImportConfig::GetString(std::string_view keyLower) const noexcept {
    const auto it = values.find(std::string(keyLower));
    if (it == values.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<bool> ImportConfig::GetBool(std::string_view keyLower) const noexcept {
    const auto val = GetString(keyLower);
    if (!val) {
        return std::nullopt;
    }
    const std::string lower = ToLowerAscii(*val);
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        return false;
    }
    return std::nullopt;
}

std::optional<int> ImportConfig::GetInt(std::string_view keyLower) const noexcept {
    const auto val = GetString(keyLower);
    if (!val || val->empty()) {
        return std::nullopt;
    }
    const std::string buf(*val);
    char* endPtr = nullptr;
    errno = 0;
    const long parsed = std::strtol(buf.c_str(), &endPtr, 10);
    if (errno == ERANGE || !endPtr || endPtr == buf.c_str() || *endPtr != '\0' ||
        parsed < (std::numeric_limits<int>::min)() || parsed > (std::numeric_limits<int>::max)()) {
        return std::nullopt;
    }
    return static_cast<int>(parsed);
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        throw std::runtime_error("Invalid UTF-8 string");
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        throw std::runtime_error("Failed to convert wide string to UTF-8");
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

std::string ToLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

std::string NormalizeLogicalPath(std::string_view rawPath) {
    std::string out;
    out.reserve(rawPath.size());
    bool prevSlash = false;
    for (char ch : rawPath) {
        if (ch == '\\') {
            ch = '/';
        }
        if (ch == '/') {
            if (prevSlash) {
                continue;
            }
            prevSlash = true;
        } else {
            prevSlash = false;
        }
        out.push_back(ch);
    }

    while (out.size() >= 2 && out[0] == '.' && out[1] == '/') {
        out.erase(0, 2);
    }
    while (!out.empty() && out.front() == '/') {
        out.erase(0, 1);
    }
    return out;
}

std::string SanitizeFilenameComponent(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char ch : raw) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (std::isalnum(u) || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else if (ch == ' ' || ch == '.' || ch == ':' || ch == '/' || ch == '\\') {
            if (!out.empty() && out.back() != '_') {
                out.push_back('_');
            }
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    if (out.empty()) {
        return "unnamed";
    }
    return out;
}

bool IsSubpathSafe(const std::filesystem::path& candidate, const std::filesystem::path& allowedDir) {
    const std::filesystem::path normCandidate = candidate.lexically_normal();
    const std::filesystem::path normDir = allowedDir.lexically_normal();
    const std::filesystem::path rel = normCandidate.lexically_relative(normDir);
    if (rel.empty() || rel.is_absolute()) {
        return false;
    }
    for (const auto& part : rel) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

bool HasExtensionCI(const std::filesystem::path& path, std::string_view expectedLower) {
    return ToLowerAscii(WideToUtf8(path.extension().wstring())) == expectedLower;
}

bool ReadFileBytes(const std::filesystem::path& filePath, std::vector<std::uint8_t>& outBytes) {
    return ReadWholeFile(filePath, outBytes);
}

bool ReadFileToString(const std::filesystem::path& filePath, std::string& outText) {
    return ReadWholeFile(filePath, outText);
}

void WriteFileBytesAtomic(const std::filesystem::path& filePath, std::span<const std::uint8_t> bytes) {
    if (filePath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(filePath.parent_path(), ec);
        if (ec && !std::filesystem::is_directory(filePath.parent_path())) {
            throw std::runtime_error("Failed to create output directory for: " + WideToUtf8(filePath.wstring()));
        }
    }

    // Write to a per-thread temp file and atomically replace to keep concurrent cooks safe.
    const std::uint64_t tid = static_cast<std::uint64_t>(GetCurrentThreadId());
    const std::filesystem::path tmpPath = filePath.wstring() + L".tmp." + std::to_wstring(tid);

    try {
        {
            std::FILE* rawFile = nullptr;
            if (_wfopen_s(&rawFile, tmpPath.c_str(), L"wb") != 0 || !rawFile) {
                throw std::runtime_error("Failed to open output file for writing: " + WideToUtf8(filePath.wstring()));
            }
            const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);
            if (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), file.get()) != bytes.size()) {
                throw std::runtime_error("Failed to write output file: " + WideToUtf8(filePath.wstring()));
            }
            if (std::fflush(file.get()) != 0) {
                throw std::runtime_error("Failed to flush output file: " + WideToUtf8(filePath.wstring()));
            }
        }

        if (!MoveFileExW(tmpPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("Failed to commit output file: " + WideToUtf8(filePath.wstring()));
        }
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(tmpPath, ec);
        throw;
    }
}

std::uint64_t HashBytesFnv1a64(std::span<const std::uint8_t> data, std::uint64_t seed) noexcept {
    std::uint64_t h = seed;
    for (std::uint8_t b : data) {
        h ^= static_cast<std::uint64_t>(b);
        h *= kFnv1aPrime;
    }
    return h;
}

std::uint64_t HashStringFnv1a64(std::string_view text, std::uint64_t seed) noexcept {
    return HashBytesFnv1a64(
        {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}, seed);
}

ImportConfig ParseImportConfigText(std::string_view text) {
    ImportConfig cfg;
    const std::string_view trimmed = TrimView(text);
    if (trimmed.empty()) {
        return cfg;
    }

    // Flat JSON object support: { "usage": "sprite", "compression": "rgba8", ... }
    if (trimmed.front() == '{') {
        std::size_t pos = 1;
        while (pos < trimmed.size()) {
            while (pos < trimmed.size() && (std::isspace(static_cast<unsigned char>(trimmed[pos])) ||
                                            trimmed[pos] == ',')) {
                ++pos;
            }
            if (pos >= trimmed.size() || trimmed[pos] == '}') {
                break;
            }
            if (trimmed[pos] != '"') {
                ++pos;
                continue;
            }
            const std::size_t keyStart = pos++;
            while (pos < trimmed.size() && trimmed[pos] != '"') {
                if (trimmed[pos] == '\\' && pos + 1 < trimmed.size()) {
                    ++pos;
                }
                ++pos;
            }
            if (pos >= trimmed.size()) {
                break;
            }
            const std::string key = ToLowerAscii(UnquoteString(trimmed.substr(keyStart, pos - keyStart + 1)));
            ++pos; // skip closing quote

            while (pos < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[pos]))) {
                ++pos;
            }
            if (pos >= trimmed.size() || trimmed[pos] != ':') {
                continue;
            }
            ++pos;
            while (pos < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[pos]))) {
                ++pos;
            }
            if (pos >= trimmed.size()) {
                break;
            }

            std::string value;
            if (trimmed[pos] == '"') {
                const std::size_t valStart = pos++;
                while (pos < trimmed.size() && trimmed[pos] != '"') {
                    if (trimmed[pos] == '\\' && pos + 1 < trimmed.size()) {
                        ++pos;
                    }
                    ++pos;
                }
                if (pos < trimmed.size()) {
                    value = UnquoteString(trimmed.substr(valStart, pos - valStart + 1));
                    ++pos;
                }
            } else {
                const std::size_t valStart = pos;
                while (pos < trimmed.size() && trimmed[pos] != ',' && trimmed[pos] != '}' &&
                       !std::isspace(static_cast<unsigned char>(trimmed[pos]))) {
                    ++pos;
                }
                value = std::string(TrimView(trimmed.substr(valStart, pos - valStart)));
            }
            if (!key.empty()) {
                cfg.values[key] = std::move(value);
            }
        }
        return cfg;
    }

    // INI / key=value line format
    std::size_t lineStart = 0;
    while (lineStart < text.size()) {
        std::size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) {
            lineEnd = text.size();
        }
        std::string_view line = TrimView(text.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;

        if (line.empty() || line.front() == '#' || line.front() == ';' || line.front() == '[') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = ToLowerAscii(TrimView(line.substr(0, eq)));
        std::string_view rhs = TrimView(line.substr(eq + 1));
        // Strip trailing inline comments when not quoted
        if (!rhs.empty() && rhs.front() != '"' && rhs.front() != '\'') {
            const std::size_t hashPos = rhs.find('#');
            if (hashPos != std::string_view::npos) {
                rhs = TrimView(rhs.substr(0, hashPos));
            }
        }
        if (!key.empty()) {
            cfg.values[key] = UnquoteString(rhs);
        }
    }
    return cfg;
}

ImportConfig LoadImportConfigForAsset(const std::filesystem::path& sourceAssetPath,
    std::vector<std::uint8_t>* outRawBytes) {
    std::filesystem::path sidecar = sourceAssetPath;
    sidecar += L".import";
    std::vector<std::uint8_t> raw;
    if (!ReadFileBytes(sidecar, raw)) {
        if (outRawBytes) {
            outRawBytes->clear();
        }
        return {};
    }
    if (outRawBytes) {
        *outRawBytes = raw;
    }
    return ParseImportConfigText({reinterpret_cast<const char*>(raw.data()), raw.size()});
}

RawImage DecodeImageFromFile(const std::filesystem::path& filePath, std::string_view debugName) {
    std::FILE* rawFile = nullptr;
    if (_wfopen_s(&rawFile, filePath.c_str(), L"rb") != 0 || !rawFile) {
        const std::string label = debugName.empty() ? WideToUtf8(filePath.wstring()) : std::string(debugName);
        throw std::runtime_error("Could not open image file: " + label);
    }
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* rawPixels = stbi_load_from_file(file.get(), &width, &height, &channels, STBI_rgb_alpha);
    return WrapStbiImage(rawPixels, width, height, debugName.empty() ? WideToUtf8(filePath.wstring()) : debugName);
}

RawImage DecodeImageFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName) {
    if (bytes.empty() || bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        const std::string label = debugName.empty() ? std::string("<memory>") : std::string(debugName);
        throw std::runtime_error("Image memory buffer size invalid: " + label);
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* rawPixels = stbi_load_from_memory(
        bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, STBI_rgb_alpha);
    return WrapStbiImage(rawPixels, width, height, debugName);
}

float LinearToSrgbFloat(float linear) noexcept {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    return c <= 0.0031308f ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

float SampleChannelNormalizedBilinear(const RawImage& img, float u, float v, std::size_t channel) noexcept {
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(img.width - 1);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(img.height - 1);
    const std::uint32_t x0 = static_cast<std::uint32_t>(fx);
    const std::uint32_t y0 = static_cast<std::uint32_t>(fy);
    const std::uint32_t x1 = std::min<std::uint32_t>(x0 + 1, img.width - 1);
    const std::uint32_t y1 = std::min<std::uint32_t>(y0 + 1, img.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto at = [&](std::uint32_t x, std::uint32_t y) noexcept -> float {
        const std::size_t idx = (static_cast<std::size_t>(y) * img.width + x) * 4u + channel;
        return static_cast<float>(img.rgba[idx]) * (1.0f / 255.0f);
    };
    const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
    const float bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return top + (bot - top) * ty;
}

RawImage BuildPackedOrmImage(const RawImage* mrImg, const RawImage* occImg, float occStrength) {
    RawImage out;
    out.width = mrImg ? mrImg->width : occImg->width;
    out.height = mrImg ? mrImg->height : occImg->height;
    const std::size_t pixelCount = static_cast<std::size_t>(out.width) * out.height;
    out.rgba.assign(pixelCount * 4u, 255u);

    const bool sameSizeOcc = occImg && occImg->width == out.width && occImg->height == out.height;
    const bool fullStrength = occStrength >= 0.999f;
    const float clampedStrength = std::clamp(occStrength, 0.0f, 1.0f);
    const float invWm1 = out.width > 1 ? (1.0f / static_cast<float>(out.width - 1)) : 0.0f;
    const float invHm1 = out.height > 1 ? (1.0f / static_cast<float>(out.height - 1)) : 0.0f;

    for (std::uint16_t y = 0; y < out.height; ++y) {
        const float v = static_cast<float>(y) * invHm1;
        for (std::uint16_t x = 0; x < out.width; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * out.width + x) * 4u;

            if (occImg) {
                float occ = 1.0f;
                if (sameSizeOcc) {
                    occ = static_cast<float>(occImg->rgba[idx]) * (1.0f / 255.0f);
                } else {
                    occ = SampleChannelNormalizedBilinear(*occImg, static_cast<float>(x) * invWm1, v, 0);
                }
                const float finalOcc = fullStrength ? occ : (1.0f + clampedStrength * (occ - 1.0f));
                out.rgba[idx + 0] = static_cast<std::uint8_t>(std::clamp(finalOcc, 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                out.rgba[idx + 0] = 255u;
            }

            if (mrImg) {
                out.rgba[idx + 1] = mrImg->rgba[idx + 1]; // Roughness
                out.rgba[idx + 2] = mrImg->rgba[idx + 2]; // Metallic
            } else {
                out.rgba[idx + 1] = 255u;
                out.rgba[idx + 2] = 255u;
            }
            out.rgba[idx + 3] = 255u;
        }
    }
    return out;
}

RawImage BuildObjOrmImage(const RawImage* roughImg, const RawImage* metalImg,
    float defaultRoughness, float defaultMetallic) {
    RawImage out;
    out.width = std::max(roughImg ? roughImg->width : std::uint16_t{1},
        metalImg ? metalImg->width : std::uint16_t{1});
    out.height = std::max(roughImg ? roughImg->height : std::uint16_t{1},
        metalImg ? metalImg->height : std::uint16_t{1});

    const std::uint8_t fallbackRough =
        static_cast<std::uint8_t>(std::clamp(defaultRoughness, 0.0f, 1.0f) * 255.0f + 0.5f);
    const std::uint8_t fallbackMetal =
        static_cast<std::uint8_t>(std::clamp(defaultMetallic, 0.0f, 1.0f) * 255.0f + 0.5f);

    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height * 4u, 255u);
    for (std::uint16_t y = 0; y < out.height; ++y) {
        const std::size_t ry = roughImg ? (static_cast<std::size_t>(y) * roughImg->height) / out.height : 0;
        const std::size_t my = metalImg ? (static_cast<std::size_t>(y) * metalImg->height) / out.height : 0;
        for (std::uint16_t x = 0; x < out.width; ++x) {
            const std::size_t dstIdx = (static_cast<std::size_t>(y) * out.width + x) * 4u;
            std::uint8_t g = fallbackRough;
            if (roughImg) {
                const std::size_t rx = (static_cast<std::size_t>(x) * roughImg->width) / out.width;
                g = roughImg->rgba[(ry * roughImg->width + rx) * 4u];
            }
            std::uint8_t b = fallbackMetal;
            if (metalImg) {
                const std::size_t mx = (static_cast<std::size_t>(x) * metalImg->width) / out.width;
                b = metalImg->rgba[(my * metalImg->width + mx) * 4u];
            }
            out.rgba[dstIdx + 0] = 255u;
            out.rgba[dstIdx + 1] = g;
            out.rgba[dstIdx + 2] = b;
            out.rgba[dstIdx + 3] = 255u;
        }
    }
    return out;
}

RawImage BuildFbxOrmImage(const RawImage* occImg, const RawImage* roughImg, const RawImage* metalImg,
    bool packedRoughMetal, bool roughIsGloss, float defaultRoughness, float defaultMetallic) {
    RawImage out;
    out.width = std::max({
        occImg ? occImg->width : std::uint16_t{1},
        roughImg ? roughImg->width : std::uint16_t{1},
        metalImg ? metalImg->width : std::uint16_t{1},
    });
    out.height = std::max({
        occImg ? occImg->height : std::uint16_t{1},
        roughImg ? roughImg->height : std::uint16_t{1},
        metalImg ? metalImg->height : std::uint16_t{1},
    });

    const std::size_t roughChannel = packedRoughMetal ? 1u : 0u;
    const std::size_t metalChannel = packedRoughMetal ? 2u : 0u;
    const std::uint8_t fallbackRough =
        static_cast<std::uint8_t>(std::clamp(defaultRoughness, 0.0f, 1.0f) * 255.0f + 0.5f);
    const std::uint8_t fallbackMetal =
        static_cast<std::uint8_t>(std::clamp(defaultMetallic, 0.0f, 1.0f) * 255.0f + 0.5f);
    const float invWm1 = out.width > 1 ? (1.0f / static_cast<float>(out.width - 1)) : 0.0f;
    const float invHm1 = out.height > 1 ? (1.0f / static_cast<float>(out.height - 1)) : 0.0f;

    const auto sampleCh = [&](const RawImage& img, std::uint16_t x, std::uint16_t y, std::size_t ch) noexcept {
        if (img.width == out.width && img.height == out.height) {
            return img.rgba[(static_cast<std::size_t>(y) * out.width + x) * 4u + ch];
        }
        const float val = SampleChannelNormalizedBilinear(
            img, static_cast<float>(x) * invWm1, static_cast<float>(y) * invHm1, ch);
        return static_cast<std::uint8_t>(std::clamp(val, 0.0f, 1.0f) * 255.0f + 0.5f);
    };

    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height * 4u, 255u);
    for (std::uint16_t y = 0; y < out.height; ++y) {
        for (std::uint16_t x = 0; x < out.width; ++x) {
            const std::size_t dstIdx = (static_cast<std::size_t>(y) * out.width + x) * 4u;
            const std::uint8_t ao = occImg ? sampleCh(*occImg, x, y, 0u) : std::uint8_t{255u};
            std::uint8_t rough = roughImg ? sampleCh(*roughImg, x, y, roughChannel) : fallbackRough;
            if (roughImg && roughIsGloss) {
                rough = static_cast<std::uint8_t>(255u - rough);
            }
            const std::uint8_t metal = metalImg ? sampleCh(*metalImg, x, y, metalChannel) : fallbackMetal;

            out.rgba[dstIdx + 0] = ao;
            out.rgba[dstIdx + 1] = rough;
            out.rgba[dstIdx + 2] = metal;
            out.rgba[dstIdx + 3] = 255u;
        }
    }
    return out;
}

template <typename Container>
bool ReadWholeFile(const std::filesystem::path& filePath, Container& out) {
    out.clear();
    std::FILE* rawFile = nullptr;
    if (_wfopen_s(&rawFile, filePath.c_str(), L"rb") != 0 || !rawFile) {
        return false;
    }
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);

    if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
        return false;
    }
    const __int64 fileSize = _ftelli64(file.get());
    if (fileSize < 0 || _fseeki64(file.get(), 0, SEEK_SET) != 0) {
        return false;
    }

    out.resize(static_cast<std::size_t>(fileSize));
    if (fileSize > 0 && std::fread(out.data(), 1, out.size(), file.get()) != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

} // namespace gck::cooker
