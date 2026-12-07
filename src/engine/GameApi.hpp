#pragma once

#include "Export.hpp"
#include "core/JobSystem.hpp"
#include "low/GpuContext.hpp"
#include "platform/Window.hpp"

namespace gck {

struct McpGameState;
struct McpCameraCommand;
struct McpSettingsCommand;
struct McpSunCommand;

struct EngineContextView {
    Window& window;
    GpuContext& gpu;
    JobSystem& jobs;
};

// Interface implemented by the game module (Game.dll) and driven by Engine.dll.
class IGame {
public:
    virtual ~IGame() = default;

    virtual void Initialize(EngineContextView engine) = 0;
    virtual void Update(EngineContextView engine, float dt) = 0;
    virtual void RenderOffscreen(nri::CommandBuffer& commands, WindowSize size) = 0;
    virtual void DrawOverlay(nri::CommandBuffer& commands, WindowSize size, nri::Format colorFormat) = 0;
    virtual void Shutdown() noexcept = 0;

    virtual bool QueryMcpState(EngineContextView /*engine*/, McpGameState& /*out*/) const { return false; }
    virtual void ApplyMcpCamera(EngineContextView /*engine*/, const McpCameraCommand& /*cmd*/) {}
    virtual void ApplyMcpSettings(EngineContextView /*engine*/, const McpSettingsCommand& /*cmd*/) {}
    virtual void ApplyMcpSun(const McpSunCommand& /*cmd*/) {}
};

GCK_ENGINE_API int RunEngine(IGame& game, const wchar_t* windowTitle);

} // namespace gck
