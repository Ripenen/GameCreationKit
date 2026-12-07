#pragma once

#include "Export.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace gck {

struct GlyphMetrics {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float advance = 0.0f;
};

struct FontGlyphTable {
    static constexpr std::uint32_t AsciiStart = 0x0020;
    static constexpr std::uint32_t AsciiCount = 95;      // U+0020..U+007E
    static constexpr std::uint32_t CyrillicStart = 0x0400;
    static constexpr std::uint32_t CyrillicCount = 256;  // U+0400..U+04FF
    static constexpr std::uint32_t DashStart = 0x2013;
    static constexpr std::uint32_t DashCount = 2;        // U+2013 (en-dash), U+2014 (em-dash)
    static constexpr std::array<std::uint32_t, 3> ExtraCodepoints{
        0x00B7u, // U+00B7 middle dot '·'
        0x00D7u, // U+00D7 multiplication sign '×'
        0x221Eu, // U+221E infinity '∞'
    };
    static constexpr std::size_t TotalGlyphs = AsciiCount + CyrillicCount + DashCount + ExtraCodepoints.size();

    std::array<GlyphMetrics, TotalGlyphs> glyphs{};

    const GlyphMetrics& Lookup(std::uint32_t codepoint) const noexcept {
        if (codepoint >= AsciiStart && codepoint < AsciiStart + AsciiCount) {
            return glyphs[codepoint - AsciiStart];
        }
        if (codepoint >= CyrillicStart && codepoint < CyrillicStart + CyrillicCount) {
            return glyphs[AsciiCount + (codepoint - CyrillicStart)];
        }
        if (codepoint >= DashStart && codepoint < DashStart + DashCount) {
            return glyphs[AsciiCount + CyrillicCount + (codepoint - DashStart)];
        }
        for (std::size_t i = 0; i < ExtraCodepoints.size(); ++i) {
            if (codepoint == ExtraCodepoints[i]) {
                return glyphs[AsciiCount + CyrillicCount + DashCount + i];
            }
        }
        return glyphs['?' - AsciiStart];
    }
};

struct BakedFontAtlas {
    static constexpr std::uint32_t MipCount = 3;

    std::uint16_t atlasWidth = 0;
    std::uint16_t atlasHeight = 0;
    float pixelHeight = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float lineHeight = 0.0f;
    FontGlyphTable glyphTable{};
    std::vector<std::uint8_t> r8Pixels;
    std::array<std::vector<std::uint8_t>, MipCount - 1> mipPixels{};
};

GCK_ENGINE_API BakedFontAtlas BakeAssetFont(std::string_view resourceName, float pixelHeight);
GCK_ENGINE_API std::vector<BakedFontAtlas> BakeAssetFontSizes(std::string_view resourceName,
    std::span<const float> pixelHeights);

} // namespace gck
