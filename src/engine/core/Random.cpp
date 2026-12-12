#include "core/Random.hpp"

#include <atomic>

namespace gck {
namespace {

std::atomic<std::uint64_t> gCurrentSeed{Random::DefaultSeed};
std::atomic<std::uint64_t> gSeedEpoch{0};
Random gGlobalRandom{Random::DefaultSeed};

} // namespace

void SetRandomSeed(std::uint64_t seed) noexcept {
    gCurrentSeed.store(seed, std::memory_order_release);
    gGlobalRandom.Seed(seed);
    gSeedEpoch.fetch_add(1u, std::memory_order_acq_rel);
}

std::uint64_t CurrentRandomSeed() noexcept {
    return gCurrentSeed.load(std::memory_order_acquire);
}

std::uint64_t RandomSeedEpoch() noexcept {
    return gSeedEpoch.load(std::memory_order_acquire);
}

Random& GlobalRandom() noexcept {
    return gGlobalRandom;
}

} // namespace gck
