#pragma once

#include "Export.hpp"
#include "core/AssetFormat.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gck {

struct LoadedImage final {
    struct Deleter {
        GCK_ENGINE_API void operator()(std::uint8_t* pixels) const noexcept;
    };

    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::unique_ptr<std::uint8_t[], Deleter> pixels;

    std::span<const std::uint8_t> Rgba() const noexcept {
        return {pixels.get(), static_cast<std::size_t>(width) * height * 4};
    }
};

struct LoadedGtex final {
    GtexHeader header{};
    std::vector<GtexMipDesc> mips;
    std::vector<std::uint8_t> fileBytes;

    std::span<const std::uint8_t> MipData(std::uint32_t mip, std::uint32_t layer = 0) const noexcept {
        if (mip >= header.mipCount || layer >= header.arrayLayers) {
            return {};
        }
        const std::size_t idx = static_cast<std::size_t>(layer) * header.mipCount + mip;
        if (idx >= mips.size()) {
            return {};
        }
        const GtexMipDesc& desc = mips[idx];
        return {fileBytes.data() + desc.dataOffset, static_cast<std::size_t>(desc.dataSize)};
    }

    std::uint32_t MipWidth(std::uint32_t mip) const noexcept {
        if (mip >= header.mipCount || mip >= mips.size()) {
            return 0;
        }
        return mips[mip].width;
    }

    std::uint32_t MipHeight(std::uint32_t mip) const noexcept {
        if (mip >= header.mipCount || mip >= mips.size()) {
            return 0;
        }
        return mips[mip].height;
    }
};

struct PreparedTextureUpload {
    std::string_view assetPath;
    const LoadedGtex* gtex = nullptr;
};

// Loads a cooked .gtex texture via AssetPath VFS (loose assets/ override or mounted .gpack).
// Legacy image extensions (.png/.jpg/.jpeg/.tga/.bmp) are transparently mapped to .gtex.
GCK_ENGINE_API LoadedGtex LoadAssetGtex(std::string_view resourceName);

// Parses and validates a .gtex texture from an in-memory buffer.
GCK_ENGINE_API LoadedGtex LoadGtexFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName = {});

// Loads mip 0 of a cooked RGBA8 .gtex texture for CPU pixel access (e.g., SpriteMesh alpha contour).
GCK_ENGINE_API LoadedImage LoadAssetImage(std::string_view resourceName);
GCK_ENGINE_API LoadedImage LoadImageFromFile(const std::filesystem::path& filePath, std::string_view debugName = {});
GCK_ENGINE_API LoadedImage LoadImageFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName = {});

} // namespace gck
