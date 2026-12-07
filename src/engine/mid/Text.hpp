#pragma once

#include "core/Transform.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace gck {

struct Color4f {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

enum class TextAlign : std::uint8_t {
    Left,
    Center,
    Right,
};

class Text final {
public:
    Text(Position2D position, std::string fontResourceName, std::string content, float fontSizePixels = 32.0f,
        Color4f color = {}, TextAlign align = TextAlign::Left, float rotationRadians = 0.0f)
        : transform{position, std::nullopt, rotationRadians},
          color(color),
          fontSizePixels(fontSizePixels),
          align(align),
          fontResourceName_(std::move(fontResourceName)),
          content_(std::move(content)) {}

    std::string_view FontResourceName() const noexcept { return fontResourceName_; }
    void SetFontResourceName(std::string_view fontResourceName) { fontResourceName_.assign(fontResourceName); }
    std::string_view Content() const noexcept { return content_; }
    void SetContent(std::string_view content) { content_.assign(content); }

    Transform transform;
    Color4f color;
    float fontSizePixels = 32.0f;
    TextAlign align = TextAlign::Left;

private:
    std::string fontResourceName_;
    std::string content_;
};

} // namespace gck
