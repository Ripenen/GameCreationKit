#pragma once

#include "core/Math3D.hpp"
#include "mid/Illumination.hpp"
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
    // Single-sample R32_FLOAT linear view-space depth: 0 = sky, >0 = world distance (m), <0 = viewmodel distance (m).
    nri::Descriptor* linearDepthSrv = nullptr;
    Mat4 view{};
    Mat4 invView{};
    Mat4 proj{};
    Mat4 viewmodelProj{};
    GlobalLight light{};
    AtmosphereSettings atmosphere{};
};

// Extension interface for game-side presentation / post-processing passes replacing
// SceneRenderer3D's default swapchain composite pass.
class IPresentPass3D {
public:
    virtual ~IPresentPass3D() = default;

    // Human-readable pass name reported by GPU pass profilers under GCK_ENABLE_MCP.
    [[nodiscard]] virtual const char* DebugName() const noexcept { return "Custom Present Pass"; }

    virtual void DrawPresent(nri::CommandBuffer& commands, const PresentPassContext& ctx) = 0;
};

} // namespace gck
