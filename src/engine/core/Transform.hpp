#pragma once

#include <optional>

namespace gck {

struct Position2D {
    float x = 0.0f;
    float y = 0.0f;
};

struct Size2D {
    float width;
    float height;
};

struct Transform {
    Position2D position; // Center, in fractions of the viewport from the top left.
    std::optional<Size2D> size; // Fractions of the viewport width and height.
    float rotationRadians = 0.0f; // Positive is clockwise.
};

} // namespace gck
