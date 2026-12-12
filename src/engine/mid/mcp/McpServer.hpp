#pragma once

#ifdef GCK_ENABLE_MCP

#include "Export.hpp"
#include "GameApi.hpp"
#include "mid/mcp/McpSimulationControl.hpp"
#include "mid/mcp/McpToolRegistry.hpp"

#include <memory>

namespace gck {

class GpuContext;

class McpServer final {
public:
    GCK_ENGINE_API McpServer(GpuContext& gpu, void* windowHandle, IGame& game);
    GCK_ENGINE_API ~McpServer();

    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    [[nodiscard]] GCK_ENGINE_API McpToolRegistry& Registry() noexcept;

    // Executes queued main-thread MCP work and resolves simulation timing/keys for the frame.
    [[nodiscard]] GCK_ENGINE_API McpFramePlan BeginFrame(EngineContextView engine, IGame& game, float wallDt);
    // Signals rendered/simulated frame completion for deterministic synchronization.
    GCK_ENGINE_API void EndFrame(bool ranUpdate, float simDt) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gck

#endif // GCK_ENABLE_MCP
