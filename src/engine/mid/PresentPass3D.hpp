#pragma once

#include "platform/Window.hpp"

#include <NRI.h>

#include <cstdint>

namespace gck {

struct PresentPassContext {
    std::uint32_t frameSlot = 0;
    WindowSize offscreenSize{};
    nri::Format colorFormat = nri::Format::UNKNOWN;
    nri::Descriptor* ldrSrv = nullptr;
    nri::Texture* ldrTexture = nullptr;
};

// Extension interface for game-side presentation / post-processing passes replacing
// SceneRenderer3D's default swapchain composite pass.
class IPresentPass3D {
public:
    virtual ~IPresentPass3D() = default;

    virtual void DrawPresent(nri::CommandBuffer& commands, const PresentPassContext& ctx) = 0;
};

} // namespace gck
