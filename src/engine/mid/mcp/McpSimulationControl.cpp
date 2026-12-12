#include "mid/mcp/McpSimulationControl.hpp"

#include "core/Random.hpp"
#include "mid/mcp/McpMainThreadQueue.hpp"

#include <algorithm>
#include <stdexcept>

namespace gck::detail_mcp {

McpSimulationControl::McpSimulationControl(McpMainThreadQueue& queue) noexcept
    : queue_(queue), randomSeed_(CurrentRandomSeed()) {}

McpSimulationSnapshot McpSimulationControl::SnapshotLocked() const noexcept {
    return {
        .paused = paused_,
        .simFrame = simFrameCount_,
        .renderedFrame = renderedFrameCount_,
        .simTimeSeconds = simTimeSeconds_,
        .timeScale = timeScale_,
        .fixedDt = fixedDt_,
        .randomSeed = randomSeed_,
    };
}

McpSimulationSnapshot McpSimulationControl::Snapshot() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return SnapshotLocked();
}

McpFramePlan McpSimulationControl::BeginFrame(EngineContextView engine, float wallDt) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);

    McpFramePlan plan{};
    float baseDt = 0.0f;
    if (!paused_) {
        plan.runUpdate = true;
        baseDt = fixedDt_.value_or(wallDt);
    } else if (pendingStepFrames_ > 0u) {
        plan.runUpdate = true;
        --pendingStepFrames_;
        baseDt = stepFixedDtOverride_.value_or(fixedDt_.value_or(DefaultFixedDt));
    } else {
        plan.runUpdate = false;
    }

    plan.simDt = plan.runUpdate ? std::max(0.0f, baseDt * timeScale_) : 0.0f;

    // Immediate releases (e.g., cancelled hold_key) take effect even while paused.
    if (immediateReleaseKeys_.any()) {
        for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
            if (immediateReleaseKeys_.test(idx)) {
                const auto key = static_cast<Key>(idx);
                if (!persistentHeldKeys_.test(idx) && timedHoldRemaining_[idx] == 0u && !pendingTapKeys_.test(idx)) {
                    engine.window.InjectKeyInput(key, false);
                }
            }
        }
        immediateReleaseKeys_.reset();
    }

    if (plan.runUpdate) {
        activeTimedHoldThisFrame_.reset();

        // 1. Release completed taps/holds from the prior simulation frame.
        if (releaseBeforeNextSimFrame_.any()) {
            for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
                if (releaseBeforeNextSimFrame_.test(idx)) {
                    if (!persistentHeldKeys_.test(idx) && timedHoldRemaining_[idx] == 0u &&
                        !pendingTapKeys_.test(idx)) {
                        engine.window.InjectKeyInput(static_cast<Key>(idx), false);
                    }
                }
            }
            releaseBeforeNextSimFrame_.reset();
        }

        // 2. Apply queued 1-frame taps (press_key action='press').
        if (pendingTapKeys_.any()) {
            for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
                if (pendingTapKeys_.test(idx)) {
                    engine.window.InjectKeyInput(static_cast<Key>(idx), true, false);
                    releaseBeforeNextSimFrame_.set(idx);
                }
            }
            pendingTapKeys_.reset();
        }

        // 3. Apply active timed holds (hold_key).
        if (timedHoldActive_.any()) {
            for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
                if (!timedHoldActive_.test(idx)) {
                    continue;
                }
                const auto key = static_cast<Key>(idx);
                if (!timedHoldStarted_.test(idx)) {
                    engine.window.InjectKeyInput(key, true, false);
                    timedHoldStarted_.set(idx);
                } else if (!engine.window.Input().IsDown(key)) {
                    // Re-assert if OS focus loss cleared InputState.
                    engine.window.InjectKeyInput(key, true, true);
                }
                activeTimedHoldThisFrame_.set(idx);
            }
        }

        // 4. Re-assert persistent holds if cleared by WM_KILLFOCUS.
        if (persistentHeldKeys_.any()) {
            for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
                if (persistentHeldKeys_.test(idx)) {
                    const auto key = static_cast<Key>(idx);
                    if (!engine.window.Input().IsDown(key)) {
                        engine.window.InjectKeyInput(key, true, true);
                    }
                }
            }
        }
    }

    return plan;
}

void McpSimulationControl::EndFrame(bool ranUpdate, float simDt) noexcept {
    bool notify = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++renderedFrameCount_;
        if (ranUpdate) {
            ++simFrameCount_;
            simTimeSeconds_ += static_cast<double>(simDt);
            if (activeTimedHoldThisFrame_.any()) {
                for (std::size_t idx = 0; idx < kKeyCount; ++idx) {
                    if (!activeTimedHoldThisFrame_.test(idx)) {
                        continue;
                    }
                    if (timedHoldRemaining_[idx] > 0u) {
                        --timedHoldRemaining_[idx];
                    }
                    if (timedHoldRemaining_[idx] == 0u) {
                        timedHoldActive_.reset(idx);
                        timedHoldStarted_.reset(idx);
                        releaseBeforeNextSimFrame_.set(idx);
                    }
                }
                activeTimedHoldThisFrame_.reset();
            }
            if (pendingStepFrames_ == 0u) {
                stepFixedDtOverride_.reset();
            }
            notify = simWaiters_.load(std::memory_order_acquire) > 0u;
        }
    }
    if (notify) {
        simCv_.notify_all();
    }
}

McpSimulationSnapshot McpSimulationControl::Pause() {
    const std::lock_guard<std::mutex> lock(mutex_);
    paused_ = true;
    pendingStepFrames_ = 0u;
    stepFixedDtOverride_.reset();
    ++pauseEpoch_;
    return SnapshotLocked();
}

McpSimulationSnapshot McpSimulationControl::Resume() {
    McpSimulationSnapshot snap{};
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        paused_ = false;
        pendingStepFrames_ = 0u;
        stepFixedDtOverride_.reset();
        ++pauseEpoch_;
        snap = SnapshotLocked();
    }
    queue_.WakeWindow();
    return snap;
}

McpSimulationSnapshot McpSimulationControl::SetTimeScale(std::optional<float> scale,
    std::optional<std::optional<float>> fixedDt) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (scale) {
        timeScale_ = *scale;
    }
    if (fixedDt) {
        fixedDt_ = *fixedDt;
        ++fixedDtEpoch_;
    }
    return SnapshotLocked();
}

void McpSimulationControl::RecordRandomSeed(std::uint64_t seed) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    randomSeed_ = seed;
}

void McpSimulationControl::WaitForSimFrameLocked(std::unique_lock<std::mutex>& lock, std::stop_token stop,
    std::uint64_t targetSimFrame) {
    simWaiters_.fetch_add(1u, std::memory_order_acq_rel);
    const struct WaiterGuard {
        std::atomic<std::uint32_t>& counter;
        ~WaiterGuard() { counter.fetch_sub(1u, std::memory_order_acq_rel); }
    } guard{simWaiters_};

    std::uint64_t lastSeen = simFrameCount_;
    while (!shuttingDown_ && !stop.stop_requested()) {
        if (simFrameCount_ >= targetSimFrame) {
            return;
        }
        const bool woke = simCv_.wait_for(lock, FrameStallTimeout, [&] {
            return simFrameCount_ != lastSeen || shuttingDown_ || stop.stop_requested();
        });
        if (!woke && simFrameCount_ == lastSeen) {
            throw std::runtime_error("Timed out waiting for simulation frames (window may be minimized or stalled)");
        }
        lastSeen = simFrameCount_;
    }

    throw std::runtime_error("MCP server stopped while waiting for simulation frames");
}

McpSimulationSnapshot McpSimulationControl::StepFrames(std::stop_token stop, std::uint32_t count,
    std::optional<float> fixedDtOverride) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (shuttingDown_ || stop.stop_requested()) {
        throw std::runtime_error("MCP server is shutting down");
    }

    paused_ = true;
    ++pauseEpoch_;
    const std::uint64_t target = simFrameCount_ + count;
    pendingStepFrames_ += count;
    stepFixedDtOverride_ = fixedDtOverride;
    queue_.WakeWindow();

    try {
        WaitForSimFrameLocked(lock, stop, target);
    } catch (...) {
        pendingStepFrames_ = 0u;
        stepFixedDtOverride_.reset();
        throw;
    }
    return SnapshotLocked();
}

McpSimulationSnapshot McpSimulationControl::WaitSimulationFrames(std::stop_token stop, std::uint32_t count,
    std::optional<float> fixedDtOverride) {
    if (count == 0u) {
        return Snapshot();
    }

    std::unique_lock<std::mutex> lock(mutex_);
    if (shuttingDown_ || stop.stop_requested()) {
        throw std::runtime_error("MCP server is shutting down");
    }

    const std::uint64_t target = simFrameCount_ + count;
    const bool steppedWhilePaused = paused_;
    if (steppedWhilePaused) {
        pendingStepFrames_ += count;
        if (fixedDtOverride) {
            stepFixedDtOverride_ = fixedDtOverride;
        }
        queue_.WakeWindow();
    }

    try {
        WaitForSimFrameLocked(lock, stop, target);
    } catch (...) {
        if (steppedWhilePaused) {
            pendingStepFrames_ = 0u;
            stepFixedDtOverride_.reset();
        }
        throw;
    }
    return SnapshotLocked();
}

void McpSimulationControl::SetPersistentKey(Key key, bool down) noexcept {
    const auto idx = static_cast<std::size_t>(key);
    if (idx >= kKeyCount) {
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (down) {
        persistentHeldKeys_.set(idx);
        releaseBeforeNextSimFrame_.reset(idx);
        immediateReleaseKeys_.reset(idx);
    } else {
        persistentHeldKeys_.reset(idx);
        timedHoldRemaining_[idx] = 0u;
        timedHoldActive_.reset(idx);
        timedHoldStarted_.reset(idx);
        pendingTapKeys_.reset(idx);
        releaseBeforeNextSimFrame_.reset(idx);
        immediateReleaseKeys_.reset(idx);
    }
}

void McpSimulationControl::QueueTapKey(Key key) noexcept {
    const auto idx = static_cast<std::size_t>(key);
    if (idx >= kKeyCount) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        pendingTapKeys_.set(idx);
        releaseBeforeNextSimFrame_.reset(idx);
        immediateReleaseKeys_.reset(idx);
    }
    queue_.WakeWindow();
}

McpSimulationSnapshot McpSimulationControl::HoldKey(std::stop_token stop, Key key, std::uint32_t frames,
    std::optional<float> fixedDtOverride) {
    const auto idx = static_cast<std::size_t>(key);
    if (idx >= kKeyCount) {
        throw std::invalid_argument("Unsupported key");
    }

    std::unique_lock<std::mutex> lock(mutex_);
    if (shuttingDown_ || stop.stop_requested()) {
        throw std::runtime_error("MCP server is shutting down");
    }

    const std::uint64_t target = simFrameCount_ + frames;
    timedHoldRemaining_[idx] = frames;
    timedHoldActive_.set(idx);
    timedHoldStarted_.reset(idx);
    releaseBeforeNextSimFrame_.reset(idx);
    immediateReleaseKeys_.reset(idx);

    const bool steppedWhilePaused = paused_;
    if (steppedWhilePaused) {
        pendingStepFrames_ += frames;
        if (fixedDtOverride) {
            stepFixedDtOverride_ = fixedDtOverride;
        }
    }
    queue_.WakeWindow();

    try {
        WaitForSimFrameLocked(lock, stop, target);
    } catch (...) {
        timedHoldRemaining_[idx] = 0u;
        timedHoldActive_.reset(idx);
        timedHoldStarted_.reset(idx);
        immediateReleaseKeys_.set(idx);
        if (steppedWhilePaused) {
            pendingStepFrames_ = 0u;
            stepFixedDtOverride_.reset();
        }
        queue_.WakeWindow();
        throw;
    }

    return SnapshotLocked();
}

DeterministicScopeState McpSimulationControl::EnterDeterministicScope(std::optional<float> fixedDtOverride) {
    const std::lock_guard<std::mutex> lock(mutex_);
    DeterministicScopeState saved{
        .prevPaused = paused_,
        .prevFixedDt = fixedDt_,
        .pauseEpoch = pauseEpoch_,
        .fixedDtEpoch = fixedDtEpoch_,
    };
    paused_ = true;
    pendingStepFrames_ = 0u;
    stepFixedDtOverride_.reset();
    if (fixedDtOverride) {
        fixedDt_ = fixedDtOverride;
    } else if (!fixedDt_) {
        fixedDt_ = DefaultFixedDt;
    }
    return saved;
}

void McpSimulationControl::LeaveDeterministicScope(const DeterministicScopeState& saved) noexcept {
    bool wake = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (pauseEpoch_ == saved.pauseEpoch) {
            paused_ = saved.prevPaused;
            pendingStepFrames_ = 0u;
            stepFixedDtOverride_.reset();
            wake = !paused_;
        }
        if (fixedDtEpoch_ == saved.fixedDtEpoch) {
            fixedDt_ = saved.prevFixedDt;
        }
    }
    if (wake) {
        queue_.WakeWindow();
    }
}

ProfileSimulationScope McpSimulationControl::EnterProfileRun(std::uint32_t totalFrames,
    std::optional<float> fixedDtOverride) {
    ProfileSimulationScope scope{};
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            throw std::runtime_error("MCP server is shutting down");
        }
        if (paused_) {
            scope.steppedWhilePaused = true;
            pendingStepFrames_ += totalFrames;
            if (fixedDtOverride) {
                stepFixedDtOverride_ = fixedDtOverride;
            }
        } else if (fixedDtOverride) {
            scope.overriddenFixedDt = true;
            scope.prevFixedDt = fixedDt_;
            scope.fixedDtEpoch = fixedDtEpoch_;
            fixedDt_ = fixedDtOverride;
        }
    }
    queue_.WakeWindow();
    return scope;
}

void McpSimulationControl::LeaveProfileRun(const ProfileSimulationScope& scope, bool cancelled) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (scope.steppedWhilePaused && cancelled) {
        pendingStepFrames_ = 0u;
        stepFixedDtOverride_.reset();
    }
    if (scope.overriddenFixedDt && fixedDtEpoch_ == scope.fixedDtEpoch) {
        fixedDt_ = scope.prevFixedDt;
    }
}

void McpSimulationControl::Shutdown() noexcept {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_ = true;
        pendingStepFrames_ = 0u;
    }
    simCv_.notify_all();
}

} // namespace gck::detail_mcp
