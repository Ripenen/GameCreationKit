#pragma once

#ifdef GCK_ENABLE_MCP

#include "GameApi.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <stop_token>

namespace gck::detail_mcp {

// Serializes MCP worker -> engine main-thread invocations with guaranteed task-lifetime safety
// and deterministic rendered-frame synchronization.
class McpMainThreadQueue final {
public:
    static constexpr auto MainThreadTimeout = std::chrono::seconds(5);
    static constexpr auto FrameStallTimeout = std::chrono::seconds(10);

    explicit McpMainThreadQueue(void* windowHandle) noexcept;

    McpMainThreadQueue(const McpMainThreadQueue&) = delete;
    McpMainThreadQueue& operator=(const McpMainThreadQueue&) = delete;

    // Dispatches fn on the main thread and waits for completion (rethrows task exceptions).
    void RunOnMainThread(std::stop_token stop, std::function<void(EngineContextView, IGame&)> fn);

    // Waits for N presented frames to complete (works even while simulation is paused).
    void WaitRenderedFrames(std::stop_token stop, std::uint64_t count);

    // Wakes the Win32 message loop if waiting for events.
    void WakeWindow() noexcept;

    // Executes at most one pending main-thread task at frame start.
    void ProcessMainThread(EngineContextView engine, IGame& game);

    // Signals completion of a rendered/presented frame.
    void NotifyFramePresented() noexcept;

    // Unblocks all waiters during server shutdown.
    void Shutdown() noexcept;

    [[nodiscard]] std::uint64_t RenderedFrameCount() const noexcept {
        return renderedFrameCount_.load(std::memory_order_acquire);
    }

private:
    void* windowHandle_ = nullptr;
    std::mutex mutex_;
    std::condition_variable doneCv_;
    std::condition_variable frameCv_;
    std::atomic<bool> hasPendingTask_{false};
    std::atomic<std::uint32_t> frameWaiters_{0};
    std::atomic<std::uint64_t> renderedFrameCount_{0};
    std::function<void(EngineContextView, IGame&)> pendingTask_;
    std::exception_ptr pendingError_;
    bool taskComplete_ = false;
    bool shuttingDown_ = false;
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
