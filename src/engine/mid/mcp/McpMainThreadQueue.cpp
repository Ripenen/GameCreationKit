#include "mid/mcp/McpMainThreadQueue.hpp"

#include <windows.h>

#include <stdexcept>
#include <utility>

namespace gck::detail_mcp {

McpMainThreadQueue::McpMainThreadQueue(void* windowHandle) noexcept
    : windowHandle_(windowHandle) {}

void McpMainThreadQueue::WakeWindow() noexcept {
    if (windowHandle_) {
        PostMessageW(static_cast<HWND>(windowHandle_), WM_NULL, 0, 0);
    }
}

void McpMainThreadQueue::RunOnMainThread(std::stop_token stop, std::function<void(EngineContextView, IGame&)> fn) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (shuttingDown_ || stop.stop_requested()) {
        throw std::runtime_error("MCP server is shutting down");
    }

    pendingTask_ = std::move(fn);
    pendingError_ = nullptr;
    taskComplete_ = false;
    hasPendingTask_.store(true, std::memory_order_release);
    WakeWindow();

    const auto finished = [this] { return taskComplete_ || shuttingDown_; };
    if (!doneCv_.wait_for(lock, MainThreadTimeout, finished) && !pendingTask_) {
        // ProcessMainThread already owns the callable. Keep caller stack alive until it finishes.
        doneCv_.wait(lock, finished);
    }
    if (!taskComplete_) {
        pendingTask_ = nullptr;
        hasPendingTask_.store(false, std::memory_order_release);
        throw std::runtime_error(shuttingDown_
            ? "MCP server is shutting down"
            : "Timed out waiting for main thread (window may be minimized or stalled)");
    }
    if (pendingError_) {
        std::rethrow_exception(std::exchange(pendingError_, nullptr));
    }
}

void McpMainThreadQueue::WaitRenderedFrames(std::stop_token stop, std::uint64_t count) {
    if (count == 0) {
        return;
    }

    frameWaiters_.fetch_add(1u, std::memory_order_acq_rel);
    const struct WaiterGuard {
        std::atomic<std::uint32_t>& counter;
        ~WaiterGuard() { counter.fetch_sub(1u, std::memory_order_acq_rel); }
    } guard{frameWaiters_};

    std::unique_lock<std::mutex> lock(mutex_);
    std::uint64_t lastSeen = renderedFrameCount_.load(std::memory_order_acquire);
    const std::uint64_t target = lastSeen + count;

    while (!shuttingDown_ && !stop.stop_requested()) {
        const std::uint64_t cur = renderedFrameCount_.load(std::memory_order_acquire);
        if (cur >= target) {
            return;
        }
        // Progress-based stall timeout: resets whenever a frame finishes.
        const bool woke = frameCv_.wait_for(lock, FrameStallTimeout, [&] {
            return renderedFrameCount_.load(std::memory_order_acquire) != lastSeen ||
                shuttingDown_ || stop.stop_requested();
        });
        const std::uint64_t after = renderedFrameCount_.load(std::memory_order_acquire);
        if (!woke && after == lastSeen) {
            throw std::runtime_error("Timed out waiting for frames (window may be minimized)");
        }
        lastSeen = after;
    }

    throw std::runtime_error("MCP server stopped while waiting for frames");
}

void McpMainThreadQueue::ProcessMainThread(EngineContextView engine, IGame& game) {
    if (!hasPendingTask_.load(std::memory_order_acquire)) {
        return;
    }

    std::function<void(EngineContextView, IGame&)> task;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        task = std::exchange(pendingTask_, nullptr);
    }
    if (!task) {
        return;
    }

    std::exception_ptr error;
    try {
        task(engine, game);
    } catch (...) {
        error = std::current_exception();
    }

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        pendingError_ = error;
        taskComplete_ = true;
        hasPendingTask_.store(false, std::memory_order_release);
    }
    doneCv_.notify_all();
}

void McpMainThreadQueue::NotifyFramePresented() noexcept {
    renderedFrameCount_.fetch_add(1u, std::memory_order_release);
    if (frameWaiters_.load(std::memory_order_acquire) == 0u) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
    }
    frameCv_.notify_all();
}

void McpMainThreadQueue::Shutdown() noexcept {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_ = true;
    }
    doneCv_.notify_all();
    frameCv_.notify_all();
}

} // namespace gck::detail_mcp
