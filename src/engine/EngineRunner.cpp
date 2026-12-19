#include "GameApi.hpp"

#include "core/AssetPath.hpp"
#include "core/SimulationClock.hpp"

#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpServer.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <memory>

namespace gck {

int RunEngine(IGame& game, const wchar_t* windowTitle) {
    TryMountDefaultAssetPack();
    const struct AssetPackGuard {
        ~AssetPackGuard() { UnmountAssetPack(); }
    } assetPackGuard{};

    SetSimulationClockActive(true);
    const struct SimClockGuard {
        ~SimClockGuard() { SetSimulationClockActive(false); }
    } simClockGuard{};

    JobSystem jobs;
    std::unique_ptr<Window> window = CreatePlatformWindow(windowTitle);
    std::unique_ptr<GpuContext> gpu = GpuContext::Create(*window);

    const EngineContextView engine{*window, *gpu, jobs};

    struct ShutdownGuard {
        IGame& target;
        GpuContext& gpu;
        ~ShutdownGuard() {
            try {
                gpu.WaitIdle();
            } catch (...) {
            }
            target.Shutdown();
        }
    } shutdownGuard{game, *gpu};

    game.Initialize(engine);

#ifdef GCK_ENABLE_MCP
    McpServer mcp(*gpu, window->NativeHandle(), game);
#endif

    const GpuContext::PrePassCommands prePass = [&game](nri::CommandBuffer& commands, WindowSize size) {
        game.RenderOffscreen(commands, size);
    };
    const GpuContext::DrawCommands draw = [&game](nri::CommandBuffer& commands, WindowSize size, nri::Format format) {
        game.DrawOverlay(commands, size, format);
    };

    using Clock = std::chrono::steady_clock;
    auto lastTime = Clock::now();
    bool suspended = false;

    while (window->PollEvents()) {
        const WindowSize size = window->ClientSize();
        const bool shouldSuspend = window->IsInactive() || size.width == 0 || size.height == 0;
        if (suspended != shouldSuspend) {
            suspended = shouldSuspend;
            game.OnSuspensionChanged(suspended);
        }
        if (suspended) {
            window->WaitForEvents();
            lastTime = Clock::now();
            continue;
        }

        const auto now = Clock::now();
        const double rawWallMs = std::chrono::duration<double, std::milli>(now - lastTime).count();
        const float wallDt = std::min(static_cast<float>(rawWallMs * 0.001), 0.05f);
        lastTime = now;

#ifdef GCK_ENABLE_MCP
        const McpFramePlan frame = mcp.BeginFrame(engine, game, wallDt);
        const bool profiling = mcp.IsProfilingActive();
        double gameUpdateMs = 0.0;
        if (frame.runUpdate) {
            AdvanceSimulationClock(frame.simDt);
            if (profiling) {
                const auto t0 = Clock::now();
                game.Update(engine, frame.simDt);
                gameUpdateMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            } else {
                game.Update(engine, frame.simDt);
            }
        }

        double renderAndPresentMs = 0.0;
        if (profiling) {
            const auto t0 = Clock::now();
            gpu->RenderAndPresent(size, draw, prePass, false);
            renderAndPresentMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        } else {
            gpu->RenderAndPresent(size, draw, prePass, false);
        }
        mcp.EndFrame(engine, game, frame.runUpdate, frame.simDt, rawWallMs, gameUpdateMs, renderAndPresentMs);
#else
        AdvanceSimulationClock(wallDt);
        game.Update(engine, wallDt);

        gpu->RenderAndPresent(size, draw, prePass, false);
#endif
    }

    return 0;
}

} // namespace gck
