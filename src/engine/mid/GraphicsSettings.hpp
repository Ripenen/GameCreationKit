#pragma once

#include "Export.hpp"
#include "mid/Illumination.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace gck {

enum class GraphicsPreset : std::uint8_t {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
    Custom = 4,
};

enum class MsaaMode : std::uint8_t {
    Off = 1,
    X2 = 2,
    X4 = 4,
    X8 = 8,
};

enum class ShadowQuality : std::uint8_t {
    Off = 0,
    Low = 1,
    Medium = 2,
    High = 3,
};

enum class LodQuality : std::uint8_t {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
};

[[nodiscard]] constexpr float LodQualityBias(LodQuality quality) noexcept {
    switch (quality) {
    case LodQuality::Low: return 0.60f;
    case LodQuality::Medium: return 0.85f;
    case LodQuality::Ultra: return 1.45f;
    case LodQuality::High:
    default: return 1.00f;
    }
}

[[nodiscard]] constexpr std::uint8_t MsaaSampleCount(MsaaMode mode) noexcept {
    switch (mode) {
    case MsaaMode::Off: return 1;
    case MsaaMode::X2: return 2;
    case MsaaMode::X8: return 8;
    case MsaaMode::X4:
    default: return 4;
    }
}

[[nodiscard]] constexpr MsaaMode MsaaModeFromSamples(std::uint8_t samples) noexcept {
    if (samples <= 1) {
        return MsaaMode::Off;
    }
    if (samples <= 2) {
        return MsaaMode::X2;
    }
    if (samples <= 4) {
        return MsaaMode::X4;
    }
    return MsaaMode::X8;
}

[[nodiscard]] constexpr std::array<std::uint32_t, 4> ShadowCascadeResolutions(ShadowQuality quality) noexcept {
    // [0..2] = CSM cascades (near/mid/far), [3] = cached Far Shadow Map beyond CSM range.
    switch (quality) {
    case ShadowQuality::Off: return {0u, 0u, 0u, 0u};
    case ShadowQuality::Low: return {1024u, 512u, 256u, 512u};
    case ShadowQuality::Medium: return {2048u, 1024u, 512u, 1024u};
    case ShadowQuality::High: return {4096u, 2048u, 1024u, 2048u};
    default: return {2048u, 1024u, 512u, 1024u};
    }
}

[[nodiscard]] constexpr std::uint32_t ShadowMapResolution(ShadowQuality quality) noexcept {
    return ShadowCascadeResolutions(quality)[0];
}

struct GraphicsSettings {
    GraphicsPreset preset = GraphicsPreset::High;
    std::uint32_t resolutionWidth = 1920;
    std::uint32_t resolutionHeight = 1080;
    float renderScale = 1.0f;
    MsaaMode msaa = MsaaMode::X4;
    PostAaMode postAa = PostAaMode::Smaa;
    ShadowQuality shadows = ShadowQuality::Medium;
    LodQuality lodQuality = LodQuality::High;
    bool ssaoEnabled = true;
    bool bloomEnabled = true;
    float masterVolume = 1.0f;
    bool audioMuted = false;

    [[nodiscard]] GCK_ENGINE_API static GraphicsSettings FromPreset(GraphicsPreset preset,
        const GraphicsSettings& base) noexcept;
    [[nodiscard]] static GraphicsSettings FromPreset(GraphicsPreset preset) noexcept {
        return FromPreset(preset, GraphicsSettings{});
    }
};

[[nodiscard]] GCK_ENGINE_API GraphicsPreset DetectGraphicsPreset(const GraphicsSettings& settings) noexcept;
[[nodiscard]] GCK_ENGINE_API std::filesystem::path DefaultSettingsPath();
GCK_ENGINE_API bool LoadGraphicsSettings(GraphicsSettings& settings, const std::filesystem::path& path = {});
GCK_ENGINE_API bool SaveGraphicsSettings(const GraphicsSettings& settings, const std::filesystem::path& path = {});

[[nodiscard]] GCK_ENGINE_API const char* GraphicsPresetToString(GraphicsPreset preset) noexcept;
[[nodiscard]] GCK_ENGINE_API const char* MsaaModeToString(MsaaMode mode) noexcept;
[[nodiscard]] GCK_ENGINE_API const char* PostAaModeToString(PostAaMode mode) noexcept;
[[nodiscard]] GCK_ENGINE_API const char* ShadowQualityToString(ShadowQuality quality) noexcept;
[[nodiscard]] GCK_ENGINE_API const char* LodQualityToString(LodQuality quality) noexcept;
[[nodiscard]] GCK_ENGINE_API bool TryParseGraphicsPreset(std::string_view text, GraphicsPreset& out) noexcept;
[[nodiscard]] GCK_ENGINE_API bool TryParseMsaaMode(std::string_view text, MsaaMode& out) noexcept;
[[nodiscard]] GCK_ENGINE_API bool TryParsePostAaMode(std::string_view text, PostAaMode& out) noexcept;
[[nodiscard]] GCK_ENGINE_API bool TryParseShadowQuality(std::string_view text, ShadowQuality& out) noexcept;
[[nodiscard]] GCK_ENGINE_API bool TryParseLodQuality(std::string_view text, LodQuality& out) noexcept;

} // namespace gck
