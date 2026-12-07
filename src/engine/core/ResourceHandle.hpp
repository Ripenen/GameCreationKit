#pragma once

#include <cstdint>

namespace gck {

// Lightweight generational handles for O(1) GPU resource lookup without string hashing on the hot path.
struct MeshHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return index != Invalid; }
    constexpr bool operator==(const MeshHandle&) const noexcept = default;
};

struct TextureHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t slot = Invalid;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return slot != Invalid; }
    constexpr bool operator==(const TextureHandle&) const noexcept = default;
};

struct AudioClipHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return index != Invalid; }
    constexpr bool operator==(const AudioClipHandle&) const noexcept = default;
};

struct AudioVoiceHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return index != Invalid; }
    constexpr bool operator==(const AudioVoiceHandle&) const noexcept = default;
};

} // namespace gck
