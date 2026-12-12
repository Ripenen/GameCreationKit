#pragma once

#ifdef GCK_ENABLE_MCP

#include "mid/mcp/McpFrameCapture.hpp"
#include "mid/mcp/McpMainThreadQueue.hpp"
#include "mid/mcp/McpProfiler.hpp"
#include "mid/mcp/McpSceneInspector.hpp"
#include "mid/mcp/McpSimulationControl.hpp"
#include "mid/mcp/McpToolRegistry.hpp"
#include "mid/mcp/McpVideoRecorder.hpp"

namespace gck {
class GpuContext;
}

namespace gck::detail_mcp {

// Shared engine-internal services accessible to built-in MCP tools.
class McpToolContext final {
public:
    McpToolContext(GpuContext& gpuRef, McpMainThreadQueue& queueRef, McpSimulationControl& simRef,
        McpProfilerSession& profilerRef, McpFrameCapture& captureRef, McpVideoRecorder& videoRef,
        McpSceneInspector& sceneRef, McpToolRegistry& registryRef) noexcept
        : gpu(gpuRef), queue(queueRef), sim(simRef), profiler(profilerRef), capture(captureRef),
          video(videoRef), scene(sceneRef), registry(registryRef) {}

    GpuContext& gpu;
    McpMainThreadQueue& queue;
    McpSimulationControl& sim;
    McpProfilerSession& profiler;
    McpFrameCapture& capture;
    McpVideoRecorder& video;
    McpSceneInspector& scene;
    McpToolRegistry& registry;
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
