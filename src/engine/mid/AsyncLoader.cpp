#include "mid/AsyncLoader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace gck {

struct AsyncLoader::Impl {
    struct Step {
        std::string label;
        std::function<void()> fn;
        double weight = 1.0;
    };

    struct BackgroundWave {
        std::vector<Step> steps;
        std::atomic<std::uint32_t> remaining{0};

        BackgroundWave() = default;
        BackgroundWave(BackgroundWave&& other) noexcept
            : steps(std::move(other.steps)),
              remaining(other.remaining.load(std::memory_order_relaxed)) {}
        BackgroundWave& operator=(BackgroundWave&& other) noexcept {
            if (this != &other) {
                steps = std::move(other.steps);
                remaining.store(other.remaining.load(std::memory_order_relaxed), std::memory_order_relaxed);
            }
            return *this;
        }
    };

    struct WorkerDispatch {
        Impl* impl = nullptr;
        std::uint32_t waveIndex = 0;
        std::uint32_t stepIndex = 0;
    };

    explicit Impl(JobSystem& jobSystem) : jobs(jobSystem) {
        waves.emplace_back();
    }

    static double NormalizeWeight(float weight) noexcept {
        return weight > 0.01f ? static_cast<double>(weight) : 0.01;
    }

    void PrepareWaveLocked(std::uint32_t waveIndex, std::vector<Job>& outBatch) {
        outBatch.clear();
        BackgroundWave& wave = waves[waveIndex];
        const std::uint32_t count = static_cast<std::uint32_t>(wave.steps.size());
        if (count == 0u) {
            return;
        }

        if (currentLabel.empty() && !wave.steps[0].label.empty()) {
            currentLabel = wave.steps[0].label;
        }
        wave.remaining.store(count, std::memory_order_release);
        activeWorkers.fetch_add(count, std::memory_order_acq_rel);

        outBatch.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const WorkerDispatch dispatch{this, waveIndex, i};
            outBatch.push_back(JobSystem::MakeJob([dispatch]() {
                dispatch.impl->ExecuteWorkerStep(dispatch.waveIndex, dispatch.stepIndex);
            }));
        }
    }

    void ExecuteWorkerStep(std::uint32_t waveIndex, std::uint32_t stepIndex) noexcept {
        Step& step = waves[waveIndex].steps[stepIndex];

        if (!stopRequested.load(std::memory_order_acquire)) {
            if (!step.label.empty()) {
                try {
                    std::lock_guard<std::mutex> lock(mu);
                    if (!stopRequested.load(std::memory_order_relaxed)) {
                        currentLabel = step.label;
                    }
                } catch (...) {
                }
            }

            try {
                if (step.fn) {
                    step.fn();
                }
            } catch (const std::exception& e) {
                RecordWorkerFailure(e.what());
            } catch (...) {
                RecordWorkerFailure("Unknown async load error");
            }

            if (!stopRequested.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(mu);
                if (!stopRequested.load(std::memory_order_relaxed)) {
                    ++completedSteps;
                    completedWeight += step.weight;
                    if (totalWeight > 0.0) {
                        const double ratio = std::clamp(completedWeight / totalWeight, 0.0, 1.0);
                        progressAtomic.store(static_cast<float>(ratio), std::memory_order_release);
                    }
                }
            }
        }

        // Release worker callable once execution finishes to drop captured state early when safe.
        step.fn = {};

        std::vector<Job> nextBatch;
        BackgroundWave& wave = waves[waveIndex];
        if (wave.remaining.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
            try {
                std::lock_guard<std::mutex> lock(mu);
                if (!stopRequested.load(std::memory_order_acquire)) {
                    const std::uint32_t nextWave = waveIndex + 1u;
                    if (nextWave < static_cast<std::uint32_t>(waves.size()) && !waves[nextWave].steps.empty()) {
                        PrepareWaveLocked(nextWave, nextBatch);
                    } else {
                        backgroundDone.store(true, std::memory_order_release);
                        if (mainSteps.empty()) {
                            progressAtomic.store(1.0f, std::memory_order_release);
                            stateAtomic.store(AsyncLoadState::Succeeded, std::memory_order_release);
                        } else if (nextMainStep < mainSteps.size() && !mainSteps[nextMainStep].label.empty()) {
                            currentLabel = mainSteps[nextMainStep].label;
                        }
                    }
                }
            } catch (const std::exception& e) {
                RecordWorkerFailure(e.what());
                nextBatch.clear();
            } catch (...) {
                RecordWorkerFailure("AsyncLoader wave transition failed");
                nextBatch.clear();
            }
        }

        if (!nextBatch.empty()) {
            jobs.SubmitBatchRaw(nextBatch, JobPriority::Background);
        }

        if (activeWorkers.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
            std::lock_guard<std::mutex> lock(mu);
            if (stopRequested.load(std::memory_order_acquire)) {
                FinalizeStoppedLocked();
            }
            workerDoneCv.notify_all();
        }
    }

    void RecordWorkerFailure(const char* msg) noexcept {
        std::lock_guard<std::mutex> lock(mu);
        if (errorMessage.empty()) {
            try {
                errorMessage = (msg && msg[0] != '\0') ? msg : "Async load failed";
            } catch (...) {
            }
        }
        hasFailure.store(true, std::memory_order_release);
        stopRequested.store(true, std::memory_order_release);
    }

    void FinalizeStoppedLocked() noexcept {
        if (hasFailure.load(std::memory_order_acquire)) {
            stateAtomic.store(AsyncLoadState::Failed, std::memory_order_release);
        } else if (cancelRequested.load(std::memory_order_acquire)) {
            stateAtomic.store(AsyncLoadState::Cancelled, std::memory_order_release);
        }
    }

    JobSystem& jobs;
    mutable std::mutex mu;
    std::condition_variable workerDoneCv;

    std::vector<BackgroundWave> waves;
    std::vector<Step> mainSteps;
    std::size_t nextMainStep = 0;

    std::uint32_t totalSteps = 0;
    std::uint32_t completedSteps = 0;
    double totalWeight = 0.0;
    double completedWeight = 0.0;
    std::string currentLabel;
    std::string errorMessage;

    std::atomic<AsyncLoadState> stateAtomic{AsyncLoadState::Idle};
    std::atomic<float> progressAtomic{0.0f};
    std::atomic<std::uint32_t> activeWorkers{0};
    std::atomic<bool> backgroundDone{false};
    std::atomic<bool> cancelRequested{false};
    std::atomic<bool> hasFailure{false};
    std::atomic<bool> stopRequested{false};
};

AsyncLoader::AsyncLoader(JobSystem& jobs)
    : impl_(std::make_unique<Impl>(jobs)) {}

AsyncLoader::~AsyncLoader() {
    if (impl_) {
        CancelAndWait();
    }
}

AsyncLoader::AsyncLoader(AsyncLoader&& other) noexcept = default;

AsyncLoader& AsyncLoader::operator=(AsyncLoader&& other) noexcept {
    if (this != &other) {
        if (impl_) {
            CancelAndWait();
        }
        impl_ = std::move(other.impl_);
    }
    return *this;
}

void AsyncLoader::AddBackgroundStep(std::string label, std::function<void()> fn, float weight) {
    if (!impl_) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->stateAtomic.load(std::memory_order_acquire) != AsyncLoadState::Idle) {
        throw std::logic_error("AsyncLoader: cannot add steps after Start()");
    }
    if (impl_->waves.empty()) {
        impl_->waves.emplace_back();
    }
    impl_->waves.back().steps.push_back(Impl::Step{
        .label = std::move(label),
        .fn = std::move(fn),
        .weight = Impl::NormalizeWeight(weight),
    });
}

void AsyncLoader::AddBackgroundBarrier() {
    if (!impl_) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->stateAtomic.load(std::memory_order_acquire) != AsyncLoadState::Idle) {
        throw std::logic_error("AsyncLoader: cannot add barrier after Start()");
    }
    if (!impl_->waves.empty() && !impl_->waves.back().steps.empty()) {
        impl_->waves.emplace_back();
    }
}

void AsyncLoader::AddMainThreadStep(std::string label, std::function<void()> fn, float weight) {
    if (!impl_) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->stateAtomic.load(std::memory_order_acquire) != AsyncLoadState::Idle) {
        throw std::logic_error("AsyncLoader: cannot add steps after Start()");
    }
    impl_->mainSteps.push_back(Impl::Step{
        .label = std::move(label),
        .fn = std::move(fn),
        .weight = Impl::NormalizeWeight(weight),
    });
}

void AsyncLoader::Start() {
    if (!impl_) {
        return;
    }
    std::vector<Job> firstBatch;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->stateAtomic.load(std::memory_order_acquire) != AsyncLoadState::Idle) {
            return;
        }

        // Drop trailing empty wave left by a trailing AddBackgroundBarrier().
        while (!impl_->waves.empty() && impl_->waves.back().steps.empty()) {
            impl_->waves.pop_back();
        }

        impl_->totalSteps = 0;
        impl_->completedSteps = 0;
        impl_->totalWeight = 0.0;
        impl_->completedWeight = 0.0;
        impl_->nextMainStep = 0;
        impl_->errorMessage.clear();
        impl_->currentLabel.clear();
        impl_->cancelRequested.store(false, std::memory_order_release);
        impl_->hasFailure.store(false, std::memory_order_release);
        impl_->stopRequested.store(false, std::memory_order_release);
        impl_->progressAtomic.store(0.0f, std::memory_order_release);

        for (const auto& wave : impl_->waves) {
            impl_->totalSteps += static_cast<std::uint32_t>(wave.steps.size());
            for (const auto& s : wave.steps) {
                impl_->totalWeight += s.weight;
            }
        }
        impl_->totalSteps += static_cast<std::uint32_t>(impl_->mainSteps.size());
        for (const auto& s : impl_->mainSteps) {
            impl_->totalWeight += s.weight;
        }

        if (impl_->totalSteps == 0u) {
            impl_->backgroundDone.store(true, std::memory_order_release);
            impl_->progressAtomic.store(1.0f, std::memory_order_release);
            impl_->stateAtomic.store(AsyncLoadState::Succeeded, std::memory_order_release);
            return;
        }

        impl_->stateAtomic.store(AsyncLoadState::Running, std::memory_order_release);
        if (!impl_->waves.empty()) {
            impl_->backgroundDone.store(false, std::memory_order_release);
            impl_->PrepareWaveLocked(0u, firstBatch);
        } else {
            impl_->backgroundDone.store(true, std::memory_order_release);
            if (!impl_->mainSteps.empty() && !impl_->mainSteps[0].label.empty()) {
                impl_->currentLabel = impl_->mainSteps[0].label;
            }
        }
    }

    if (!firstBatch.empty()) {
        impl_->jobs.SubmitBatchRaw(firstBatch, JobPriority::Background);
    }
}

AsyncLoadState AsyncLoader::PumpMainThread(double budgetMs) {
    if (!impl_) {
        return AsyncLoadState::Idle;
    }

    const AsyncLoadState current = impl_->stateAtomic.load(std::memory_order_acquire);
    if (current != AsyncLoadState::Running) {
        return current;
    }

    if (impl_->stopRequested.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->activeWorkers.load(std::memory_order_acquire) == 0u) {
            impl_->FinalizeStoppedLocked();
        }
        return impl_->stateAtomic.load(std::memory_order_acquire);
    }

    if (!impl_->backgroundDone.load(std::memory_order_acquire)) {
        return AsyncLoadState::Running;
    }

    using Clock = std::chrono::steady_clock;
    const auto startTime = Clock::now();
    const double safeBudgetMs = std::max(0.0, budgetMs);

    while (impl_->nextMainStep < impl_->mainSteps.size()) {
        if (impl_->stopRequested.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(impl_->mu);
            impl_->FinalizeStoppedLocked();
            return impl_->stateAtomic.load(std::memory_order_acquire);
        }

        Impl::Step& step = impl_->mainSteps[impl_->nextMainStep];
        {
            std::lock_guard<std::mutex> lock(impl_->mu);
            if (!step.label.empty()) {
                impl_->currentLabel = step.label;
            }
        }

        try {
            if (step.fn) {
                step.fn();
            }
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lock(impl_->mu);
            if (impl_->errorMessage.empty()) {
                impl_->errorMessage = (e.what() && e.what()[0] != '\0') ? e.what() : "Main-thread load step failed";
            }
            impl_->hasFailure.store(true, std::memory_order_release);
            impl_->stopRequested.store(true, std::memory_order_release);
            impl_->stateAtomic.store(AsyncLoadState::Failed, std::memory_order_release);
            return AsyncLoadState::Failed;
        } catch (...) {
            std::lock_guard<std::mutex> lock(impl_->mu);
            if (impl_->errorMessage.empty()) {
                impl_->errorMessage = "Unknown main-thread async load error";
            }
            impl_->hasFailure.store(true, std::memory_order_release);
            impl_->stopRequested.store(true, std::memory_order_release);
            impl_->stateAtomic.store(AsyncLoadState::Failed, std::memory_order_release);
            return AsyncLoadState::Failed;
        }

        step.fn = {};

        {
            std::lock_guard<std::mutex> lock(impl_->mu);
            ++impl_->completedSteps;
            impl_->completedWeight += step.weight;
            ++impl_->nextMainStep;
            if (impl_->totalWeight > 0.0) {
                const double ratio = std::clamp(impl_->completedWeight / impl_->totalWeight, 0.0, 1.0);
                impl_->progressAtomic.store(static_cast<float>(ratio), std::memory_order_release);
            }
            if (impl_->nextMainStep < impl_->mainSteps.size() &&
                !impl_->mainSteps[impl_->nextMainStep].label.empty()) {
                impl_->currentLabel = impl_->mainSteps[impl_->nextMainStep].label;
            }
        }

        const double elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - startTime).count();
        if (elapsedMs >= safeBudgetMs) {
            break;
        }
    }

    if (impl_->nextMainStep >= impl_->mainSteps.size()) {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->progressAtomic.store(1.0f, std::memory_order_release);
        impl_->stateAtomic.store(AsyncLoadState::Succeeded, std::memory_order_release);
        return AsyncLoadState::Succeeded;
    }

    return impl_->stateAtomic.load(std::memory_order_acquire);
}

AsyncLoadSnapshot AsyncLoader::Snapshot() const {
    if (!impl_) {
        return {};
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    AsyncLoadSnapshot snap{};
    snap.state = impl_->stateAtomic.load(std::memory_order_acquire);
    snap.progress = impl_->progressAtomic.load(std::memory_order_acquire);
    snap.completedSteps = impl_->completedSteps;
    snap.totalSteps = impl_->totalSteps;
    snap.currentLabel = impl_->currentLabel;
    snap.errorMessage = impl_->errorMessage;
    return snap;
}

AsyncLoadState AsyncLoader::State() const noexcept {
    return impl_ ? impl_->stateAtomic.load(std::memory_order_acquire) : AsyncLoadState::Idle;
}

float AsyncLoader::Progress() const noexcept {
    return impl_ ? impl_->progressAtomic.load(std::memory_order_acquire) : 0.0f;
}

bool AsyncLoader::IsRunning() const noexcept {
    return State() == AsyncLoadState::Running;
}

void AsyncLoader::Cancel() noexcept {
    if (!impl_) {
        return;
    }
    impl_->cancelRequested.store(true, std::memory_order_release);
    impl_->stopRequested.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->activeWorkers.load(std::memory_order_acquire) == 0u &&
        impl_->stateAtomic.load(std::memory_order_acquire) == AsyncLoadState::Running) {
        impl_->FinalizeStoppedLocked();
    }
}

void AsyncLoader::CancelAndWait() noexcept {
    if (!impl_) {
        return;
    }
    impl_->cancelRequested.store(true, std::memory_order_release);
    impl_->stopRequested.store(true, std::memory_order_release);

    if (JobSystem::CurrentWorkerIndex() > 0u) {
        while (impl_->activeWorkers.load(std::memory_order_acquire) > 0u) {
            if (!impl_->jobs.TryHelpOne(JobPriority::Background)) {
                std::this_thread::yield();
            }
        }
    }

    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->workerDoneCv.wait(lock, [this]() {
        return impl_->activeWorkers.load(std::memory_order_acquire) == 0u;
    });
    if (impl_->stateAtomic.load(std::memory_order_acquire) == AsyncLoadState::Running) {
        impl_->FinalizeStoppedLocked();
    }
}

void AsyncLoader::Reset() {
    if (!impl_) {
        return;
    }
    CancelAndWait();

    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->waves.clear();
    impl_->waves.emplace_back();
    impl_->mainSteps.clear();
    impl_->nextMainStep = 0;
    impl_->totalSteps = 0;
    impl_->completedSteps = 0;
    impl_->totalWeight = 0.0;
    impl_->completedWeight = 0.0;
    impl_->currentLabel.clear();
    impl_->errorMessage.clear();
    impl_->backgroundDone.store(false, std::memory_order_release);
    impl_->cancelRequested.store(false, std::memory_order_release);
    impl_->hasFailure.store(false, std::memory_order_release);
    impl_->stopRequested.store(false, std::memory_order_release);
    impl_->progressAtomic.store(0.0f, std::memory_order_release);
    impl_->stateAtomic.store(AsyncLoadState::Idle, std::memory_order_release);
}

} // namespace gck
