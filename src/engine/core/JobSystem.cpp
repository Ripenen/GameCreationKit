#include "core/JobSystem.hpp"

#include <array>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <immintrin.h>
#endif

namespace gck {
namespace {

constexpr std::size_t QueueCapacity = 4096;
static_assert((QueueCapacity & (QueueCapacity - 1u)) == 0u, "QueueCapacity must be a power of two");

thread_local std::uint32_t tWorkerIndex = 0u;

void CpuRelax() noexcept {
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
    _mm_pause();
#endif
}

template <std::size_t Capacity>
class FixedJobRing final {
public:
    bool Empty() const noexcept { return count_ == 0u; }
    bool Full() const noexcept { return count_ == Capacity; }

    bool Push(const Job& job) noexcept {
        if (Full()) {
            return false;
        }
        slots_[tail_] = job;
        tail_ = (tail_ + 1u) & (Capacity - 1u);
        ++count_;
        return true;
    }

    bool Pop(Job& outJob) noexcept {
        if (Empty()) {
            return false;
        }
        outJob = slots_[head_];
        head_ = (head_ + 1u) & (Capacity - 1u);
        --count_;
        return true;
    }

private:
    std::array<Job, Capacity> slots_{};
    std::size_t head_ = 0u;
    std::size_t tail_ = 0u;
    std::size_t count_ = 0u;
};

void ExecuteJob(Job& job, std::uint32_t workerIndex) noexcept {
    struct CounterGuard {
        JobCounter* ctr;
        ~CounterGuard() noexcept {
            if (ctr) {
                ctr->remaining.fetch_sub(1u, std::memory_order_release);
            }
        }
    } guard{job.counter};

    if (job.entry) {
        try {
            job.entry(job.payload, workerIndex);
        } catch (...) {
        }
    }
}

} // namespace

struct JobSystem::Impl final {
    explicit Impl(std::uint32_t requestedWorkers) {
        const unsigned int hw = std::thread::hardware_concurrency();
        const std::uint32_t autoWorkers = hw > 1u ? static_cast<std::uint32_t>(hw - 1u) : 1u;
        const std::uint32_t count = requestedWorkers > 0u ? requestedWorkers : autoWorkers;

        workers.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t workerIndex = i + 1u;
            workers.emplace_back([this, workerIndex]() { WorkerLoop(workerIndex); });
        }
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wakeCv.notify_all();
        for (std::thread& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    bool PopNextLocked(Job& outJob, JobPriority maxPriority = JobPriority::Background) noexcept {
        if (frameQueue.Pop(outJob)) {
            frameQueued.fetch_sub(1u, std::memory_order_relaxed);
            return true;
        }
        if (maxPriority == JobPriority::Background && backgroundQueue.Pop(outJob)) {
            bgQueued.fetch_sub(1u, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    bool HasWork(JobPriority maxPriority) const noexcept {
        if (frameQueued.load(std::memory_order_acquire) > 0u) {
            return true;
        }
        return maxPriority == JobPriority::Background && bgQueued.load(std::memory_order_acquire) > 0u;
    }

    FixedJobRing<QueueCapacity>& QueueFor(JobPriority priority) noexcept {
        return priority == JobPriority::Frame ? frameQueue : backgroundQueue;
    }

    std::atomic<std::uint32_t>& CountFor(JobPriority priority) noexcept {
        return priority == JobPriority::Frame ? frameQueued : bgQueued;
    }

    void WorkerLoop(std::uint32_t workerIndex) {
        tWorkerIndex = workerIndex;
        for (;;) {
            Job job{};
            {
                std::unique_lock<std::mutex> lock(mutex);
                wakeCv.wait(lock, [this]() noexcept {
                    return stopping || !frameQueue.Empty() || !backgroundQueue.Empty();
                });

                if (!PopNextLocked(job)) {
                    if (stopping) {
                        break;
                    }
                    continue;
                }
            }

            ExecuteJob(job, workerIndex);
        }
        tWorkerIndex = 0u;
    }

    bool TryExecuteOne(std::uint32_t workerIndex, JobPriority maxPriority) {
        if (!HasWork(maxPriority)) {
            return false;
        }
        Job job{};
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!PopNextLocked(job, maxPriority)) {
                return false;
            }
        }
        ExecuteJob(job, workerIndex);
        return true;
    }

    std::mutex mutex;
    std::condition_variable wakeCv;
    FixedJobRing<QueueCapacity> frameQueue;
    FixedJobRing<QueueCapacity> backgroundQueue;
    std::atomic<std::uint32_t> frameQueued{0u};
    std::atomic<std::uint32_t> bgQueued{0u};
    bool stopping = false;
    std::vector<std::thread> workers;
};

JobSystem::JobSystem(std::uint32_t workerCount) : impl_(std::make_unique<Impl>(workerCount)) {}

JobSystem::~JobSystem() = default;

std::uint32_t JobSystem::WorkerCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->workers.size());
}

std::uint32_t JobSystem::TotalThreadCount() const noexcept {
    return WorkerCount() + 1u;
}

std::uint32_t JobSystem::CurrentWorkerIndex() noexcept {
    return tWorkerIndex;
}

void JobSystem::SubmitRaw(const Job& job, JobPriority priority) {
    if (!job.entry) {
        return;
    }

    if (job.counter) {
        job.counter->remaining.fetch_add(1u, std::memory_order_relaxed);
    }

    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->stopping && impl_->QueueFor(priority).Push(job)) {
            impl_->CountFor(priority).fetch_add(1u, std::memory_order_release);
            queued = true;
        }
    }

    if (queued) {
        impl_->wakeCv.notify_one();
    } else {
        // Queue full or shutting down: execute inline to avoid deadlock and heap allocations.
        Job localCopy = job;
        ExecuteJob(localCopy, tWorkerIndex);
    }
}

void JobSystem::SubmitBatchRaw(std::span<const Job> jobs, JobPriority priority) {
    if (jobs.empty()) {
        return;
    }

    // Increment counters for the entire batch before pushing so workers cannot observe remaining == 0 early.
    for (const Job& job : jobs) {
        if (job.entry && job.counter) {
            job.counter->remaining.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    std::size_t pushedCount = 0u;
    std::size_t firstOverflow = jobs.size();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto& queue = impl_->QueueFor(priority);
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            if (!jobs[i].entry) {
                continue;
            }
            if (!impl_->stopping && queue.Push(jobs[i])) {
                ++pushedCount;
            } else {
                firstOverflow = i;
                break;
            }
        }
        if (pushedCount > 0u) {
            impl_->CountFor(priority).fetch_add(static_cast<std::uint32_t>(pushedCount), std::memory_order_release);
        }
    }

    const std::size_t notifyCount = std::min<std::size_t>(pushedCount, impl_->workers.size());
    for (std::size_t i = 0; i < notifyCount; ++i) {
        impl_->wakeCv.notify_one();
    }

    for (std::size_t i = firstOverflow; i < jobs.size(); ++i) {
        if (jobs[i].entry) {
            Job localCopy = jobs[i];
            ExecuteJob(localCopy, tWorkerIndex);
        }
    }
}

void JobSystem::Wait(JobCounter& counter, JobPriority maxPriority) {
    const std::uint32_t workerIndex = tWorkerIndex;
    std::uint32_t emptySpins = 0u;
    while (counter.remaining.load(std::memory_order_acquire) > 0u) {
        if (impl_->TryExecuteOne(workerIndex, maxPriority)) {
            emptySpins = 0u;
            continue;
        }
        if (emptySpins < 32u) {
            CpuRelax();
            ++emptySpins;
        } else {
            std::this_thread::yield();
        }
    }
}

bool JobSystem::TryHelpOne(JobPriority maxPriority) {
    return impl_->TryExecuteOne(tWorkerIndex, maxPriority);
}

} // namespace gck
