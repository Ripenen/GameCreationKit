#pragma once

#include "core/Transform.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace gck {

class Sprite final {
public:
    Sprite(Position2D position, std::string resourceName, std::optional<Size2D> size = std::nullopt,
        float rotationRadians = 0.0f)
        : transform{position, size, rotationRadians}, resourceName_(std::move(resourceName)) {}

    std::string_view ResourceName() const noexcept { return resourceName_; }

    Transform transform;

private:
    std::string resourceName_;
};

} // namespace gck
