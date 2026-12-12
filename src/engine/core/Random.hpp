#pragma once

#include "Export.hpp"

#include <algorithm>
#include <cstdint>

namespace gck {

// Fast, zero-allocation deterministic PRNG (Xoshiro256** seeded via SplitMix64).
class Random final {
public:
    static constexpr std::uint64_t DefaultSeed = 0x5EED123456789ABCu;

    constexpr explicit Random(std::uint64_t seed = DefaultSeed) noexcept {
        Seed(seed);
    }

    constexpr void Seed(std::uint64_t seed) noexcept {
        std::uint64_t z = seed;
        for (std::uint64_t& word : state_) {
            z += 0x9E3779B97F4A7C15ull;
            std::uint64_t x = z;
            x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
            word = x ^ (x >> 31u);
        }
        if ((state_[0] | state_[1] | state_[2] | state_[3]) == 0u) {
            state_[0] = 0x9E3779B97F4A7C15ull;
        }
    }

    [[nodiscard]] constexpr std::uint64_t NextU64() noexcept {
        const std::uint64_t result = Rotl(state_[1] * 5u, 7u) * 9u;
        const std::uint64_t t = state_[1] << 17u;
        state_[2] ^= state_[0];
        state_[3] ^= state_[1];
        state_[1] ^= state_[2];
        state_[0] ^= state_[3];
        state_[2] ^= t;
        state_[3] = Rotl(state_[3], 45u);
        return result;
    }

    [[nodiscard]] constexpr std::uint32_t NextU32() noexcept {
        return static_cast<std::uint32_t>(NextU64() >> 32u);
    }

    // Uniform float in [0, 1).
    [[nodiscard]] constexpr float NextFloat01() noexcept {
        return static_cast<float>(NextU64() >> 40u) * (1.0f / 16777216.0f);
    }

    // Uniform float in [-1, 1).
    [[nodiscard]] constexpr float NextSigned01() noexcept {
        return NextFloat01() * 2.0f - 1.0f;
    }

    [[nodiscard]] constexpr float RangeFloat(float a, float b) noexcept {
        const float lo = std::min(a, b);
        const float hi = std::max(a, b);
        return lo + (hi - lo) * NextFloat01();
    }

    [[nodiscard]] constexpr std::int32_t RangeInt(std::int32_t minInclusive, std::int32_t maxInclusive) noexcept {
        const std::int32_t lo = std::min(minInclusive, maxInclusive);
        const std::int32_t hi = std::max(minInclusive, maxInclusive);
        const std::uint64_t span = static_cast<std::uint64_t>(static_cast<std::int64_t>(hi) - static_cast<std::int64_t>(lo)) + 1u;
        return static_cast<std::int32_t>(static_cast<std::int64_t>(lo) + static_cast<std::int64_t>(NextU64() % span));
    }

private:
    static constexpr std::uint64_t Rotl(std::uint64_t x, unsigned int k) noexcept {
        return (x << k) | (x >> (64u - k));
    }

    std::uint64_t state_[4]{};
};

// Re-seeds the engine-wide deterministic PRNG and increments RandomSeedEpoch().
GCK_ENGINE_API void SetRandomSeed(std::uint64_t seed) noexcept;
[[nodiscard]] GCK_ENGINE_API std::uint64_t CurrentRandomSeed() noexcept;
[[nodiscard]] GCK_ENGINE_API std::uint64_t RandomSeedEpoch() noexcept;
[[nodiscard]] GCK_ENGINE_API Random& GlobalRandom() noexcept;

} // namespace gck
