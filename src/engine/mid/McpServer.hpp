#pragma once

#include "Export.hpp"
#include "GameApi.hpp"

#include <memory>

namespace gck {

class GpuContext;

class McpServer final {
public:
    GCK_ENGINE_API McpServer(GpuContext& gpu, void* windowHandle);
    GCK_ENGINE_API ~McpServer();

    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // Executes at most one queued main-thread MCP action at the start of a frame.
    GCK_ENGINE_API void ProcessMainThread(EngineContextView engine, IGame& game);
    // Signals frame completion for deterministic wait_frames synchronization.
    GCK_ENGINE_API void OnFramePresented() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gck
