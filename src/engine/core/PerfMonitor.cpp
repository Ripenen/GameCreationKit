#include "core/PerfMonitor.hpp"

#include <windows.h>

#include <algorithm>

namespace gck {
namespace {

std::uint64_t FileTimeToU64(const FILETIME& ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32u) | static_cast<std::uint64_t>(ft.dwLowDateTime);
}

bool SampleWin32Times(std::uint64_t& sysIdle, std::uint64_t& sysKernel, std::uint64_t& sysUser,
    std::uint64_t& procKernel, std::uint64_t& procUser) noexcept {
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) {
        return false;
    }
    FILETIME creation{}, exit{}, pKernel{}, pUser{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &pKernel, &pUser)) {
        return false;
    }
    sysIdle = FileTimeToU64(idle);
    sysKernel = FileTimeToU64(kernel);
    sysUser = FileTimeToU64(user);
    procKernel = FileTimeToU64(pKernel);
    procUser = FileTimeToU64(pUser);
    return true;
}

} // namespace

PerfMonitor::PerfMonitor() noexcept {
    SampleWin32Times(prevSysIdle_, prevSysKernel_, prevSysUser_, prevProcKernel_, prevProcUser_);
}

void PerfMonitor::Update(float frameDeltaSeconds, float gpuFrameMs) noexcept {
    const float clampedDt = std::max(frameDeltaSeconds, 0.0001f);
    const float frameMs = clampedDt * 1000.0f;

    ringHistory_[historyHead_] = frameMs;
    historyHead_ = (historyHead_ + 1) % HistoryCount;
    for (std::size_t i = 0; i < HistoryCount; ++i) {
        orderedHistory_[i] = ringHistory_[(historyHead_ + i) % HistoryCount];
    }

    if (!hasSample_) {
        snapshot_.frameTimeMs = frameMs;
        snapshot_.fps = 1000.0f / frameMs;
        snapshot_.gpuFrameMs = gpuFrameMs;
        snapshot_.gpuUsagePercent = frameMs > 1e-3f
            ? std::clamp(gpuFrameMs / frameMs * 100.0f, 0.0f, 100.0f)
            : 0.0f;
        hasSample_ = true;
    }

    accumSeconds_ += clampedDt;
    accumGpuMs_ += gpuFrameMs;
    ++accumFrames_;

    constexpr float SampleWindowSeconds = 0.25f;
    if (accumSeconds_ < SampleWindowSeconds) {
        return;
    }

    const float avgDt = accumSeconds_ / static_cast<float>(accumFrames_);
    snapshot_.frameTimeMs = avgDt * 1000.0f;
    snapshot_.fps = avgDt > 1e-5f ? (1.0f / avgDt) : 0.0f;
    snapshot_.gpuFrameMs = accumGpuMs_ / static_cast<float>(accumFrames_);
    snapshot_.gpuUsagePercent = snapshot_.frameTimeMs > 1e-3f
        ? std::clamp(snapshot_.gpuFrameMs / snapshot_.frameTimeMs * 100.0f, 0.0f, 100.0f)
        : 0.0f;

    std::uint64_t sysIdle = 0;
    std::uint64_t sysKernel = 0;
    std::uint64_t sysUser = 0;
    std::uint64_t procKernel = 0;
    std::uint64_t procUser = 0;
    if (SampleWin32Times(sysIdle, sysKernel, sysUser, procKernel, procUser)) {
        const std::uint64_t dIdle = sysIdle - prevSysIdle_;
        const std::uint64_t dKernel = sysKernel - prevSysKernel_;
        const std::uint64_t dUser = sysUser - prevSysUser_;
        const std::uint64_t dSysTotal = dKernel + dUser;

        if (dSysTotal > 0) {
            const double totalD = static_cast<double>(dSysTotal);
            const double busyD = static_cast<double>(dSysTotal > dIdle ? (dSysTotal - dIdle) : 0);
            const double procD = static_cast<double>((procKernel - prevProcKernel_) + (procUser - prevProcUser_));

            snapshot_.cpuSystemPercent = static_cast<float>(std::clamp(busyD / totalD * 100.0, 0.0, 100.0));
            snapshot_.cpuProcessPercent = static_cast<float>(std::clamp(procD / totalD * 100.0, 0.0, 100.0));
        }

        prevSysIdle_ = sysIdle;
        prevSysKernel_ = sysKernel;
        prevSysUser_ = sysUser;
        prevProcKernel_ = procKernel;
        prevProcUser_ = procUser;
    }

    accumSeconds_ = 0.0f;
    accumGpuMs_ = 0.0f;
    accumFrames_ = 0;
}

} // namespace gck
