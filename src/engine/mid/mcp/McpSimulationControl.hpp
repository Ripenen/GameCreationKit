#pragma once

#ifdef GCK_ENABLE_MCP

#include "GameApi.hpp"
#include "core/Input.hpp"

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stop_token>

namespace gck {

struct McpFramePlan {
    bool runUpdate = true;
    float simDt = 0.0f;
};

} // namespace gck

namespace gck::detail_mcp {

class McpMainThreadQueue;

struct McpSimulationSnapshot {
    bool paused = false;
    std::uint64_t simFrame = 0;
    std::uint64_t renderedFrame = 0;
    double simTimeSeconds = 0.0;
    float timeScale = 1.0f;
    std::optional<float> fixedDt;
    std::uint64_t randomSeed = 0;
};

struct DeterministicScopeState {
    bool prevPaused = false;
    std::optional<float> prevFixedDt;
    std::uint64_t pauseEpoch = 0;
    std::uint64_t fixedDtEpoch = 0;
};

struct ProfileSimulationScope {
    bool steppedWhilePaused = false;
    bool overriddenFixedDt = false;
    std::optional<float> prevFixedDt;
    std::uint64_t fixedDtEpoch = 0;
};

// Manages simulation pause/resume, fixed timestep, time scale, deterministic key holds/taps,
// and exact simulation-frame stepping under GCK_ENABLE_MCP.
class McpSimulationControl final {
public:
    static constexpr float DefaultFixedDt = 1.0f / 60.0f;
    static constexpr auto FrameStallTimeout = std::chrono::seconds(10);

    explicit McpSimulationControl(McpMainThreadQueue& queue) noexcept;

    McpSimulationControl(const McpSimulationControl&) = delete;
    McpSimulationControl& operator=(const McpSimulationControl&) = delete;

    // Main-thread hooks called from RunEngine via McpServer.
    [[nodiscard]] McpFramePlan BeginFrame(EngineContextView engine, float wallDt) noexcept;
    void EndFrame(bool ranUpdate, float simDt) noexcept;

    // Worker-thread controls.
    McpSimulationSnapshot Pause();
    McpSimulationSnapshot Resume();
    McpSimulationSnapshot SetTimeScale(std::optional<float> scale, std::optional<std::optional<float>> fixedDt);
    void RecordRandomSeed(std::uint64_t seed) noexcept;

    // Advances or waits for exact simulation frames.
    // StepFrames always leaves simulation paused after N frames.
    McpSimulationSnapshot StepFrames(std::stop_token stop, std::uint32_t count, std::optional<float> fixedDtOverride);
    // WaitSimulationFrames steps N frames if paused, or waits for N live simulation frames if running.
    McpSimulationSnapshot WaitSimulationFrames(std::stop_token stop, std::uint32_t count,
        std::optional<float> fixedDtOverride = std::nullopt);

    // Deterministic keyboard input controls.
    void SetPersistentKey(Key key, bool down) noexcept;
    void QueueTapKey(Key key) noexcept;
    McpSimulationSnapshot HoldKey(std::stop_token stop, Key key, std::uint32_t frames,
        std::optional<float> fixedDtOverride = std::nullopt);

    // Deterministic scope used by run_sequence to freeze simulation between steps.
    DeterministicScopeState EnterDeterministicScope(std::optional<float> fixedDtOverride);
    void LeaveDeterministicScope(const DeterministicScopeState& saved) noexcept;

    // Frame stepping / fixed-dt scope used by profile_frames (supports both live and paused modes).
    ProfileSimulationScope EnterProfileRun(std::uint32_t totalFrames, std::optional<float> fixedDtOverride);
    void LeaveProfileRun(const ProfileSimulationScope& scope, bool cancelled) noexcept;

    [[nodiscard]] McpSimulationSnapshot Snapshot() const;
    void Shutdown() noexcept;

private:
    static constexpr std::size_t kKeyCount = static_cast<std::size_t>(Key::Count);

    void WaitForSimFrameLocked(std::unique_lock<std::mutex>& lock, std::stop_token stop, std::uint64_t targetSimFrame);
    McpSimulationSnapshot SnapshotLocked() const noexcept;

    McpMainThreadQueue& queue_;
    mutable std::mutex mutex_;
    std::condition_variable simCv_;
    std::atomic<std::uint32_t> simWaiters_{0};

    bool paused_ = false;
    bool shuttingDown_ = false;
    std::uint64_t pendingStepFrames_ = 0;
    std::optional<float> stepFixedDtOverride_;
    std::optional<float> fixedDt_;
    float timeScale_ = 1.0f;

    std::uint64_t simFrameCount_ = 0;
    std::uint64_t renderedFrameCount_ = 0;
    double simTimeSeconds_ = 0.0;
    std::uint64_t randomSeed_ = 0;

    std::uint64_t pauseEpoch_ = 0;
    std::uint64_t fixedDtEpoch_ = 0;

    std::bitset<kKeyCount> persistentHeldKeys_{};
    std::bitset<kKeyCount> pendingTapKeys_{};
    std::bitset<kKeyCount> releaseBeforeNextSimFrame_{};
    std::bitset<kKeyCount> immediateReleaseKeys_{};
    std::array<std::uint32_t, kKeyCount> timedHoldRemaining_{};
    std::bitset<kKeyCount> timedHoldActive_{};
    std::bitset<kKeyCount> timedHoldStarted_{};
    std::bitset<kKeyCount> activeTimedHoldThisFrame_{};
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
