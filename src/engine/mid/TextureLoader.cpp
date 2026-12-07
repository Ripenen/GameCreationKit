#include "mid/TextureLoader.hpp"

#include "core/AssetPath.hpp"

#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

namespace gck {
namespace {

std::string FormatLabel(std::string_view debugName, const char* fallback) {
    return debugName.empty() ? std::string(fallback) : std::string(debugName);
}

void ParseGtexHeaderAndMips(std::span<const std::uint8_t> bytes, GtexHeader& outHeader,
    std::vector<GtexMipDesc>& outMips, std::string_view debugName) {
    const std::string label = FormatLabel(debugName, "<gtex>");
    if (bytes.size() < sizeof(GtexHeader)) {
        throw std::runtime_error("Texture asset '" + label + "' is truncated (smaller than GtexHeader)");
    }

    std::memcpy(&outHeader, bytes.data(), sizeof(GtexHeader));
    if (!ValidateAssetHeader(outHeader.common, kGtexMagic, kGtexFormatVersion, sizeof(GtexHeader))) {
        throw std::runtime_error("Texture asset '" + label + "' is not a valid v" +
            std::to_string(kGtexFormatVersion) + " .gtex file");
    }
    if (outHeader.width == 0u || outHeader.height == 0u ||
        outHeader.width > std::numeric_limits<std::uint16_t>::max() ||
        outHeader.height > std::numeric_limits<std::uint16_t>::max()) {
        throw std::runtime_error("Texture asset '" + label + "' dimensions are out of range");
    }
    if (outHeader.mipCount == 0u || outHeader.mipCount > 16u ||
        outHeader.arrayLayers == 0u || outHeader.arrayLayers > 2048u) {
        throw std::runtime_error("Texture asset '" + label + "' has invalid mipCount or arrayLayers");
    }
    if (outHeader.format == GtexPixelFormat::Unknown || GtexBlockBytes(outHeader.format) == 0u) {
        throw std::runtime_error("Texture asset '" + label + "' has an unsupported pixel format");
    }

    const std::uint64_t totalSlices =
        static_cast<std::uint64_t>(outHeader.mipCount) * static_cast<std::uint64_t>(outHeader.arrayLayers);
    const std::uint64_t mipTableOffset = outHeader.common.headerSize;
    const std::uint64_t mipTableBytes = totalSlices * sizeof(GtexMipDesc);
    if (mipTableOffset > bytes.size() || mipTableBytes > bytes.size() - mipTableOffset) {
        throw std::runtime_error("Texture asset '" + label + "' mip descriptor table exceeds file size");
    }

    outMips.resize(static_cast<std::size_t>(totalSlices));
    std::memcpy(outMips.data(), bytes.data() + mipTableOffset, static_cast<std::size_t>(mipTableBytes));

    for (std::size_t i = 0; i < outMips.size(); ++i) {
        const GtexMipDesc& mip = outMips[i];
        if (mip.width == 0u || mip.height == 0u ||
            mip.width > std::numeric_limits<std::uint16_t>::max() ||
            mip.height > std::numeric_limits<std::uint16_t>::max()) {
            throw std::runtime_error("Texture asset '" + label + "' mip " + std::to_string(i) +
                " has invalid dimensions");
        }
        const std::uint32_t minRowPitch = GtexRowPitch(outHeader.format, mip.width);
        const std::uint32_t minRowCount = GtexRowCount(outHeader.format, mip.height);
        if (mip.rowPitch < minRowPitch || mip.rowCount < minRowCount) {
            throw std::runtime_error("Texture asset '" + label + "' mip " + std::to_string(i) +
                " has invalid row pitch or row count");
        }
        const std::uint64_t requiredBytes =
            static_cast<std::uint64_t>(mip.rowPitch) * static_cast<std::uint64_t>(mip.rowCount);
        if (mip.dataSize < requiredBytes || mip.dataOffset > bytes.size() ||
            mip.dataSize > bytes.size() - mip.dataOffset) {
            throw std::runtime_error("Texture asset '" + label + "' mip " + std::to_string(i) +
                " payload is out of bounds");
        }
    }
}

std::vector<std::uint8_t> ReadCookedTextureAssetBytes(std::string_view resourceName) {
    if (resourceName.empty()) {
        throw std::invalid_argument("Texture asset path must not be empty");
    }
    std::vector<std::uint8_t> bytes;
    const std::string cookedPath = MapSourceToCookedPath(resourceName);
    if (ReadAssetBytes(cookedPath, bytes)) {
        return bytes;
    }
    if (cookedPath != resourceName && ReadAssetBytes(resourceName, bytes)) {
        return bytes;
    }
    throw std::runtime_error("Could not load cooked texture asset '" + std::string(resourceName) +
        "' (resolved '" + cookedPath + "')");
}

} // namespace

void LoadedImage::Deleter::operator()(std::uint8_t* pixels) const noexcept {
    delete[] pixels;
}

LoadedGtex LoadAssetGtex(std::string_view resourceName) {
    LoadedGtex result{};
    result.fileBytes = ReadCookedTextureAssetBytes(resourceName);
    ParseGtexHeaderAndMips(result.fileBytes, result.header, result.mips, resourceName);
    return result;
}

LoadedGtex LoadGtexFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName) {
    LoadedGtex result{};
    ParseGtexHeaderAndMips(bytes, result.header, result.mips, debugName);
    result.fileBytes.assign(bytes.begin(), bytes.end());
    return result;
}

LoadedImage LoadImageFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName) {
    const std::string label = FormatLabel(debugName, "<memory>");
    GtexHeader header{};
    std::vector<GtexMipDesc> mips;
    ParseGtexHeaderAndMips(bytes, header, mips, label);

    if (header.format != GtexPixelFormat::RGBA8_SRGB && header.format != GtexPixelFormat::RGBA8_UNORM) {
        throw std::runtime_error("CPU image decode for '" + label +
            "' requires an uncompressed RGBA8 .gtex texture (BCn textures must be loaded directly on GPU)");
    }

    const GtexMipDesc& mip0 = mips[0];
    const std::size_t dstRowBytes = static_cast<std::size_t>(mip0.width) * 4u;
    const std::size_t totalBytes = dstRowBytes * static_cast<std::size_t>(mip0.height);
    std::unique_ptr<std::uint8_t[], LoadedImage::Deleter> pixels(new std::uint8_t[totalBytes]);

    const std::uint8_t* src = bytes.data() + mip0.dataOffset;
    if (mip0.rowPitch == dstRowBytes) {
        std::memcpy(pixels.get(), src, totalBytes);
    } else {
        for (std::uint32_t y = 0; y < mip0.height; ++y) {
            std::memcpy(pixels.get() + static_cast<std::size_t>(y) * dstRowBytes,
                src + static_cast<std::size_t>(y) * mip0.rowPitch, dstRowBytes);
        }
    }

    return {
        static_cast<std::uint16_t>(mip0.width),
        static_cast<std::uint16_t>(mip0.height),
        std::move(pixels),
    };
}

LoadedImage LoadImageFromFile(const std::filesystem::path& filePath, std::string_view debugName) {
    const std::string label = debugName.empty() ? filePath.string() : std::string(debugName);
    std::FILE* rawFile = nullptr;
    if (_wfopen_s(&rawFile, filePath.c_str(), L"rb") != 0 || !rawFile) {
        throw std::runtime_error("Could not open texture asset: " + label);
    }
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);

    if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
        throw std::runtime_error("Could not seek texture asset: " + label);
    }
    const std::int64_t fileSize = _ftelli64(file.get());
    if (fileSize <= 0 || _fseeki64(file.get(), 0, SEEK_SET) != 0) {
        throw std::runtime_error("Texture asset file is empty or unreadable: " + label);
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
    if (std::fread(bytes.data(), 1, bytes.size(), file.get()) != bytes.size()) {
        throw std::runtime_error("Could not read texture asset: " + label);
    }
    return LoadImageFromMemory(bytes, label);
}

LoadedImage LoadAssetImage(std::string_view resourceName) {
    const std::vector<std::uint8_t> bytes = ReadCookedTextureAssetBytes(resourceName);
    return LoadImageFromMemory(bytes, resourceName);
}

} // namespace gck
