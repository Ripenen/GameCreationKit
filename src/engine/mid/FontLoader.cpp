#include "mid/FontLoader.hpp"

#include "core/AssetPath.hpp"

#define STB_RECT_PACK_IMPLEMENTATION
#include <stb_rect_pack.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace gck {
namespace {

std::vector<std::uint8_t> DownsampleR8Box2x2(const std::vector<std::uint8_t>& src, std::uint16_t srcW,
    std::uint16_t srcH) {
    const std::uint16_t dstW = std::max<std::uint16_t>(srcW / 2, 1);
    const std::uint16_t dstH = std::max<std::uint16_t>(srcH / 2, 1);
    std::vector<std::uint8_t> dst(static_cast<std::size_t>(dstW) * dstH);
    for (std::uint16_t y = 0; y < dstH; ++y) {
        const std::size_t sy0 = static_cast<std::size_t>(y) * 2;
        const std::size_t sy1 = std::min<std::size_t>(sy0 + 1, static_cast<std::size_t>(srcH) - 1);
        const std::uint8_t* row0 = src.data() + sy0 * srcW;
        const std::uint8_t* row1 = src.data() + sy1 * srcW;
        std::uint8_t* outRow = dst.data() + static_cast<std::size_t>(y) * dstW;
        for (std::uint16_t x = 0; x < dstW; ++x) {
            const std::size_t sx0 = static_cast<std::size_t>(x) * 2;
            const std::size_t sx1 = std::min<std::size_t>(sx0 + 1, static_cast<std::size_t>(srcW) - 1);
            const unsigned int sum = static_cast<unsigned int>(row0[sx0]) + row0[sx1] + row1[sx0] + row1[sx1] + 2u;
            outRow[x] = static_cast<std::uint8_t>(sum >> 2);
        }
    }
    return dst;
}

BakedFontAtlas BakeFontFromMemory(const std::vector<std::uint8_t>& ttfBytes, const stbtt_fontinfo& fontInfo,
    std::string_view resourceName, float pixelHeight) {
    if (pixelHeight <= 0.0f) {
        throw std::invalid_argument("Font pixel height must be positive");
    }

    const float scale = stbtt_ScaleForPixelHeight(&fontInfo, pixelHeight);
    int rawAscent = 0;
    int rawDescent = 0;
    int rawLineGap = 0;
    stbtt_GetFontVMetrics(&fontInfo, &rawAscent, &rawDescent, &rawLineGap);

    // 2x horizontal / 1x vertical oversampling keeps horizontal strokes razor-sharp on integer
    // pixel baselines while preserving smooth subpixel horizontal glyph positioning.
    // 4px glyph padding guarantees zero cross-glyph bleed across all 3 mip levels.
    constexpr unsigned int OversampleH = 2u;
    constexpr unsigned int OversampleV = 1u;
    constexpr int GlyphPadding = 4;
    constexpr std::array<std::uint16_t, 3> CandidateSizes{512, 1024, 2048};

    std::array<stbtt_packedchar, FontGlyphTable::TotalGlyphs> packedChars{};
    std::vector<std::uint8_t> atlasPixels;
    std::uint16_t atlasSize = 0;

    for (const std::uint16_t candidate : CandidateSizes) {
        atlasPixels.assign(static_cast<std::size_t>(candidate) * candidate, 0);
        stbtt_pack_context pack{};
        if (!stbtt_PackBegin(&pack, atlasPixels.data(), candidate, candidate, 0, GlyphPadding, nullptr)) {
            continue;
        }
        stbtt_PackSetOversampling(&pack, OversampleH, OversampleV);

        std::array<int, FontGlyphTable::ExtraCodepoints.size()> extraCodepoints{};
        for (std::size_t i = 0; i < FontGlyphTable::ExtraCodepoints.size(); ++i) {
            extraCodepoints[i] = static_cast<int>(FontGlyphTable::ExtraCodepoints[i]);
        }

        std::array<stbtt_pack_range, 4> ranges{};
        ranges[0] = {
            .font_size = pixelHeight,
            .first_unicode_codepoint_in_range = static_cast<int>(FontGlyphTable::AsciiStart),
            .array_of_unicode_codepoints = nullptr,
            .num_chars = static_cast<int>(FontGlyphTable::AsciiCount),
            .chardata_for_range = packedChars.data(),
        };
        ranges[1] = {
            .font_size = pixelHeight,
            .first_unicode_codepoint_in_range = static_cast<int>(FontGlyphTable::CyrillicStart),
            .array_of_unicode_codepoints = nullptr,
            .num_chars = static_cast<int>(FontGlyphTable::CyrillicCount),
            .chardata_for_range = packedChars.data() + FontGlyphTable::AsciiCount,
        };
        ranges[2] = {
            .font_size = pixelHeight,
            .first_unicode_codepoint_in_range = static_cast<int>(FontGlyphTable::DashStart),
            .array_of_unicode_codepoints = nullptr,
            .num_chars = static_cast<int>(FontGlyphTable::DashCount),
            .chardata_for_range = packedChars.data() + FontGlyphTable::AsciiCount + FontGlyphTable::CyrillicCount,
        };
        ranges[3] = {
            .font_size = pixelHeight,
            .first_unicode_codepoint_in_range = 0,
            .array_of_unicode_codepoints = extraCodepoints.data(),
            .num_chars = static_cast<int>(extraCodepoints.size()),
            .chardata_for_range = packedChars.data() + FontGlyphTable::AsciiCount
                + FontGlyphTable::CyrillicCount + FontGlyphTable::DashCount,
        };

        const int ok = stbtt_PackFontRanges(&pack, ttfBytes.data(), 0, ranges.data(), static_cast<int>(ranges.size()));
        stbtt_PackEnd(&pack);
        if (ok) {
            atlasSize = candidate;
            break;
        }
    }

    if (atlasSize == 0) {
        throw std::runtime_error("Font glyphs do not fit in maximum 2048x2048 atlas: " + std::string(resourceName));
    }

    BakedFontAtlas result{};
    result.atlasWidth = atlasSize;
    result.atlasHeight = atlasSize;
    result.pixelHeight = pixelHeight;
    result.ascent = rawAscent * scale;
    result.descent = rawDescent * scale;
    result.lineHeight = (rawAscent - rawDescent + rawLineGap) * scale;
    result.r8Pixels = std::move(atlasPixels);

    const std::vector<std::uint8_t>* prevMip = &result.r8Pixels;
    std::uint16_t prevW = atlasSize;
    std::uint16_t prevH = atlasSize;
    for (std::uint32_t m = 0; m < BakedFontAtlas::MipCount - 1; ++m) {
        result.mipPixels[m] = DownsampleR8Box2x2(*prevMip, prevW, prevH);
        prevMip = &result.mipPixels[m];
        prevW = std::max<std::uint16_t>(prevW / 2, 1);
        prevH = std::max<std::uint16_t>(prevH / 2, 1);
    }

    const float invAtlas = 1.0f / static_cast<float>(atlasSize);
    for (std::size_t i = 0; i < FontGlyphTable::TotalGlyphs; ++i) {
        const stbtt_packedchar& c = packedChars[i];
        result.glyphTable.glyphs[i] = {
            .u0 = c.x0 * invAtlas,
            .v0 = c.y0 * invAtlas,
            .u1 = c.x1 * invAtlas,
            .v1 = c.y1 * invAtlas,
            .x0 = c.xoff,
            .y0 = c.yoff,
            .x1 = c.xoff2,
            .y1 = c.yoff2,
            .advance = c.xadvance,
        };
    }

    return result;
}

} // namespace

BakedFontAtlas BakeAssetFont(std::string_view resourceName, float pixelHeight) {
    const std::array<float, 1> single{pixelHeight};
    std::vector<BakedFontAtlas> baked = BakeAssetFontSizes(resourceName, single);
    return std::move(baked.front());
}

std::vector<BakedFontAtlas> BakeAssetFontSizes(std::string_view resourceName, std::span<const float> pixelHeights) {
    if (pixelHeights.empty()) {
        throw std::invalid_argument("At least one font pixel height must be provided");
    }

    const std::vector<std::uint8_t> ttfBytes = ReadAssetBytesOrThrow(resourceName);
    if (ttfBytes.empty()) {
        throw std::runtime_error("Font asset is empty: " + std::string(resourceName));
    }

    const int fontOffset = stbtt_GetFontOffsetForIndex(ttfBytes.data(), 0);
    if (fontOffset < 0) {
        throw std::runtime_error("Invalid TrueType font file: " + std::string(resourceName));
    }
    stbtt_fontinfo fontInfo{};
    if (!stbtt_InitFont(&fontInfo, ttfBytes.data(), fontOffset)) {
        throw std::runtime_error("Could not initialize TrueType font: " + std::string(resourceName));
    }

    std::vector<BakedFontAtlas> results;
    results.reserve(pixelHeights.size());
    for (const float height : pixelHeights) {
        results.push_back(BakeFontFromMemory(ttfBytes, fontInfo, resourceName, height));
    }
    return results;
}

} // namespace gck
