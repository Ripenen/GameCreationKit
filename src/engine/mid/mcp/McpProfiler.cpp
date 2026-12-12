#include "mid/mcp/McpProfiler.hpp"

#ifdef GCK_ENABLE_MCP

#include "low/GpuContext.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"
#include "mid/mcp/McpSimulationControl.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace gck {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

constexpr std::size_t kMaxFrameCpuScopes = 32;
constexpr double kBytesToMiB = 1.0 / (1024.0 * 1024.0);
constexpr auto kStallTimeout = std::chrono::seconds(10);

struct FrameCpuScopeAccum {
    const char* name = nullptr;
    double durationMs = 0.0;
};

thread_local bool gProfilingMainThreadActive = false;
thread_local double gFramePhysicsMs = 0.0;
thread_local std::array<FrameCpuScopeAccum, kMaxFrameCpuScopes> gFrameCpuScopes{};
thread_local std::uint32_t gFrameCpuScopeCount = 0;

std::int64_t NowTicks() noexcept {
    return Clock::now().time_since_epoch().count();
}

double TicksToMs(std::int64_t deltaTicks) noexcept {
    if (deltaTicks <= 0) {
        return 0.0;
    }
    using Period = Clock::period;
    return static_cast<double>(deltaTicks) * (1000.0 * static_cast<double>(Period::num) / static_cast<double>(Period::den));
}

void AccumulateCpuScope(const char* name, double durationMs) noexcept {
    if (!name || !name[0] || durationMs < 0.0) {
        return;
    }
    for (std::uint32_t i = 0; i < gFrameCpuScopeCount; ++i) {
        if (gFrameCpuScopes[i].name == name || std::strcmp(gFrameCpuScopes[i].name, name) == 0) {
            gFrameCpuScopes[i].durationMs += durationMs;
            return;
        }
    }
    if (gFrameCpuScopeCount < kMaxFrameCpuScopes) {
        gFrameCpuScopes[gFrameCpuScopeCount++] = {.name = name, .durationMs = durationMs};
    }
}

struct MemoryUsageSnapshot {
    double ramWorkingSetMB = 0.0;
    double ramPrivateMB = 0.0;
    double ramPeakWorkingSetMB = 0.0;
    bool vramAvailable = false;
    double vramUsageMB = 0.0;
    double vramBudgetMB = 0.0;
    double vramTotalMB = 0.0;
    double sharedGpuMemoryUsageMB = 0.0;
    double sharedGpuMemoryTotalMB = 0.0;
};

MemoryUsageSnapshot SampleMemoryUsage(const GpuContext& gpu) noexcept {
    MemoryUsageSnapshot snap{};

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        snap.ramWorkingSetMB = static_cast<double>(pmc.WorkingSetSize) * kBytesToMiB;
        snap.ramPrivateMB = static_cast<double>(pmc.PrivateUsage) * kBytesToMiB;
        snap.ramPeakWorkingSetMB = static_cast<double>(pmc.PeakWorkingSetSize) * kBytesToMiB;
    }

    const auto& adapter = gpu.Core().GetDeviceDesc(gpu.Device()).adapterDesc;
    snap.vramTotalMB = static_cast<double>(adapter.videoMemorySize) * kBytesToMiB;
    snap.sharedGpuMemoryTotalMB = static_cast<double>(adapter.sharedSystemMemorySize) * kBytesToMiB;

    nri::VideoMemoryInfo localMem{};
    if (gpu.Helper().QueryVideoMemoryInfo(gpu.Device(), nri::MemoryLocation::DEVICE, localMem) == nri::Result::SUCCESS) {
        snap.vramAvailable = true;
        snap.vramUsageMB = static_cast<double>(localMem.usageSize) * kBytesToMiB;
        snap.vramBudgetMB = static_cast<double>(localMem.budgetSize) * kBytesToMiB;
    }

    nri::VideoMemoryInfo sharedMem{};
    if (gpu.Helper().QueryVideoMemoryInfo(gpu.Device(), nri::MemoryLocation::HOST_UPLOAD, sharedMem) ==
        nri::Result::SUCCESS) {
        snap.sharedGpuMemoryUsageMB = static_cast<double>(sharedMem.usageSize) * kBytesToMiB;
    }

    return snap;
}

struct DistributionStats {
    double avg = 0.0;
    double min = 0.0;
    double max = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
};

double PercentileSorted(const std::vector<double>& sorted, double percentile) noexcept {
    if (sorted.empty()) {
        return 0.0;
    }
    if (sorted.size() == 1u) {
        return sorted[0];
    }
    const double pos = (percentile / 100.0) * static_cast<double>(sorted.size() - 1u);
    const auto lo = static_cast<std::size_t>(std::floor(pos));
    const auto hi = std::min(lo + 1u, sorted.size() - 1u);
    const double frac = pos - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

DistributionStats ComputeDistribution(std::vector<double>& scratch) noexcept {
    if (scratch.empty()) {
        return {};
    }
    double sum = 0.0;
    for (double v : scratch) {
        sum += v;
    }
    std::sort(scratch.begin(), scratch.end());
    return {
        .avg = sum / static_cast<double>(scratch.size()),
        .min = scratch.front(),
        .max = scratch.back(),
        .p50 = PercentileSorted(scratch, 50.0),
        .p95 = PercentileSorted(scratch, 95.0),
        .p99 = PercentileSorted(scratch, 99.0),
    };
}

Json DistributionToJson(const DistributionStats& d) {
    return {
        {"avg", d.avg},
        {"min", d.min},
        {"max", d.max},
        {"p50", d.p50},
        {"p95", d.p95},
        {"p99", d.p99},
    };
}

struct CountSummary {
    double avg = 0.0;
    std::uint64_t min = 0;
    std::uint64_t max = 0;
};

template <typename Getter>
CountSummary SummarizeCount(const auto& samples, Getter&& getter) noexcept {
    if (samples.empty()) {
        return {};
    }
    std::uint64_t sum = 0;
    std::uint64_t minVal = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t maxVal = 0;
    std::size_t count = 0;
    for (const auto& s : samples) {
        if (!s.hasRenderStats) {
            continue;
        }
        const std::uint64_t v = static_cast<std::uint64_t>(getter(s.renderStats));
        sum += v;
        minVal = std::min(minVal, v);
        maxVal = std::max(maxVal, v);
        ++count;
    }
    if (count == 0u) {
        return {};
    }
    return {
        .avg = static_cast<double>(sum) / static_cast<double>(count),
        .min = minVal,
        .max = maxVal,
    };
}

Json CountSummaryToJson(const CountSummary& c) {
    return {
        {"avg", c.avg},
        {"min", c.min},
        {"max", c.max},
    };
}

double MsToFps(double ms) noexcept {
    return (ms > 1e-6) ? (1000.0 / ms) : 0.0;
}

} // namespace

ScopedGpuProfileScope::ScopedGpuProfileScope(GpuContext& gpu, nri::CommandBuffer& commands, const char* name) noexcept
    : gpu_(&gpu), commands_(&commands) {
    passIndex_ = gpu.BeginGpuProfilePass(commands, name);
}

ScopedGpuProfileScope::~ScopedGpuProfileScope() noexcept {
    if (gpu_ && commands_ && passIndex_ != GpuContext::InvalidGpuProfilePass) {
        gpu_->EndGpuProfilePass(*commands_, passIndex_);
    }
}

ScopedCpuProfileScope::ScopedCpuProfileScope(const char* name) noexcept {
    if (gProfilingMainThreadActive && name && name[0]) {
        name_ = name;
        startTicks_ = NowTicks();
        active_ = true;
    }
}

ScopedCpuProfileScope::~ScopedCpuProfileScope() noexcept {
    if (active_) {
        AccumulateCpuScope(name_, TicksToMs(NowTicks() - startTicks_));
    }
}

namespace detail_mcp {

ScopedPhysicsCpuTimer::ScopedPhysicsCpuTimer() noexcept {
    if (gProfilingMainThreadActive) {
        startTicks_ = NowTicks();
        active_ = true;
    }
}

ScopedPhysicsCpuTimer::~ScopedPhysicsCpuTimer() noexcept {
    if (active_) {
        gFramePhysicsMs += TicksToMs(NowTicks() - startTicks_);
    }
}

struct McpProfilerSession::Impl final {
    enum class State { Idle, Active, Completed, Cancelled };

    struct FrameSample {
        double frameWallMs = 0.0;
        double cpuWorkMs = 0.0;
        double gpuFrameMs = 0.0;
        double presentWaitMs = 0.0;
        double gameUpdateMs = 0.0;
        double physicsMs = 0.0;
        double gameLogicMs = 0.0;
        double renderCpuMs = 0.0;
        double renderOffscreenMs = 0.0;
        double drawOverlayMs = 0.0;
        bool hasGpuFrameMs = false;
        bool hasRenderStats = false;
        RenderStats3D renderStats{};
    };

    struct NamedSeries {
        std::string name;
        std::vector<double> values;
        std::uint32_t activeFrames = 0;
    };

    explicit Impl(GpuContext& gpuRef) : gpu(gpuRef) {}

    void RecordNamedValue(std::vector<NamedSeries>& seriesList, const char* name, std::uint32_t sampleIdx,
        double valueMs) {
        if (!name || !name[0] || sampleIdx >= config.frames) {
            return;
        }
        for (NamedSeries& s : seriesList) {
            if (s.name == name) {
                s.values[sampleIdx] += valueMs;
                ++s.activeFrames;
                return;
            }
        }
        NamedSeries added{};
        added.name = name;
        added.values.assign(config.frames, 0.0);
        added.values[sampleIdx] = valueMs;
        added.activeFrames = 1;
        seriesList.push_back(std::move(added));
    }

    void RecordResolvedGpuFrame(const GpuResolvedProfileFrame& resolved) {
        if (resolved.profileTag >= config.frames) {
            return;
        }
        const auto sampleIdx = static_cast<std::uint32_t>(resolved.profileTag);
        if (resolved.hasGpuFrameMs) {
            samples[sampleIdx].gpuFrameMs = static_cast<double>(resolved.gpuFrameMs);
            samples[sampleIdx].hasGpuFrameMs = true;
        }
        if (config.gpuPasses && resolved.hasPassTimings) {
            for (const GpuPassTiming& pass : resolved.passes) {
                RecordNamedValue(gpuPassSeries, pass.name, sampleIdx, static_cast<double>(pass.durationMs));
            }
        }
    }

    void DisableGpuProfilingOnMainThread() noexcept {
        if (gpuProfilingEnabledOnMainThread) {
            gpu.SetGpuProfiling(false, false);
            gpuProfilingEnabledOnMainThread = false;
        }
        gProfilingMainThreadActive = false;
        gFramePhysicsMs = 0.0;
        gFrameCpuScopeCount = 0;
    }

    Json BuildReportJson() const {
        const std::size_t n = samples.size();
        std::vector<double> scratch;
        scratch.reserve(n);

        const auto distOf = [&](auto&& extractor) -> DistributionStats {
            scratch.clear();
            for (const FrameSample& s : samples) {
                scratch.push_back(extractor(s));
            }
            return ComputeDistribution(scratch);
        };

        const DistributionStats frameDist = distOf([](const FrameSample& s) { return s.frameWallMs; });
        const DistributionStats cpuWorkDist = distOf([](const FrameSample& s) { return s.cpuWorkMs; });
        const DistributionStats presentWaitDist = distOf([](const FrameSample& s) { return s.presentWaitMs; });
        const DistributionStats gameUpdateDist = distOf([](const FrameSample& s) { return s.gameUpdateMs; });
        const DistributionStats physicsDist = distOf([](const FrameSample& s) { return s.physicsMs; });
        const DistributionStats gameLogicDist = distOf([](const FrameSample& s) { return s.gameLogicMs; });
        const DistributionStats renderCpuDist = distOf([](const FrameSample& s) { return s.renderCpuMs; });
        const DistributionStats renderOffscreenDist = distOf([](const FrameSample& s) { return s.renderOffscreenMs; });
        const DistributionStats drawOverlayDist = distOf([](const FrameSample& s) { return s.drawOverlayMs; });

        scratch.clear();
        for (const FrameSample& s : samples) {
            if (s.hasGpuFrameMs) {
                scratch.push_back(s.gpuFrameMs);
            }
        }
        const bool gpuTimestampsAvailable = !scratch.empty();
        const DistributionStats gpuFrameDist = ComputeDistribution(scratch);

        auto buildNamedSeriesArray = [&](const std::vector<NamedSeries>& list) {
            struct Entry {
                const NamedSeries* series = nullptr;
                DistributionStats stats{};
            };
            std::vector<Entry> entries;
            entries.reserve(list.size());
            for (const NamedSeries& series : list) {
                scratch = series.values;
                entries.push_back({&series, ComputeDistribution(scratch)});
            }
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
                if (a.stats.avg != b.stats.avg) {
                    return a.stats.avg > b.stats.avg;
                }
                return a.series->name < b.series->name;
            });
            Json arr = Json::array();
            for (const Entry& e : entries) {
                arr.push_back({
                    {"name", e.series->name},
                    {"activeFrames", e.series->activeFrames},
                    {"avgMs", e.stats.avg},
                    {"minMs", e.stats.min},
                    {"maxMs", e.stats.max},
                    {"p50Ms", e.stats.p50},
                    {"p95Ms", e.stats.p95},
                    {"p99Ms", e.stats.p99},
                });
            }
            return arr;
        };

        const auto& adapter = gpu.Core().GetDeviceDesc(gpu.Device()).adapterDesc;

        Json report = {
            {"frames", config.frames},
            {"warmupFrames", config.warmupFrames},
            {"gpuPassesEnabled", config.gpuPasses},
            {"gpuTimestampsAvailable", gpuTimestampsAvailable},
            {"durationSeconds", captureDurationSeconds},
            {"adapter", {
                {"name", std::string(adapter.name)},
                {"dedicatedVideoMemoryMB", static_cast<double>(adapter.videoMemorySize) * kBytesToMiB},
                {"sharedSystemMemoryMB", static_cast<double>(adapter.sharedSystemMemorySize) * kBytesToMiB},
            }},
            {"fps", {
                {"avg", MsToFps(frameDist.avg)},
                {"min", MsToFps(frameDist.max)},
                {"max", MsToFps(frameDist.min)},
                {"median", MsToFps(frameDist.p50)},
                {"low5Percent", MsToFps(frameDist.p95)},
                {"low1Percent", MsToFps(frameDist.p99)},
            }},
            {"frameTimeMs", DistributionToJson(frameDist)},
            {"cpuWorkMs", DistributionToJson(cpuWorkDist)},
            {"gpuFrameMs", DistributionToJson(gpuFrameDist)},
            {"presentWaitMs", DistributionToJson(presentWaitDist)},
            {"cpuBreakdownMs", {
                {"gameUpdate", DistributionToJson(gameUpdateDist)},
                {"physics", DistributionToJson(physicsDist)},
                {"gameLogic", DistributionToJson(gameLogicDist)},
                {"renderCpu", DistributionToJson(renderCpuDist)},
                {"renderOffscreen", DistributionToJson(renderOffscreenDist)},
                {"drawOverlay", DistributionToJson(drawOverlayDist)},
                {"customScopes", buildNamedSeriesArray(cpuScopeSeries)},
            }},
            {"gpuPasses", config.gpuPasses ? buildNamedSeriesArray(gpuPassSeries) : Json::array()},
            {"memory", {
                {"ramWorkingSetMB", endMemory.ramWorkingSetMB},
                {"ramPrivateMB", endMemory.ramPrivateMB},
                {"ramPeakWorkingSetMB", endMemory.ramPeakWorkingSetMB},
                {"ramDeltaMB", endMemory.ramWorkingSetMB - startMemory.ramWorkingSetMB},
                {"vramAvailable", endMemory.vramAvailable},
                {"vramUsageMB", endMemory.vramUsageMB},
                {"vramBudgetMB", endMemory.vramBudgetMB},
                {"vramTotalMB", endMemory.vramTotalMB},
                {"vramDeltaMB", endMemory.vramAvailable && startMemory.vramAvailable
                    ? (endMemory.vramUsageMB - startMemory.vramUsageMB)
                    : 0.0},
                {"sharedGpuMemoryUsageMB", endMemory.sharedGpuMemoryUsageMB},
                {"sharedGpuMemoryTotalMB", endMemory.sharedGpuMemoryTotalMB},
            }},
            {"render", {
                {"totalObjects", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.totalObjects; }))},
                {"visibleObjects", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.visibleObjects; }))},
                {"culledObjects", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) {
                        return r.totalObjects >= r.visibleObjects ? (r.totalObjects - r.visibleObjects) : 0u;
                    }))},
                {"instancedDrawCalls", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.instancedDrawCalls; }))},
                {"shadowDrawCalls", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.shadowDrawCalls; }))},
                {"totalDrawCalls", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.instancedDrawCalls + r.shadowDrawCalls; }))},
                {"renderedTriangles", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.renderedTriangles; }))},
                {"shadowTriangles", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.shadowTriangles; }))},
                {"localLightCount", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.localLightCount; }))},
                {"particleCount", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.particleCount; }))},
                {"skinnedDispatches", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.skinnedDispatches; }))},
                {"skinnedVertices", CountSummaryToJson(SummarizeCount(samples,
                    [](const RenderStats3D& r) { return r.skinnedVertices; }))},
            }},
            {"simulation", SimulationSnapshotToJson(finalSimSnapshot)},
        };
        return report;
    }

    void BumpProgressAndMaybeNotify(std::uint32_t stepCount) noexcept {
        if ((stepCount & 7u) != 0u) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(mutex);
            ++progressCounter;
        }
        cv.notify_all();
    }

    GpuContext& gpu;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> activeAtomic{false};

    State state = State::Idle;
    bool shuttingDown = false;
    std::uint64_t progressCounter = 0;

    // Main-thread owned while state == Active; read by worker only after state == Completed.
    ProfileConfig config{};
    bool gpuProfilingEnabledOnMainThread = false;
    std::uint32_t completedWarmup = 0;
    std::uint32_t collectedFrames = 0;
    std::uint64_t frameIndexBeforeRender = 0;
    bool captureStarted = false;
    bool hasPrevEndTime = false;
    Clock::time_point prevEndTime{};
    Clock::time_point frameBeginTime{};
    Clock::time_point captureStartTime{};
    double captureDurationSeconds = 0.0;

    MemoryUsageSnapshot startMemory{};
    MemoryUsageSnapshot endMemory{};
    McpSimulationSnapshot finalSimSnapshot{};

    std::vector<FrameSample> samples;
    std::vector<NamedSeries> gpuPassSeries;
    std::vector<NamedSeries> cpuScopeSeries;
};

McpProfilerSession::McpProfilerSession(GpuContext& gpu)
    : impl_(std::make_unique<Impl>(gpu)) {}

McpProfilerSession::~McpProfilerSession() {
    Shutdown();
}

bool McpProfilerSession::IsActive() const noexcept {
    return impl_->activeAtomic.load(std::memory_order_acquire);
}

void McpProfilerSession::StartOnMainThread(const ProfileConfig& config) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->shuttingDown) {
            throw std::runtime_error("MCP server is shutting down");
        }
        if (impl_->state == Impl::State::Active) {
            throw std::runtime_error("A profiling session is already in progress");
        }
        impl_->config = config;
        impl_->completedWarmup = 0;
        impl_->collectedFrames = 0;
        impl_->captureStarted = false;
        impl_->hasPrevEndTime = false;
        impl_->captureDurationSeconds = 0.0;
        impl_->startMemory = {};
        impl_->endMemory = {};
        impl_->finalSimSnapshot = {};

        impl_->samples.assign(config.frames, Impl::FrameSample{});
        impl_->gpuPassSeries.clear();
        impl_->gpuPassSeries.reserve(32);
        impl_->cpuScopeSeries.clear();
        impl_->cpuScopeSeries.reserve(32);

        impl_->state = Impl::State::Active;
        ++impl_->progressCounter;
    }

    try {
        impl_->gpu.SetGpuProfiling(true, config.gpuPasses);
    } catch (...) {
        {
            const std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->state = Impl::State::Idle;
        }
        impl_->activeAtomic.store(false, std::memory_order_release);
        throw;
    }

    impl_->gpuProfilingEnabledOnMainThread = true;
    impl_->activeAtomic.store(true, std::memory_order_release);
}

void McpProfilerSession::PrepareFrameOnMainThread() noexcept {
    if (!impl_->activeAtomic.load(std::memory_order_acquire)) {
        if (impl_->gpuProfilingEnabledOnMainThread) {
            impl_->DisableGpuProfilingOnMainThread();
        }
        return;
    }

    gFramePhysicsMs = 0.0;
    gFrameCpuScopeCount = 0;
    gProfilingMainThreadActive = true;
    impl_->frameIndexBeforeRender = impl_->gpu.FrameIndex();
    impl_->frameBeginTime = Clock::now();

    if (impl_->completedWarmup >= impl_->config.warmupFrames) {
        if (!impl_->captureStarted) {
            impl_->captureStarted = true;
            impl_->captureStartTime = impl_->frameBeginTime;
            impl_->startMemory = SampleMemoryUsage(impl_->gpu);
        }
        impl_->gpu.SetNextFrameProfileTag(impl_->collectedFrames);
    } else {
        impl_->gpu.SetNextFrameProfileTag(GpuResolvedProfileFrame::InvalidTag);
    }
}

void McpProfilerSession::EndFrameOnMainThread(const FrameCpuTimingInput& cpuTiming,
    const std::optional<RenderStats3D>& renderStats,
    const McpSimulationControl& simControl) noexcept {
    const auto endNow = Clock::now();
    const double physicsMs = gFramePhysicsMs;
    const std::uint32_t scopeCount = gFrameCpuScopeCount;
    std::array<FrameCpuScopeAccum, kMaxFrameCpuScopes> frameScopes{};
    for (std::uint32_t i = 0; i < scopeCount; ++i) {
        frameScopes[i] = gFrameCpuScopes[i];
    }
    gFramePhysicsMs = 0.0;
    gFrameCpuScopeCount = 0;

    if (!impl_->activeAtomic.load(std::memory_order_acquire)) {
        if (impl_->gpuProfilingEnabledOnMainThread) {
            impl_->DisableGpuProfilingOnMainThread();
        }
        return;
    }

    // Only count frames that actually submitted GPU work.
    if (impl_->gpu.FrameIndex() == impl_->frameIndexBeforeRender) {
        return;
    }

    impl_->RecordResolvedGpuFrame(impl_->gpu.LastResolvedProfileFrame());

    double wallMs = 0.0;
    if (impl_->hasPrevEndTime) {
        wallMs = std::chrono::duration<double, std::milli>(endNow - impl_->prevEndTime).count();
    } else if (cpuTiming.frameWallMs > 0.0) {
        wallMs = cpuTiming.frameWallMs;
    } else {
        wallMs = std::chrono::duration<double, std::milli>(endNow - impl_->frameBeginTime).count();
    }
    impl_->prevEndTime = endNow;
    impl_->hasPrevEndTime = true;

    if (impl_->completedWarmup < impl_->config.warmupFrames) {
        ++impl_->completedWarmup;
        impl_->BumpProgressAndMaybeNotify(impl_->completedWarmup);
        return;
    }

    const std::uint32_t sampleIdx = impl_->collectedFrames;
    const GpuRenderCpuTimings gpuCpu = impl_->gpu.LastRenderCpuTimings();
    auto& sample = impl_->samples[sampleIdx];
    sample.frameWallMs = wallMs;
    sample.gameUpdateMs = cpuTiming.ranUpdate ? cpuTiming.gameUpdateMs : 0.0;
    sample.physicsMs = cpuTiming.ranUpdate ? physicsMs : 0.0;
    sample.gameLogicMs = std::max(0.0, sample.gameUpdateMs - sample.physicsMs);
    sample.renderOffscreenMs = gpuCpu.prePassMs;
    sample.drawOverlayMs = gpuCpu.drawOverlayMs;
    sample.renderCpuMs = gpuCpu.recordAndSubmitMs;
    sample.presentWaitMs = gpuCpu.presentWaitMs;
    sample.cpuWorkMs = sample.gameUpdateMs + sample.renderCpuMs;
    if (renderStats) {
        sample.hasRenderStats = true;
        sample.renderStats = *renderStats;
    }

    for (std::uint32_t i = 0; i < scopeCount; ++i) {
        impl_->RecordNamedValue(impl_->cpuScopeSeries, frameScopes[i].name, sampleIdx, frameScopes[i].durationMs);
    }

    ++impl_->collectedFrames;
    if (impl_->collectedFrames >= impl_->config.frames) {
        impl_->captureDurationSeconds = std::chrono::duration<double>(endNow - impl_->captureStartTime).count();
        try {
            impl_->gpu.FlushGpuProfileTimings([this](const GpuResolvedProfileFrame& resolved) {
                impl_->RecordResolvedGpuFrame(resolved);
            });
        } catch (...) {
            // Keep collected frames even if GPU flush encounters a device error.
        }
        impl_->endMemory = SampleMemoryUsage(impl_->gpu);
        impl_->finalSimSnapshot = simControl.Snapshot();
        impl_->DisableGpuProfilingOnMainThread();

        {
            const std::lock_guard<std::mutex> lock(impl_->mutex);
            if (impl_->state == Impl::State::Active) {
                impl_->state = Impl::State::Completed;
            }
            ++impl_->progressCounter;
        }
        impl_->activeAtomic.store(false, std::memory_order_release);
        impl_->cv.notify_all();
        return;
    }

    impl_->BumpProgressAndMaybeNotify(impl_->completedWarmup + impl_->collectedFrames);
}

nlohmann::json McpProfilerSession::WaitAndBuildReport(std::stop_token stop) {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    std::uint64_t lastProgress = impl_->progressCounter;

    while (!impl_->shuttingDown && !stop.stop_requested()) {
        if (impl_->state == Impl::State::Completed) {
            Json report = impl_->BuildReportJson();
            impl_->state = Impl::State::Idle;
            return report;
        }
        if (impl_->state != Impl::State::Active) {
            impl_->state = Impl::State::Idle;
            throw std::runtime_error("Profiling session was cancelled");
        }
        const bool woke = impl_->cv.wait_for(lock, kStallTimeout, [&] {
            return impl_->state != Impl::State::Active ||
                impl_->progressCounter != lastProgress ||
                impl_->shuttingDown ||
                stop.stop_requested();
        });
        if (!woke && impl_->state == Impl::State::Active && impl_->progressCounter == lastProgress) {
            impl_->state = Impl::State::Cancelled;
            impl_->activeAtomic.store(false, std::memory_order_release);
            throw std::runtime_error("Timed out waiting for profiled frames (window may be minimized or stalled)");
        }
        lastProgress = impl_->progressCounter;
    }

    if (impl_->state == Impl::State::Active) {
        impl_->state = Impl::State::Cancelled;
        impl_->activeAtomic.store(false, std::memory_order_release);
    }
    throw std::runtime_error("MCP server stopped during profile_frames");
}

void McpProfilerSession::Cancel() noexcept {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->state == Impl::State::Active || impl_->state == Impl::State::Completed) {
            impl_->state = Impl::State::Cancelled;
        }
    }
    impl_->activeAtomic.store(false, std::memory_order_release);
    impl_->cv.notify_all();
}

void McpProfilerSession::Shutdown() noexcept {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->shuttingDown = true;
        if (impl_->state == Impl::State::Active) {
            impl_->state = Impl::State::Cancelled;
        }
    }
    impl_->activeAtomic.store(false, std::memory_order_release);
    impl_->cv.notify_all();
}

} // namespace detail_mcp
} // namespace gck

#endif // GCK_ENABLE_MCP
