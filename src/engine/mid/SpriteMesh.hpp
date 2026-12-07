#pragma once

#include "Export.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace gck {

struct SpriteVertex {
    float u;
    float v;
};

struct SpriteMeshOptions {
    bool tightMesh = true;
    std::uint8_t alphaThreshold = 0;
    float rdpEpsilon = 1.5f;
    std::uint8_t paddingPixels = 0;
};

struct SpriteMeshStats {
    std::uint32_t vertexCount = 0;
    std::uint32_t triangleCount = 0;
};

struct SpriteMesh {
    std::vector<SpriteVertex> vertices;
    std::vector<std::uint32_t> indices;
};

GCK_ENGINE_API SpriteMesh BuildSpriteMesh(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba,
    const SpriteMeshOptions& options = {});

} // namespace gck
