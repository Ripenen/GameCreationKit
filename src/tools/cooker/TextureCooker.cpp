#include "TextureCooker.hpp"

#pragma warning(push, 0)
#include <bc7enc.h>
#include <rgbcx.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace gck::cooker {
namespace {

std::uint16_t ComputeMipCount(std::uint16_t width, std::uint16_t height) noexcept {
    std::uint16_t dim = std::max(width, height);
    std::uint16_t mips = 1;
    while (dim > 1) {
        dim >>= 1;
        ++mips;
    }
    return mips;
}

const std::array<float, 256>& SrgbToLinearLut() noexcept {
    static const std::array<float, 256> lut = []() {
        std::array<float, 256> table{};
        for (std::size_t i = 0; i < 256; ++i) {
            const float f = static_cast<float>(i) * (1.0f / 255.0f);
            table[i] = f <= 0.04045f ? (f / 12.92f) : std::pow((f + 0.055f) / 1.055f, 2.4f);
        }
        return table;
    }();
    return lut;
}

std::uint8_t LinearToSrgbU8(float f) noexcept {
    const float c = std::clamp(f, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return static_cast<std::uint8_t>(std::clamp(s, 0.0f, 1.0f) * 255.0f + 0.5f);
}

enum class MipFilterMode : std::uint8_t {
    Srgb,
    Linear,
    NormalRenormalize,
};

struct MipLevelRgba {
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::vector<std::uint8_t> rgba;
};

void ApplyPremultiplyAlpha(std::vector<std::uint8_t>& rgba, bool srgb) noexcept {
    const auto& srgbLut = SrgbToLinearLut();
    const std::size_t pixelCount = rgba.size() / 4u;
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const std::size_t idx = i * 4u;
        const float a = static_cast<float>(rgba[idx + 3]) * (1.0f / 255.0f);
        if (srgb) {
            for (std::size_t c = 0; c < 3; ++c) {
                rgba[idx + c] = LinearToSrgbU8(srgbLut[rgba[idx + c]] * a);
            }
        } else {
            for (std::size_t c = 0; c < 3; ++c) {
                const float lin = static_cast<float>(rgba[idx + c]) * (1.0f / 255.0f) * a;
                rgba[idx + c] = static_cast<std::uint8_t>(std::clamp(lin, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }
}

std::vector<MipLevelRgba> BuildMipChain(const RawImage& base, bool generateMipmaps, MipFilterMode mode,
    bool premultiplyAlpha) {
    const std::uint16_t mipCount = generateMipmaps ? ComputeMipCount(base.width, base.height) : std::uint16_t{1};
    std::vector<MipLevelRgba> mips;
    mips.reserve(mipCount);

    MipLevelRgba level0{base.width, base.height, base.rgba};
    if (premultiplyAlpha && mode != MipFilterMode::NormalRenormalize) {
        ApplyPremultiplyAlpha(level0.rgba, mode == MipFilterMode::Srgb);
    }
    mips.push_back(std::move(level0));

    const auto& srgbLut = SrgbToLinearLut();

    for (std::uint16_t level = 1; level < mipCount; ++level) {
        const MipLevelRgba& prev = mips[level - 1];
        const std::uint16_t w = std::max<std::uint16_t>(prev.width / 2, 1);
        const std::uint16_t h = std::max<std::uint16_t>(prev.height / 2, 1);
        std::vector<std::uint8_t> dst(static_cast<std::size_t>(w) * h * 4u);

        for (std::uint16_t y = 0; y < h; ++y) {
            const std::uint32_t sy0 = std::min<std::uint32_t>(y * 2u, prev.height - 1u);
            const std::uint32_t sy1 = std::min<std::uint32_t>(y * 2u + 1u, prev.height - 1u);
            for (std::uint16_t x = 0; x < w; ++x) {
                const std::uint32_t sx0 = std::min<std::uint32_t>(x * 2u, prev.width - 1u);
                const std::uint32_t sx1 = std::min<std::uint32_t>(x * 2u + 1u, prev.width - 1u);

                const std::size_t p00 = (static_cast<std::size_t>(sy0) * prev.width + sx0) * 4u;
                const std::size_t p10 = (static_cast<std::size_t>(sy0) * prev.width + sx1) * 4u;
                const std::size_t p01 = (static_cast<std::size_t>(sy1) * prev.width + sx0) * 4u;
                const std::size_t p11 = (static_cast<std::size_t>(sy1) * prev.width + sx1) * 4u;
                const std::size_t out = (static_cast<std::size_t>(y) * w + x) * 4u;

                if (mode == MipFilterMode::Srgb) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        const float avg = 0.25f * (srgbLut[prev.rgba[p00 + c]] + srgbLut[prev.rgba[p10 + c]] +
                            srgbLut[prev.rgba[p01 + c]] + srgbLut[prev.rgba[p11 + c]]);
                        dst[out + c] = LinearToSrgbU8(avg);
                    }
                    dst[out + 3] = static_cast<std::uint8_t>(
                        (prev.rgba[p00 + 3] + prev.rgba[p10 + 3] + prev.rgba[p01 + 3] + prev.rgba[p11 + 3] + 2u) / 4u);
                } else if (mode == MipFilterMode::NormalRenormalize) {
                    const auto unpackN = [&](std::size_t p, float& nx, float& ny, float& nz) noexcept {
                        nx = static_cast<float>(prev.rgba[p + 0]) * (2.0f / 255.0f) - 1.0f;
                        ny = static_cast<float>(prev.rgba[p + 1]) * (2.0f / 255.0f) - 1.0f;
                        const float rawZ = static_cast<float>(prev.rgba[p + 2]) * (2.0f / 255.0f) - 1.0f;
                        // Reconstruct positive Z if source blue channel was flat/missing
                        const float xySq = nx * nx + ny * ny;
                        nz = (rawZ > 0.0f) ? rawZ : std::sqrt(std::max(0.0f, 1.0f - xySq));
                    };
                    float nx0, ny0, nz0, nx1, ny1, nz1, nx2, ny2, nz2, nx3, ny3, nz3;
                    unpackN(p00, nx0, ny0, nz0);
                    unpackN(p10, nx1, ny1, nz1);
                    unpackN(p01, nx2, ny2, nz2);
                    unpackN(p11, nx3, ny3, nz3);

                    float nx = 0.25f * (nx0 + nx1 + nx2 + nx3);
                    float ny = 0.25f * (ny0 + ny1 + ny2 + ny3);
                    float nz = 0.25f * (nz0 + nz1 + nz2 + nz3);
                    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-5f) {
                        const float inv = 1.0f / len;
                        nx *= inv;
                        ny *= inv;
                        nz = std::max(0.0f, nz * inv);
                    } else {
                        nx = 0.0f;
                        ny = 0.0f;
                        nz = 1.0f;
                    }
                    dst[out + 0] = static_cast<std::uint8_t>(std::clamp(nx * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                    dst[out + 1] = static_cast<std::uint8_t>(std::clamp(ny * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                    dst[out + 2] = static_cast<std::uint8_t>(std::clamp(nz * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                    dst[out + 3] = 255u;
                } else {
                    for (std::size_t c = 0; c < 4; ++c) {
                        dst[out + c] = static_cast<std::uint8_t>(
                            (prev.rgba[p00 + c] + prev.rgba[p10 + c] + prev.rgba[p01 + c] + prev.rgba[p11 + c] + 2u) / 4u);
                    }
                }
            }
        }
        mips.push_back({w, h, std::move(dst)});
    }
    return mips;
}

void GatherBlock4x4(const MipLevelRgba& mip, std::uint32_t bx, std::uint32_t by, std::uint8_t dstBlock[64]) noexcept {
    const std::uint32_t baseX = bx * 4u;
    const std::uint32_t baseY = by * 4u;
    for (std::uint32_t py = 0; py < 4u; ++py) {
        const std::uint32_t sy = std::min<std::uint32_t>(baseY + py, mip.height - 1u);
        for (std::uint32_t px = 0; px < 4u; ++px) {
            const std::uint32_t sx = std::min<std::uint32_t>(baseX + px, mip.width - 1u);
            const std::size_t srcIdx = (static_cast<std::size_t>(sy) * mip.width + sx) * 4u;
            const std::size_t dstIdx = (static_cast<std::size_t>(py) * 4u + px) * 4u;
            dstBlock[dstIdx + 0] = mip.rgba[srcIdx + 0];
            dstBlock[dstIdx + 1] = mip.rgba[srcIdx + 1];
            dstBlock[dstIdx + 2] = mip.rgba[srcIdx + 2];
            dstBlock[dstIdx + 3] = mip.rgba[srcIdx + 3];
        }
    }
}

bc7enc_compress_block_params MakeBc7Params(bool perceptual, int qualityLevel) noexcept {
    bc7enc_compress_block_params params{};
    bc7enc_compress_block_params_init(&params);
    if (perceptual) {
        bc7enc_compress_block_params_init_perceptual_weights(&params);
    } else {
        bc7enc_compress_block_params_init_linear_weights(&params);
    }
    const int clamped = std::clamp(qualityLevel, 0, 4);
    switch (clamped) {
    case 0:
        params.m_max_partitions = 8;
        params.m_uber_level = 0;
        params.m_try_least_squares = false;
        break;
    case 1:
        params.m_max_partitions = 16;
        params.m_uber_level = 0;
        break;
    case 2:
        params.m_max_partitions = 32;
        params.m_uber_level = 1;
        break;
    case 3:
        params.m_max_partitions = 64;
        params.m_uber_level = 2;
        break;
    default:
        params.m_max_partitions = BC7ENC_MAX_PARTITIONS;
        params.m_uber_level = 3;
        break;
    }
    return params;
}

std::vector<std::uint8_t> EncodeMipSlice(const MipLevelRgba& mip, GtexPixelFormat format, int bc7QualityLevel) {
    if (!GtexIsBlockCompressed(format)) {
        return mip.rgba;
    }

    const std::uint32_t blocksX = (mip.width + 3u) / 4u;
    const std::uint32_t blocksY = (mip.height + 3u) / 4u;
    const std::uint32_t blockBytes = GtexBlockBytes(format);
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(blocksX) * blocksY * blockBytes);

    const bool perceptualBc7 = (format == GtexPixelFormat::BC7_RGBA_SRGB);
    const bc7enc_compress_block_params bc7Params = MakeBc7Params(perceptualBc7, bc7QualityLevel);

    alignas(16) std::uint8_t blockRgba[64]{};
    for (std::uint32_t by = 0; by < blocksY; ++by) {
        for (std::uint32_t bx = 0; bx < blocksX; ++bx) {
            GatherBlock4x4(mip, bx, by, blockRgba);
            std::uint8_t* dst = encoded.data() +
                (static_cast<std::size_t>(by) * blocksX + bx) * blockBytes;

            switch (format) {
            case GtexPixelFormat::BC7_RGBA_SRGB:
            case GtexPixelFormat::BC7_RGBA_UNORM:
                bc7enc_compress_block(dst, blockRgba, &bc7Params);
                break;
            case GtexPixelFormat::BC5_UNORM:
                rgbcx::encode_bc5_hq(dst, blockRgba, 0u, 1u, 4u);
                break;
            case GtexPixelFormat::BC4_UNORM:
                rgbcx::encode_bc4_hq(dst, blockRgba, 4u);
                break;
            case GtexPixelFormat::BC1_RGBA_SRGB:
            case GtexPixelFormat::BC1_RGBA_UNORM:
                rgbcx::encode_bc1(10u, dst, blockRgba, /*allow_3color=*/true, /*use_transparent_for_black=*/false);
                break;
            default:
                throw std::runtime_error("Unsupported block-compressed GtexPixelFormat");
            }
        }
    }
    return encoded;
}

bool ContainsAnyToken(std::string_view lowerText, std::initializer_list<std::string_view> tokens) noexcept {
    for (std::string_view tok : tokens) {
        if (lowerText.find(tok) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

void InitTextureEncoders() noexcept {
    bc7enc_compress_block_init();
    rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
}

TextureCookSettings MakeModelTextureCookSettings(TextureUsage usage, int bc7QualityLevel) noexcept {
    TextureCookSettings settings{};
    settings.usage = usage;
    settings.bc7QualityLevel = std::clamp(bc7QualityLevel, 0, 4);
    switch (usage) {
    case TextureUsage::Normal:
        settings.format = GtexPixelFormat::BC5_UNORM;
        settings.generateMipmaps = true;
        break;
    case TextureUsage::Linear:
        settings.format = GtexPixelFormat::BC7_RGBA_UNORM;
        settings.generateMipmaps = true;
        break;
    case TextureUsage::Sprite:
        settings.format = GtexPixelFormat::RGBA8_SRGB;
        settings.generateMipmaps = false;
        break;
    case TextureUsage::Mask:
        settings.format = GtexPixelFormat::BC4_UNORM;
        settings.generateMipmaps = true;
        break;
    case TextureUsage::Albedo:
    default:
        settings.format = GtexPixelFormat::BC7_RGBA_SRGB;
        settings.generateMipmaps = true;
        break;
    }
    return settings;
}

TextureCookSettings ResolveTextureCookSettings(std::string_view logicalPath, const ImportConfig& cfg) {
    const std::string lowerPath = NormalizeAssetPath(logicalPath);
    const std::size_t slashPos = lowerPath.find_last_of('/');
    const std::string_view fileName = (slashPos == std::string::npos)
        ? std::string_view(lowerPath)
        : std::string_view(lowerPath).substr(slashPos + 1);

    // 1. Smart default usage from path/filename conventions
    TextureUsage usage = TextureUsage::Albedo;
    if (lowerPath.rfind("sprites/", 0) == 0 || lowerPath.rfind("ui/", 0) == 0 ||
        lowerPath.find("/sprites/") != std::string::npos || lowerPath.find("/ui/") != std::string::npos) {
        usage = TextureUsage::Sprite;
    } else if (ContainsAnyToken(fileName, {"_normal", "-normal", "_nrm", "-nrm"})) {
        usage = TextureUsage::Normal;
    } else if (ContainsAnyToken(fileName, {"_orm", "_roughness", "_metallic", "_ao", "_metalness", "_gloss"})) {
        usage = TextureUsage::Linear;
    }

    // 2. Apply optional .import "usage" override
    if (const auto usageVal = cfg.GetString("usage")) {
        const std::string u = ToLowerAscii(*usageVal);
        if (u == "normal" || u == "normalmap") {
            usage = TextureUsage::Normal;
        } else if (u == "orm" || u == "linear" || u == "data" || u == "roughness" || u == "metallic" || u == "ao") {
            usage = TextureUsage::Linear;
        } else if (u == "sprite" || u == "ui" || u == "2d") {
            usage = TextureUsage::Sprite;
        } else if (u == "mask" || u == "height" || u == "grayscale") {
            usage = TextureUsage::Mask;
        } else if (u == "albedo" || u == "color" || u == "diffuse") {
            usage = TextureUsage::Albedo;
        }
    }

    int bc7Level = 1;
    if (const auto q = cfg.GetInt("bc7level")) {
        bc7Level = *q;
    } else if (const auto q2 = cfg.GetInt("quality")) {
        bc7Level = *q2;
    }

    TextureCookSettings settings = MakeModelTextureCookSettings(usage, bc7Level);

    // 3. Apply optional sRGB override before resolving explicit compression
    bool isSrgb = GtexIsSrgb(settings.format);
    if (const auto srgbOpt = cfg.GetBool("srgb")) {
        isSrgb = *srgbOpt;
    }

    // 4. Apply optional compression override
    if (const auto compVal = cfg.GetString("compression")) {
        const std::string c = ToLowerAscii(*compVal);
        if (c == "rgba8" || c == "uncompressed" || c == "none") {
            settings.format = isSrgb ? GtexPixelFormat::RGBA8_SRGB : GtexPixelFormat::RGBA8_UNORM;
        } else if (c == "bc7") {
            settings.format = isSrgb ? GtexPixelFormat::BC7_RGBA_SRGB : GtexPixelFormat::BC7_RGBA_UNORM;
        } else if (c == "bc5") {
            settings.format = GtexPixelFormat::BC5_UNORM;
            isSrgb = false;
        } else if (c == "bc4") {
            settings.format = GtexPixelFormat::BC4_UNORM;
            isSrgb = false;
        } else if (c == "bc1" || c == "dxt1") {
            settings.format = isSrgb ? GtexPixelFormat::BC1_RGBA_SRGB : GtexPixelFormat::BC1_RGBA_UNORM;
        }
    } else if (cfg.GetBool("srgb").has_value()) {
        // Re-sync format with explicit srgb flag when compression wasn't overridden
        switch (settings.format) {
        case GtexPixelFormat::RGBA8_SRGB:
        case GtexPixelFormat::RGBA8_UNORM:
            settings.format = isSrgb ? GtexPixelFormat::RGBA8_SRGB : GtexPixelFormat::RGBA8_UNORM;
            break;
        case GtexPixelFormat::BC1_RGBA_SRGB:
        case GtexPixelFormat::BC1_RGBA_UNORM:
            settings.format = isSrgb ? GtexPixelFormat::BC1_RGBA_SRGB : GtexPixelFormat::BC1_RGBA_UNORM;
            break;
        case GtexPixelFormat::BC7_RGBA_SRGB:
        case GtexPixelFormat::BC7_RGBA_UNORM:
            settings.format = isSrgb ? GtexPixelFormat::BC7_RGBA_SRGB : GtexPixelFormat::BC7_RGBA_UNORM;
            break;
        default:
            break;
        }
    }

    if (const auto mipsOpt = cfg.GetBool("mipmaps")) {
        settings.generateMipmaps = *mipsOpt;
    }
    if (const auto pmaOpt = cfg.GetBool("premultiplyalpha")) {
        settings.premultiplyAlpha = *pmaOpt;
    } else if (const auto pmaOpt2 = cfg.GetBool("premultipliedalpha")) {
        settings.premultiplyAlpha = *pmaOpt2;
    }

    return settings;
}

std::vector<std::uint8_t> CookImageToGtexBytes(const RawImage& image, const TextureCookSettings& settings) {
    if (image.Empty()) {
        throw std::invalid_argument("Cannot cook empty RawImage to .gtex");
    }

    MipFilterMode filterMode = MipFilterMode::Linear;
    if (settings.usage == TextureUsage::Normal || settings.format == GtexPixelFormat::BC5_UNORM) {
        filterMode = MipFilterMode::NormalRenormalize;
    } else if (GtexIsSrgb(settings.format)) {
        filterMode = MipFilterMode::Srgb;
    }

    const std::vector<MipLevelRgba> rgbaMips = BuildMipChain(
        image, settings.generateMipmaps, filterMode, settings.premultiplyAlpha);

    const std::uint32_t mipCount = static_cast<std::uint32_t>(rgbaMips.size());
    std::vector<std::vector<std::uint8_t>> encodedMips(mipCount);
    for (std::uint32_t m = 0; m < mipCount; ++m) {
        encodedMips[m] = EncodeMipSlice(rgbaMips[m], settings.format, settings.bc7QualityLevel);
    }

    std::uint32_t flags = 0;
    if (settings.format == GtexPixelFormat::BC5_UNORM || settings.usage == TextureUsage::Normal) {
        flags |= static_cast<std::uint32_t>(GtexFlags::NormalMapBC5);
    }
    if (GtexIsSrgb(settings.format)) {
        flags |= static_cast<std::uint32_t>(GtexFlags::Srgb);
    }
    if (settings.premultiplyAlpha) {
        flags |= static_cast<std::uint32_t>(GtexFlags::PremultipliedAlpha);
    }

    const std::uint64_t mipTableOffset = sizeof(GtexHeader);
    const std::uint64_t mipTableBytes = static_cast<std::uint64_t>(mipCount) * sizeof(GtexMipDesc);
    std::uint64_t cursor = AssetAlignUp(mipTableOffset + mipTableBytes, 16);

    std::vector<GtexMipDesc> mipDescs(mipCount);
    for (std::uint32_t m = 0; m < mipCount; ++m) {
        const std::uint32_t w = rgbaMips[m].width;
        const std::uint32_t h = rgbaMips[m].height;
        const std::uint64_t sliceSize = static_cast<std::uint64_t>(encodedMips[m].size());
        mipDescs[m] = {
            .dataOffset = cursor,
            .dataSize = sliceSize,
            .rowPitch = GtexRowPitch(settings.format, w),
            .width = w,
            .height = h,
            .rowCount = GtexRowCount(settings.format, h),
        };
        cursor = AssetAlignUp(cursor + sliceSize, 16);
    }

    GtexHeader hdr{};
    hdr.common = MakeAssetHeader(kGtexMagic, kGtexFormatVersion, flags, sizeof(GtexHeader));
    hdr.width = image.width;
    hdr.height = image.height;
    hdr.mipCount = mipCount;
    hdr.arrayLayers = 1;
    hdr.format = settings.format;
    hdr.flags = flags;

    std::vector<std::uint8_t> out(static_cast<std::size_t>(cursor), 0u);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    std::memcpy(out.data() + mipTableOffset, mipDescs.data(), static_cast<std::size_t>(mipTableBytes));
    for (std::uint32_t m = 0; m < mipCount; ++m) {
        if (!encodedMips[m].empty()) {
            std::memcpy(out.data() + mipDescs[m].dataOffset, encodedMips[m].data(), encodedMips[m].size());
        }
    }
    return out;
}

void CookImageToGtexFile(const RawImage& image, const TextureCookSettings& settings,
    const std::filesystem::path& outPath) {
    const std::vector<std::uint8_t> bytes = CookImageToGtexBytes(image, settings);
    WriteFileBytesAtomic(outPath, bytes);
}

void CookTextureFileToGtex(const std::filesystem::path& sourcePath, std::string_view logicalPath,
    const ImportConfig& importCfg, const std::filesystem::path& outPath) {
    const RawImage image = DecodeImageFromFile(sourcePath, logicalPath);
    const TextureCookSettings settings = ResolveTextureCookSettings(logicalPath, importCfg);
    CookImageToGtexFile(image, settings, outPath);
}

} // namespace gck::cooker
