#include "core/SimulationClock.hpp"

#include <atomic>
#include <cmath>

namespace gck {
namespace {

std::atomic<bool> gClockActive{false};
std::atomic<double> gElapsedSeconds{0.0};
std::atomic<std::uint64_t> gSimFrames{0};
std::atomic<std::uint64_t> gVisualResetEpoch{0};

} // namespace

void SetSimulationClockActive(bool active) noexcept {
    gClockActive.store(active, std::memory_order_release);
    if (!active) {
        gElapsedSeconds.store(0.0, std::memory_order_release);
        gSimFrames.store(0u, std::memory_order_release);
    }
}

// Written on the main thread only (RunEngine / MCP main-thread queue); readers may be lock-free.
void AdvanceSimulationClock(float simDt) noexcept {
    if (std::isfinite(simDt) && simDt > 0.0f) {
        const double current = gElapsedSeconds.load(std::memory_order_relaxed);
        gElapsedSeconds.store(current + static_cast<double>(simDt), std::memory_order_release);
    }
    gSimFrames.fetch_add(1u, std::memory_order_acq_rel);
}

void ResetSimulationVisualClock() noexcept {
    gElapsedSeconds.store(0.0, std::memory_order_release);
    gVisualResetEpoch.fetch_add(1u, std::memory_order_acq_rel);
}

bool IsSimulationClockActive() noexcept {
    return gClockActive.load(std::memory_order_acquire);
}

double SimulationElapsedSeconds() noexcept {
    return gElapsedSeconds.load(std::memory_order_acquire);
}

std::uint64_t SimulationFrameCounter() noexcept {
    return gSimFrames.load(std::memory_order_acquire);
}

std::uint64_t SimulationVisualResetEpoch() noexcept {
    return gVisualResetEpoch.load(std::memory_order_acquire);
}

} // namespace gck
