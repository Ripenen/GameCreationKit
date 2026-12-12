#pragma once

#include "Export.hpp"

#include <cstdint>

namespace gck {

// Engine-wide deterministic simulation clock shared with visual effects (film grain, temporal shadows).
// Driven on the main thread by RunEngine(); falls back cleanly when inactive.
GCK_ENGINE_API void SetSimulationClockActive(bool active) noexcept;
GCK_ENGINE_API void AdvanceSimulationClock(float simDt) noexcept;
GCK_ENGINE_API void ResetSimulationVisualClock() noexcept;

[[nodiscard]] GCK_ENGINE_API bool IsSimulationClockActive() noexcept;
[[nodiscard]] GCK_ENGINE_API double SimulationElapsedSeconds() noexcept;
[[nodiscard]] GCK_ENGINE_API std::uint64_t SimulationFrameCounter() noexcept;
[[nodiscard]] GCK_ENGINE_API std::uint64_t SimulationVisualResetEpoch() noexcept;

} // namespace gck
