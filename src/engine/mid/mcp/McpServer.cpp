#include "mid/mcp/McpServer.hpp"

#include "low/GpuContext.hpp"
#include "mid/mcp/McpFrameCapture.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"
#include "mid/mcp/McpMainThreadQueue.hpp"
#include "mid/mcp/McpProfiler.hpp"
#include "mid/mcp/McpSceneInspector.hpp"
#include "mid/mcp/McpSimulationControl.hpp"
#include "mid/mcp/McpToolContext.hpp"
#include "mid/mcp/McpTransport.hpp"
#include "mid/mcp/McpVideoRecorder.hpp"
#include "mid/mcp/tools/BuiltinTools.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <cstdio>
#include <exception>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace gck {
namespace {

using Json = nlohmann::json;

constexpr char ModernVersion[] = "2026-07-28";
constexpr char LegacyVersion[] = "2025-11-25";
constexpr char ProtocolVersionKey[] = "io.modelcontextprotocol/protocolVersion";

} // namespace

struct McpServer::Impl {
    Impl(GpuContext& gpuRef, void* windowHandle)
        : window(static_cast<HWND>(windowHandle)),
          queue(windowHandle),
          sim(queue),
          profiler(gpuRef),
          capture(gpuRef),
          ctx(gpuRef, queue, sim, profiler, capture, videoRecorder, scene, registry) {}

    Json HandleRequest(std::string_view line, std::stop_token stop, bool& initialized) {
        const auto request = Json::parse(line, nullptr, false);
        if (request.is_discarded()) {
            return detail_mcp::JsonRpcError(nullptr, -32700, "Parse error");
        }
        if (!request.is_object() || !request.contains("jsonrpc") || request["jsonrpc"] != "2.0" ||
            !request.contains("method") || !request["method"].is_string()) {
            return detail_mcp::JsonRpcError(nullptr, -32600, "Invalid request");
        }
        if (!request.contains("id")) {
            return nullptr;
        }
        const auto& id = request["id"];
        if (!id.is_string() && !id.is_number_integer()) {
            return detail_mcp::JsonRpcError(nullptr, -32600, "Invalid request ID");
        }

        const auto& method = request["method"].get_ref<const std::string&>();
        const auto params = request.value("params", Json::object());
        if (!params.is_object()) {
            return detail_mcp::JsonRpcError(id, -32602, "Expected an object for params");
        }

        const auto meta = params.value("_meta", Json::object());
        const bool modern = meta.is_object() && meta.contains(ProtocolVersionKey);
        const Json capabilities = {{"tools", Json::object()}};
        const Json info = {{"name", "GameCreationKit"}, {"version", "0.3.0"}};
        Json result = Json::object();
        if (modern) {
            if (meta[ProtocolVersionKey] != ModernVersion) {
                auto response = detail_mcp::JsonRpcError(id, -32022, "Unsupported protocol version");
                response["error"]["data"] = {
                    {"supported", Json::array({ModernVersion, LegacyVersion})},
                    {"requested", meta[ProtocolVersionKey]},
                };
                return response;
            }
            result["resultType"] = "complete";
        }

        if (method == "server/discover" && modern) {
            result["supportedVersions"] = Json::array({ModernVersion, LegacyVersion});
            result["capabilities"] = capabilities;
            result["_meta"] = {{"io.modelcontextprotocol/serverInfo", info}};
            result["ttlMs"] = 0;
            result["cacheScope"] = "private";
        } else if (method == "initialize" && !modern) {
            if (!params.contains("protocolVersion") || !params["protocolVersion"].is_string()) {
                return detail_mcp::JsonRpcError(id, -32602, "Expected protocolVersion");
            }
            initialized = true;
            result = {{"protocolVersion", LegacyVersion}, {"capabilities", capabilities}, {"serverInfo", info}};
        } else if (method == "ping") {
            // Ping returns an empty object.
        } else if (!modern && !initialized) {
            return detail_mcp::JsonRpcError(id, -32601, "Use MCP discovery or initialize first");
        } else if (method == "tools/list") {
            result["tools"] = registry.BuildToolListJson();
            if (modern) {
                result["ttlMs"] = 0;
                result["cacheScope"] = "private";
            }
        } else if (method == "tools/call") {
            if (!params.contains("name") || !params["name"].is_string()) {
                return detail_mcp::JsonRpcError(id, -32602, "Unknown tool");
            }
            const auto& toolName = params["name"].get_ref<const std::string&>();
            const auto args = params.value("arguments", Json::object());
            if (!args.is_object()) {
                return detail_mcp::JsonRpcError(id, -32602, "Expected an object for arguments");
            }

            try {
                const McpToolResult toolResult = registry.Dispatch(toolName, args, ctx, stop);
                result.update(toolResult.payload);
            } catch (const McpInvalidParamsError& error) {
                return detail_mcp::JsonRpcError(id, -32602, error.what());
            } catch (const std::exception& error) {
                result.update(McpToolResult::Error(error.what()).payload);
            }
        } else {
            return detail_mcp::JsonRpcError(id, -32601, "Method not found");
        }

        return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
    }

    HWND window = nullptr;
    detail_mcp::McpMainThreadQueue queue;
    detail_mcp::McpSimulationControl sim;
    detail_mcp::McpProfilerSession profiler;
    detail_mcp::McpFrameCapture capture;
    McpVideoRecorder videoRecorder;
    McpSceneInspector scene;
    McpToolRegistry registry;
    detail_mcp::McpToolContext ctx;
    bool connected = false;
    std::jthread worker;
};

McpServer::McpServer(GpuContext& gpu, void* windowHandle, IGame& game)
    : impl_(std::make_unique<Impl>(gpu, windowHandle)) {
    // Register universal engine tools in deterministic order.
    detail_mcp::RegisterRenderTools(impl_->registry, impl_->ctx);
    detail_mcp::RegisterInputTools(impl_->registry, impl_->ctx);
    detail_mcp::RegisterSimulationTools(impl_->registry, impl_->ctx);
    detail_mcp::RegisterProfilerTools(impl_->registry, impl_->ctx);
    detail_mcp::RegisterCameraTools(impl_->registry, impl_->ctx);
    detail_mcp::RegisterSceneTools(impl_->registry, impl_->ctx);

    // Allow the game module to extend the server with project-specific tools.
    game.RegisterMcpTools(impl_->registry);

    if (!detail_mcp::McpStdioTransport::IsPipeAttached()) {
        return;
    }

    impl_->connected = true;
    impl_->worker = std::jthread([implPtr = impl_.get()](std::stop_token stop) {
        bool initialized = false;
        try {
            detail_mcp::McpStdioTransport::Serve(stop, [implPtr, &initialized](std::string_view line, std::stop_token st) {
                return implPtr->HandleRequest(line, st, initialized);
            });
        } catch (const std::exception& error) {
            std::fprintf(stderr, "MCP: %s\n", error.what());
        }
        if (!stop.stop_requested() && implPtr->window) {
            PostMessageW(implPtr->window, WM_CLOSE, 0, 0);
        }
    });
    McpSceneInspector::current = &impl_->scene;
}

McpServer::~McpServer() {
    if (!impl_) {
        return;
    }
    impl_->queue.Shutdown();
    impl_->sim.Shutdown();
    impl_->profiler.Shutdown();

    if (impl_->worker.joinable()) {
        impl_->worker.request_stop();
        detail_mcp::McpStdioTransport::CancelBlockingIo(impl_->worker.native_handle());
        impl_->worker.join();
    }
    if (McpSceneInspector::current == &impl_->scene) {
        McpSceneInspector::current = nullptr;
    }
    impl_->videoRecorder.Stop();
}

McpToolRegistry& McpServer::Registry() noexcept {
    return impl_->registry;
}

bool McpServer::IsProfilingActive() const noexcept {
    return impl_ && impl_->connected && impl_->profiler.IsActive();
}

McpFramePlan McpServer::BeginFrame(EngineContextView engine, IGame& game, float wallDt) {
    if (!impl_ || !impl_->connected) {
        return {.runUpdate = true, .simDt = wallDt};
    }
    impl_->queue.ProcessMainThread(engine, game);
    impl_->profiler.PrepareFrameOnMainThread();
    return impl_->sim.BeginFrame(engine, wallDt);
}

void McpServer::EndFrame(EngineContextView engine, IGame& game, bool ranUpdate, float simDt,
    double frameWallMs, double gameUpdateMs, double renderAndPresentMs) noexcept {
    if (!impl_ || !impl_->connected) {
        return;
    }
    impl_->sim.EndFrame(ranUpdate, simDt);
    if (impl_->profiler.IsActive()) {
        std::optional<RenderStats3D> renderStats = impl_->scene.LastRenderStats();
        if (!renderStats) {
            try {
                McpGameState state{};
                if (game.QueryMcpState(engine, state)) {
                    renderStats = state.render;
                }
            } catch (...) {
            }
        }
        impl_->profiler.EndFrameOnMainThread(
            {
                .frameWallMs = frameWallMs,
                .gameUpdateMs = gameUpdateMs,
                .renderAndPresentMs = renderAndPresentMs,
                .ranUpdate = ranUpdate,
            },
            renderStats,
            impl_->sim);
    }
    if (McpSceneInspector::current == &impl_->scene) {
        impl_->scene.EndFrame(impl_->ctx.gpu.LastGpuFrameTimeMs(), ranUpdate ? simDt : 0.0f);
    }
    impl_->queue.NotifyFramePresented();
}

} // namespace gck
