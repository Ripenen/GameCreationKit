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
class McpToolRegistry;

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
    virtual void OnSuspensionChanged(bool /*suspended*/) noexcept {}

    virtual bool QueryMcpState(EngineContextView /*engine*/, McpGameState& /*out*/) const { return false; }
    virtual void RegisterMcpTools(McpToolRegistry& /*registry*/) {}
    virtual void ApplyMcpRandomSeed(EngineContextView /*engine*/, std::uint64_t /*seed*/) {}
#ifdef GCK_ENABLE_MCP
    // Default debug implementations control the rendered scene only.
    GCK_ENGINE_API virtual void ApplyMcpCamera(EngineContextView engine, const McpCameraCommand& cmd);
    GCK_ENGINE_API virtual void ApplyMcpSettings(EngineContextView engine, const McpSettingsCommand& cmd);
    GCK_ENGINE_API virtual void ApplyMcpSun(const McpSunCommand& cmd);
#else
    virtual void ApplyMcpCamera(EngineContextView /*engine*/, const McpCameraCommand& /*cmd*/) {}
    virtual void ApplyMcpSettings(EngineContextView /*engine*/, const McpSettingsCommand& /*cmd*/) {}
    virtual void ApplyMcpSun(const McpSunCommand& /*cmd*/) {}
#endif
};

GCK_ENGINE_API int RunEngine(IGame& game, const wchar_t* windowTitle);

} // namespace gck
