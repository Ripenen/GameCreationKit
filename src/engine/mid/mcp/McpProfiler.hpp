#pragma once

#include "Export.hpp"

#include <cstdint>

#ifdef GCK_ENABLE_MCP
#include <nlohmann/json_fwd.hpp>

#include <memory>
#include <optional>
#include <stop_token>
#endif

namespace nri {
struct CommandBuffer;
}

namespace gck {

class GpuContext;
struct RenderStats3D;

#ifdef GCK_ENABLE_MCP

// RAII GPU timestamp scope for pass-level profiling under GCK_ENABLE_MCP.
// Nested scopes automatically subtract child durations so each pass reports exclusive GPU time.
// Compiles to a zero-cost no-op when GCK_ENABLE_MCP is disabled.
class ScopedGpuProfileScope final {
public:
    GCK_ENGINE_API ScopedGpuProfileScope(GpuContext& gpu, nri::CommandBuffer& commands, const char* name) noexcept;
    GCK_ENGINE_API ~ScopedGpuProfileScope() noexcept;

    ScopedGpuProfileScope(const ScopedGpuProfileScope&) = delete;
    ScopedGpuProfileScope& operator=(const ScopedGpuProfileScope&) = delete;

private:
    GpuContext* gpu_ = nullptr;
    nri::CommandBuffer* commands_ = nullptr;
    std::uint32_t passIndex_ = 0xFFFFFFFFu;
};

// RAII CPU timing scope for custom game/engine sections during profile_frames.
// Pays only a single thread-local boolean check when profiling is inactive.
// Compiles to a zero-cost no-op when GCK_ENABLE_MCP is disabled.
class ScopedCpuProfileScope final {
public:
    GCK_ENGINE_API explicit ScopedCpuProfileScope(const char* name) noexcept;
    GCK_ENGINE_API ~ScopedCpuProfileScope() noexcept;

    ScopedCpuProfileScope(const ScopedCpuProfileScope&) = delete;
    ScopedCpuProfileScope& operator=(const ScopedCpuProfileScope&) = delete;

private:
    const char* name_ = nullptr;
    std::int64_t startTicks_ = 0;
    bool active_ = false;
};

namespace detail_mcp {

class McpSimulationControl;

// Engine-internal RAII scope used by Physics::Step to accumulate per-frame physics CPU duration.
class ScopedPhysicsCpuTimer final {
public:
    ScopedPhysicsCpuTimer() noexcept;
    ~ScopedPhysicsCpuTimer() noexcept;

    ScopedPhysicsCpuTimer(const ScopedPhysicsCpuTimer&) = delete;
    ScopedPhysicsCpuTimer& operator=(const ScopedPhysicsCpuTimer&) = delete;

private:
    std::int64_t startTicks_ = 0;
    bool active_ = false;
};

struct ProfileConfig {
    std::uint32_t frames = 120;
    std::uint32_t warmupFrames = 30;
    bool gpuPasses = true;
};

struct FrameCpuTimingInput {
    double frameWallMs = 0.0;
    double gameUpdateMs = 0.0;
    double renderAndPresentMs = 0.0;
    bool ranUpdate = false;
};

// Coordinates interval profiling for the MCP profile_frames tool across main and worker threads.
class McpProfilerSession final {
public:
    explicit McpProfilerSession(GpuContext& gpu);
    ~McpProfilerSession();

    McpProfilerSession(const McpProfilerSession&) = delete;
    McpProfilerSession& operator=(const McpProfilerSession&) = delete;

    // Fast lock-free check used by EngineRunner to avoid timing overhead when idle.
    [[nodiscard]] bool IsActive() const noexcept;

    // Called on the main thread (inside RunOnMainThread) to start a new profiling capture.
    void StartOnMainThread(const ProfileConfig& config);

    // Main-thread hooks called from McpServer::BeginFrame and McpServer::EndFrame.
    void PrepareFrameOnMainThread() noexcept;
    void EndFrameOnMainThread(const FrameCpuTimingInput& cpuTiming,
        const std::optional<RenderStats3D>& renderStats,
        const McpSimulationControl& simControl) noexcept;

    // Worker-thread wait until all warmup + sample frames complete, returning the structured report.
    [[nodiscard]] nlohmann::json WaitAndBuildReport(std::stop_token stop);

    // Cancels any active session (safe to call from worker thread on error/cancel or on shutdown).
    void Cancel() noexcept;
    void Shutdown() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace detail_mcp

#else

class ScopedGpuProfileScope final {
public:
    ScopedGpuProfileScope(GpuContext&, nri::CommandBuffer&, const char*) noexcept {}
    ScopedGpuProfileScope(const ScopedGpuProfileScope&) = delete;
    ScopedGpuProfileScope& operator=(const ScopedGpuProfileScope&) = delete;
};

class ScopedCpuProfileScope final {
public:
    explicit ScopedCpuProfileScope(const char*) noexcept {}
    ScopedCpuProfileScope(const ScopedCpuProfileScope&) = delete;
    ScopedCpuProfileScope& operator=(const ScopedCpuProfileScope&) = delete;
};

#endif

} // namespace gck
