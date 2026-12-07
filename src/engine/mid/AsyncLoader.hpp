#pragma once

#include "Export.hpp"
#include "core/JobSystem.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace gck {

enum class AsyncLoadState : std::uint8_t {
    Idle = 0,
    Running = 1,
    Succeeded = 2,
    Failed = 3,
    Cancelled = 4,
};

struct AsyncLoadSnapshot {
    AsyncLoadState state = AsyncLoadState::Idle;
    float progress = 0.0f;
    std::uint32_t completedSteps = 0;
    std::uint32_t totalSteps = 0;
    std::string currentLabel;
    std::string errorMessage;
};

// Staged asynchronous loader built on JobSystem (JobPriority::Background):
// - Executes background CPU preparation steps in parallel waves separated by barriers
// - Captures worker exceptions safely so worker threads never call std::terminate()
// - Time-slices sequential main-thread GPU commit steps inside PumpMainThread(budgetMs)
// - Supports lock-safe progress/stage snapshots and blocking cancellation via CancelAndWait()
class AsyncLoader final {
public:
    GCK_ENGINE_API explicit AsyncLoader(JobSystem& jobs);
    GCK_ENGINE_API ~AsyncLoader();

    AsyncLoader(const AsyncLoader&) = delete;
    AsyncLoader& operator=(const AsyncLoader&) = delete;
    GCK_ENGINE_API AsyncLoader(AsyncLoader&& other) noexcept;
    GCK_ENGINE_API AsyncLoader& operator=(AsyncLoader&& other) noexcept;

    GCK_ENGINE_API void AddBackgroundStep(std::string label, std::function<void()> fn, float weight = 1.0f);
    GCK_ENGINE_API void AddBackgroundBarrier();
    GCK_ENGINE_API void AddMainThreadStep(std::string label, std::function<void()> fn, float weight = 1.0f);

    GCK_ENGINE_API void Start();
    GCK_ENGINE_API AsyncLoadState PumpMainThread(double budgetMs = 4.0);

    GCK_ENGINE_API AsyncLoadSnapshot Snapshot() const;
    GCK_ENGINE_API AsyncLoadState State() const noexcept;
    GCK_ENGINE_API float Progress() const noexcept;
    GCK_ENGINE_API bool IsRunning() const noexcept;

    GCK_ENGINE_API void Cancel() noexcept;
    GCK_ENGINE_API void CancelAndWait() noexcept;
    GCK_ENGINE_API void Reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gck
