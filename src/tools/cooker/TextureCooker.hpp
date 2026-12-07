#pragma once

#include "CookerCommon.hpp"
#include "core/AssetFormat.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace gck::cooker {

enum class TextureUsage : std::uint8_t {
    Albedo = 0,
    Normal = 1,
    Linear = 2, // ORM / Roughness / Metallic / AO
    Sprite = 3, // 2D / UI (uncompressed RGBA8_SRGB for exact CPU alpha contour)
    Mask = 4,   // Single-channel mask (BC4_UNORM)
};

struct TextureCookSettings {
    TextureUsage usage = TextureUsage::Albedo;
    GtexPixelFormat format = GtexPixelFormat::BC7_RGBA_SRGB;
    bool generateMipmaps = true;
    bool premultiplyAlpha = false;
    int bc7QualityLevel = 1; // 0 (fast) .. 4 (ultra)
};

// Must be called once on the main thread before spawning worker threads!
void InitTextureEncoders() noexcept;

// Infers smart texture cook settings from logical path + optional .import overrides.
TextureCookSettings ResolveTextureCookSettings(std::string_view logicalPath, const ImportConfig& cfg);

// Builds settings for a model's embedded/synthesized texture by role.
TextureCookSettings MakeModelTextureCookSettings(TextureUsage usage, int bc7QualityLevel = 1) noexcept;

// Encodes a RawImage into a complete binary .gtex payload (header + mip descs + compressed/raw mips).
std::vector<std::uint8_t> CookImageToGtexBytes(const RawImage& image, const TextureCookSettings& settings);

// Cooks a RawImage and atomically writes the resulting .gtex file.
void CookImageToGtexFile(const RawImage& image, const TextureCookSettings& settings,
    const std::filesystem::path& outPath);

// Decodes a source image file and cooks it to .gtex.
void CookTextureFileToGtex(const std::filesystem::path& sourcePath, std::string_view logicalPath,
    const ImportConfig& importCfg, const std::filesystem::path& outPath);

} // namespace gck::cooker
