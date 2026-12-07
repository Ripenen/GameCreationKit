#include "GameApi.hpp"

#include "core/AssetPath.hpp"

#ifdef GCK_ENABLE_MCP
#include "mid/McpServer.hpp"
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

    JobSystem jobs;
    std::unique_ptr<Window> window = CreatePlatformWindow(windowTitle);
    std::unique_ptr<GpuContext> gpu = GpuContext::Create(*window);

    const EngineContextView engine{*window, *gpu, jobs};
    game.Initialize(engine);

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

#ifdef GCK_ENABLE_MCP
    McpServer mcp(*gpu, window->NativeHandle());
#endif

    const GpuContext::PrePassCommands prePass = [&game](nri::CommandBuffer& commands, WindowSize size) {
        game.RenderOffscreen(commands, size);
    };
    const GpuContext::DrawCommands draw = [&game](nri::CommandBuffer& commands, WindowSize size, nri::Format format) {
        game.DrawOverlay(commands, size, format);
    };

    using Clock = std::chrono::steady_clock;
    auto lastTime = Clock::now();

    while (window->PollEvents()) {
        const WindowSize size = window->ClientSize();
        if (size.width == 0 || size.height == 0) {
            window->WaitForEvents();
            lastTime = Clock::now();
            continue;
        }

        const auto now = Clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - lastTime).count(), 0.05f);
        lastTime = now;

#ifdef GCK_ENABLE_MCP
        mcp.ProcessMainThread(engine, game);
#endif
        game.Update(engine, dt);

        gpu->RenderAndPresent(size, draw, prePass, false);
#ifdef GCK_ENABLE_MCP
        mcp.OnFramePresented();
#endif
    }

    return 0;
}

} // namespace gck
