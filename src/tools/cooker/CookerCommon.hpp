#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gck::cooker {

struct RawImage {
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::vector<std::uint8_t> rgba;

    [[nodiscard]] bool Empty() const noexcept { return width == 0 || height == 0 || rgba.empty(); }
};

struct ImportConfig {
    std::unordered_map<std::string, std::string> values; // lowercase keys

    [[nodiscard]] bool Empty() const noexcept { return values.empty(); }
    [[nodiscard]] std::optional<std::string_view> GetString(std::string_view keyLower) const noexcept;
    [[nodiscard]] std::optional<bool> GetBool(std::string_view keyLower) const noexcept;
    [[nodiscard]] std::optional<int> GetInt(std::string_view keyLower) const noexcept;
};

// UTF-8 / Win32 path helpers
std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);
std::string ToLowerAscii(std::string_view text);
std::string NormalizeLogicalPath(std::string_view rawPath);
std::string SanitizeFilenameComponent(std::string_view raw);
bool IsSubpathSafe(const std::filesystem::path& candidate, const std::filesystem::path& allowedDir);
bool HasExtensionCI(const std::filesystem::path& path, std::string_view expectedLower);

// File I/O helpers
bool ReadFileBytes(const std::filesystem::path& filePath, std::vector<std::uint8_t>& outBytes);
bool ReadFileToString(const std::filesystem::path& filePath, std::string& outText);
void WriteFileBytesAtomic(const std::filesystem::path& filePath, std::span<const std::uint8_t> bytes);

// FNV-1a 64-bit byte hashing (incremental)
inline constexpr std::uint64_t kFnv1aOffsetBasis = 14695981039346656037ull;
inline constexpr std::uint64_t kFnv1aPrime = 1099511628211ull;

std::uint64_t HashBytesFnv1a64(std::span<const std::uint8_t> data, std::uint64_t seed = kFnv1aOffsetBasis) noexcept;
std::uint64_t HashStringFnv1a64(std::string_view text, std::uint64_t seed = kFnv1aOffsetBasis) noexcept;

// .import sidecar config parser (supports both key=value INI and flat JSON without external deps)
ImportConfig ParseImportConfigText(std::string_view text);
ImportConfig LoadImportConfigForAsset(const std::filesystem::path& sourceAssetPath,
    std::vector<std::uint8_t>* outRawBytes = nullptr);

// Image decoding (stb_image) & ORM channel packing
RawImage DecodeImageFromFile(const std::filesystem::path& filePath, std::string_view debugName = {});
RawImage DecodeImageFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName = {});

float LinearToSrgbFloat(float linear) noexcept;
float SampleChannelNormalizedBilinear(const RawImage& img, float u, float v, std::size_t channel) noexcept;

RawImage BuildPackedOrmImage(const RawImage* mrImg, const RawImage* occImg, float occStrength);
RawImage BuildObjOrmImage(const RawImage* roughImg, const RawImage* metalImg,
    float defaultRoughness, float defaultMetallic);
RawImage BuildFbxOrmImage(const RawImage* occImg, const RawImage* roughImg, const RawImage* metalImg,
    bool packedRoughMetal, bool roughIsGloss, float defaultRoughness, float defaultMetallic);

} // namespace gck::cooker
