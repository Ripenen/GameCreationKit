#pragma once

#include "Export.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <span>
#include <type_traits>

namespace gck {

enum class JobPriority : std::uint8_t {
    Frame = 0,      // High-priority per-frame work (physics, culling, particles).
    Background = 1, // Lower-priority background work (asset decoding, chunk generation).
};

// Cache-line-isolated atomic counter tracking in-flight jobs.
struct alignas(64) JobCounter final {
    std::atomic<std::uint32_t> remaining{0};
    std::byte cacheLinePad[64 - sizeof(std::atomic<std::uint32_t>)]{};

    bool IsComplete() const noexcept {
        return remaining.load(std::memory_order_acquire) == 0u;
    }
};

static_assert(sizeof(JobCounter) == 64, "JobCounter must occupy one full 64-byte cache line");

// Fixed-size 64-byte SBO job descriptor (zero heap allocations, ABI-safe across Engine.dll/Game.dll).
struct alignas(64) Job final {
    using EntryFn = void (*)(void* payload, std::uint32_t workerIndex);
    static constexpr std::size_t MaxPayloadBytes = 48;

    EntryFn entry = nullptr;
    JobCounter* counter = nullptr;
    alignas(16) std::byte payload[MaxPayloadBytes]{};
};

static_assert(sizeof(Job) == 64, "Job must fit exactly into one 64-byte cache line");

// Lightweight multi-threaded job system with fixed worker pool, Frame/Background priority queues,
// SBO zero-allocation job payloads, work-helping Wait(), and lock-free chunk-pulling ParallelFor().
class JobSystem final {
public:
    // workerCount == 0 chooses max(1, hardware_concurrency - 1).
    GCK_ENGINE_API explicit JobSystem(std::uint32_t workerCount = 0);
    GCK_ENGINE_API ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;
    JobSystem(JobSystem&&) = delete;
    JobSystem& operator=(JobSystem&&) = delete;

    GCK_ENGINE_API std::uint32_t WorkerCount() const noexcept;
    GCK_ENGINE_API std::uint32_t TotalThreadCount() const noexcept;

    // Returns 0 on the main/external thread, or 1..WorkerCount() on worker threads.
    GCK_ENGINE_API static std::uint32_t CurrentWorkerIndex() noexcept;

    GCK_ENGINE_API void SubmitRaw(const Job& job, JobPriority priority = JobPriority::Frame);
    GCK_ENGINE_API void SubmitBatchRaw(std::span<const Job> jobs, JobPriority priority = JobPriority::Frame);

    // Waits until counter reaches 0 while helping execute queued jobs on the calling thread.
    // maxPriority limits which priority queues can be helped (Frame only helps Frame; Background helps both).
    GCK_ENGINE_API void Wait(JobCounter& counter, JobPriority maxPriority = JobPriority::Frame);

    // Executes one queued job on the calling thread if available. Returns true if work was executed.
    GCK_ENGINE_API bool TryHelpOne(JobPriority maxPriority = JobPriority::Background);

    template <typename Fn>
    static Job MakeJob(Fn&& fn, JobCounter* counter = nullptr) noexcept {
        using Decayed = std::decay_t<Fn>;
        static_assert(std::is_trivially_copyable_v<Decayed> && std::is_trivially_destructible_v<Decayed>,
            "Job functor must be trivially copyable and destructible (zero heap allocations)");
        static_assert(sizeof(Decayed) <= Job::MaxPayloadBytes,
            "Job functor exceeds 48-byte inline payload; pass a pointer to a stack/arena context instead");
        static_assert(alignof(Decayed) <= 16, "Job functor alignment must not exceed 16 bytes");
        static_assert(std::is_invocable_v<Decayed&, std::uint32_t> || std::is_invocable_v<Decayed&>,
            "Job functor must be callable as fn() or fn(std::uint32_t workerIndex)");

        Job job{};
        job.counter = counter;
        job.entry = [](void* rawPayload, std::uint32_t workerIndex) {
            std::array<std::byte, sizeof(Decayed)> rawBytes{};
            std::memcpy(rawBytes.data(), rawPayload, sizeof(Decayed));
            Decayed callable = std::bit_cast<Decayed>(rawBytes);
            if constexpr (std::is_invocable_v<Decayed&, std::uint32_t>) {
                callable(workerIndex);
            } else {
                (void)workerIndex;
                callable();
            }
        };
        const Decayed copy = std::forward<Fn>(fn);
        std::memcpy(job.payload, &copy, sizeof(Decayed));
        return job;
    }

    template <typename Fn>
    void Submit(Fn&& fn, JobCounter* counter = nullptr, JobPriority priority = JobPriority::Frame) {
        SubmitRaw(MakeJob(std::forward<Fn>(fn), counter), priority);
    }

    // Splits [0, count) into dynamic chunks of batchSize and runs fn(begin, end, workerIndex)
    // across all workers + the calling thread with zero heap allocations.
    template <typename Fn>
    void ParallelFor(std::uint32_t count, std::uint32_t batchSize, Fn&& fn,
        JobPriority priority = JobPriority::Frame) {
        if (count == 0u) {
            return;
        }

        const std::uint32_t totalThreads = TotalThreadCount();
        const std::uint32_t effectiveBatch = batchSize > 0u
            ? batchSize
            : std::max<std::uint32_t>(1u, (count + totalThreads * 2u - 1u) / (totalThreads * 2u));

        const std::uint32_t workerIdx = CurrentWorkerIndex();
        if (count <= effectiveBatch || totalThreads <= 1u) {
            InvokeRange(fn, 0u, count, workerIdx);
            return;
        }

        const std::uint32_t numBatches = (count + effectiveBatch - 1u) / effectiveBatch;
        const std::uint32_t helperCount = std::min<std::uint32_t>({
            numBatches - 1u,
            WorkerCount(),
            64u,
        });

        struct ParallelState {
            std::atomic<std::uint32_t> nextIndex{0u};
            std::uint32_t count = 0u;
            std::uint32_t batchSize = 1u;
            Fn* fnPtr = nullptr;
            std::mutex errorMutex;
            std::exception_ptr firstError;
        };

        ParallelState state{};
        state.count = count;
        state.batchSize = effectiveBatch;
        state.fnPtr = &fn;

        const auto runChunks = [](ParallelState* st, std::uint32_t activeWorker) noexcept {
            for (;;) {
                const std::uint32_t begin = st->nextIndex.fetch_add(st->batchSize, std::memory_order_relaxed);
                if (begin >= st->count) {
                    break;
                }
                const std::uint32_t end = std::min(begin + st->batchSize, st->count);
                try {
                    InvokeRange(*st->fnPtr, begin, end, activeWorker);
                } catch (...) {
                    std::lock_guard<std::mutex> lock(st->errorMutex);
                    if (!st->firstError) {
                        st->firstError = std::current_exception();
                    }
                    st->nextIndex.store(st->count, std::memory_order_relaxed);
                    break;
                }
            }
        };

        JobCounter counter{};
        struct WaitGuard {
            JobSystem& sys;
            JobCounter& ctr;
            JobPriority prio;
            ~WaitGuard() { sys.Wait(ctr, prio); }
        } waitGuard{*this, counter, priority};

        std::array<Job, 64> helperJobs{};
        ParallelState* statePtr = &state;
        for (std::uint32_t i = 0; i < helperCount; ++i) {
            helperJobs[i] = MakeJob([statePtr, runChunks](std::uint32_t w) { runChunks(statePtr, w); }, &counter);
        }
        SubmitBatchRaw(std::span<const Job>(helperJobs.data(), helperCount), priority);

        // Calling thread immediately participates in chunk execution; WaitGuard waits even on exception.
        runChunks(statePtr, workerIdx);
        Wait(counter, priority);
        if (state.firstError) {
            std::rethrow_exception(state.firstError);
        }
    }

private:
    template <typename Fn>
    static void InvokeRange(Fn& fn, std::uint32_t begin, std::uint32_t end, std::uint32_t workerIdx) {
        if constexpr (std::is_invocable_v<Fn&, std::uint32_t, std::uint32_t, std::uint32_t>) {
            fn(begin, end, workerIdx);
        } else {
            (void)workerIdx;
            fn(begin, end);
        }
    }

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gck
