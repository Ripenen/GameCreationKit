#pragma once

#include "Export.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gck {

struct PerfSnapshot {
    float fps = 0.0f;
    float frameTimeMs = 0.0f;
    float cpuProcessPercent = 0.0f;
    float cpuSystemPercent = 0.0f;
    float gpuFrameMs = 0.0f;
    float gpuUsagePercent = 0.0f;
};

// Low-overhead frame-rate, Win32 CPU utilization, and hardware GPU timing monitor.
class PerfMonitor final {
public:
    static constexpr std::size_t HistoryCount = 60;

    GCK_ENGINE_API PerfMonitor() noexcept;

    GCK_ENGINE_API void Update(float frameDeltaSeconds, float gpuFrameMs) noexcept;

    const PerfSnapshot& Snapshot() const noexcept { return snapshot_; }
    std::span<const float> FrameTimeHistoryMs() const noexcept { return orderedHistory_; }

private:
    PerfSnapshot snapshot_{};
    std::array<float, HistoryCount> ringHistory_{};
    std::array<float, HistoryCount> orderedHistory_{};
    std::size_t historyHead_ = 0;

    float accumSeconds_ = 0.0f;
    float accumGpuMs_ = 0.0f;
    std::uint32_t accumFrames_ = 0;
    bool hasSample_ = false;

    std::uint64_t prevSysIdle_ = 0;
    std::uint64_t prevSysKernel_ = 0;
    std::uint64_t prevSysUser_ = 0;
    std::uint64_t prevProcKernel_ = 0;
    std::uint64_t prevProcUser_ = 0;
};

} // namespace gck
