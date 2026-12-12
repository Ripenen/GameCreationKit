#pragma once

#include "core/Math3D.hpp"
#include "mid/Camera3D.hpp"
#include "mid/Illumination.hpp"
#include "platform/Window.hpp"

#include <NRI.h>

#include <cstdint>

namespace gck {

struct HdrPassContext {
    std::uint32_t frameSlot = 0;
    WindowSize viewport{};
    const Camera3D* camera = nullptr;
    Mat4 view{};
    Mat4 proj{};
    Mat4 viewProj{};
    Mat4 viewmodelProj{};
    Mat4 viewmodelViewProj{};
    const GlobalLight* light = nullptr;
    const AtmosphereSettings* atmosphere = nullptr;
    bool hasViewmodel = false;
};

// Extension interface for game-side rendering passes injected into SceneRenderer3D's MSAA HDR pass.
class IHdrRenderPass3D {
public:
    virtual ~IHdrRenderPass3D() = default;

    // Human-readable pass name reported by GPU pass profilers under GCK_ENABLE_MCP.
    [[nodiscard]] virtual const char* DebugName() const noexcept { return "Custom HDR Pass"; }

    virtual void OnMsaaChanged(std::uint8_t msaaSamples) = 0;
    virtual void PrepareFrame(const HdrPassContext& ctx) = 0;
    virtual void DrawHdr(nri::CommandBuffer& commands, const HdrPassContext& ctx) = 0;
    virtual void DrawViewmodelHdr(nri::CommandBuffer& /*commands*/, const HdrPassContext& /*vmCtx*/) {}
};

} // namespace gck
