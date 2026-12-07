#include "mid/GraphicsSettings.hpp"

#include <Windows.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>

namespace gck {
namespace {

std::string_view Trim(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool ParseBool(std::string_view value, bool& out) noexcept {
    if (EqualsIgnoreCase(value, "1") || EqualsIgnoreCase(value, "true") || EqualsIgnoreCase(value, "yes") ||
        EqualsIgnoreCase(value, "on")) {
        out = true;
        return true;
    }
    if (EqualsIgnoreCase(value, "0") || EqualsIgnoreCase(value, "false") || EqualsIgnoreCase(value, "no") ||
        EqualsIgnoreCase(value, "off")) {
        out = false;
        return true;
    }
    return false;
}

bool ParseUint(std::string_view value, std::uint32_t& out) noexcept {
    std::uint32_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (ec == std::errc{} && ptr == value.data() + value.size()) {
        out = parsed;
        return true;
    }
    return false;
}

bool ParseFloat(std::string_view value, float& out) noexcept {
    float parsed = 0.0f;
    const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (ec == std::errc{} && ptr == value.data() + value.size()) {
        out = parsed;
        return true;
    }
    return false;
}

const char* PresetName(GraphicsPreset preset) noexcept {
    switch (preset) {
    case GraphicsPreset::Low: return "low";
    case GraphicsPreset::Medium: return "medium";
    case GraphicsPreset::High: return "high";
    case GraphicsPreset::Ultra: return "ultra";
    case GraphicsPreset::Custom:
    default: return "custom";
    }
}

const char* MsaaName(MsaaMode mode) noexcept {
    switch (mode) {
    case MsaaMode::Off: return "off";
    case MsaaMode::X2: return "2x";
    case MsaaMode::X8: return "8x";
    case MsaaMode::X4:
    default: return "4x";
    }
}

const char* PostAaName(PostAaMode mode) noexcept {
    switch (mode) {
    case PostAaMode::Off: return "off";
    case PostAaMode::Fxaa: return "fxaa";
    case PostAaMode::FxaaHigh: return "fxaa_high";
    case PostAaMode::Smaa:
    default: return "smaa";
    }
}

const char* ShadowQualityName(ShadowQuality quality) noexcept {
    switch (quality) {
    case ShadowQuality::Off: return "off";
    case ShadowQuality::Low: return "low";
    case ShadowQuality::Medium: return "medium";
    case ShadowQuality::High: return "high";
    default: return "medium";
    }
}

const char* LodQualityName(LodQuality quality) noexcept {
    switch (quality) {
    case LodQuality::Low: return "low";
    case LodQuality::Medium: return "medium";
    case LodQuality::Ultra: return "ultra";
    case LodQuality::High:
    default: return "high";
    }
}

} // namespace

GraphicsSettings GraphicsSettings::FromPreset(GraphicsPreset preset, const GraphicsSettings& base) noexcept {
    GraphicsSettings out = base;
    out.preset = preset;
    switch (preset) {
    case GraphicsPreset::Low:
        out.msaa = MsaaMode::Off;
        out.postAa = PostAaMode::Fxaa;
        out.shadows = ShadowQuality::Low;
        out.lodQuality = LodQuality::Low;
        out.ssaoEnabled = false;
        out.bloomEnabled = false;
        break;
    case GraphicsPreset::Medium:
        out.msaa = MsaaMode::X2;
        out.postAa = PostAaMode::FxaaHigh;
        out.shadows = ShadowQuality::Medium;
        out.lodQuality = LodQuality::Medium;
        out.ssaoEnabled = true;
        out.bloomEnabled = true;
        break;
    case GraphicsPreset::High:
        out.msaa = MsaaMode::X4;
        out.postAa = PostAaMode::Smaa;
        out.shadows = ShadowQuality::Medium;
        out.lodQuality = LodQuality::High;
        out.ssaoEnabled = true;
        out.bloomEnabled = true;
        break;
    case GraphicsPreset::Ultra:
        out.msaa = MsaaMode::X4;
        out.postAa = PostAaMode::Smaa;
        out.shadows = ShadowQuality::High;
        out.lodQuality = LodQuality::Ultra;
        out.ssaoEnabled = true;
        out.bloomEnabled = true;
        break;
    case GraphicsPreset::Custom:
    default:
        break;
    }
    return out;
}

GraphicsPreset DetectGraphicsPreset(const GraphicsSettings& settings) noexcept {
    constexpr GraphicsPreset kCandidates[] = {
        GraphicsPreset::Low,
        GraphicsPreset::Medium,
        GraphicsPreset::High,
        GraphicsPreset::Ultra,
    };
    for (const GraphicsPreset p : kCandidates) {
        const GraphicsSettings ref = GraphicsSettings::FromPreset(p, settings);
        if (settings.msaa == ref.msaa && settings.postAa == ref.postAa && settings.shadows == ref.shadows &&
            settings.lodQuality == ref.lodQuality && settings.ssaoEnabled == ref.ssaoEnabled &&
            settings.bloomEnabled == ref.bloomEnabled) {
            return p;
        }
    }
    return GraphicsPreset::Custom;
}

std::filesystem::path DefaultSettingsPath() {
    wchar_t modulePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(modulePath).parent_path() / "settings.ini";
    }
    return std::filesystem::current_path() / "settings.ini";
}

bool LoadGraphicsSettings(GraphicsSettings& settings, const std::filesystem::path& path) {
    const std::filesystem::path resolvedPath = path.empty() ? DefaultSettingsPath() : path;
    std::ifstream in(resolvedPath);
    if (!in.is_open()) {
        return false;
    }

    std::string line;
    bool sawAny = false;
    while (std::getline(in, line)) {
        const std::string_view view = Trim(line);
        if (view.empty() || view.front() == '#' || view.front() == ';' || view.front() == '[') {
            continue;
        }
        const std::size_t eq = view.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view key = Trim(view.substr(0, eq));
        const std::string_view val = Trim(view.substr(eq + 1));
        if (key.empty() || val.empty()) {
            continue;
        }

        if (EqualsIgnoreCase(key, "preset")) {
            if (EqualsIgnoreCase(val, "low")) settings.preset = GraphicsPreset::Low;
            else if (EqualsIgnoreCase(val, "medium")) settings.preset = GraphicsPreset::Medium;
            else if (EqualsIgnoreCase(val, "high")) settings.preset = GraphicsPreset::High;
            else if (EqualsIgnoreCase(val, "ultra")) settings.preset = GraphicsPreset::Ultra;
            else settings.preset = GraphicsPreset::Custom;
            sawAny = true;
        } else if (EqualsIgnoreCase(key, "resolution_width")) {
            std::uint32_t w = 0;
            if (ParseUint(val, w)) {
                settings.resolutionWidth = std::clamp(w, 640u, 7680u);
                sawAny = true;
            }
        } else if (EqualsIgnoreCase(key, "resolution_height")) {
            std::uint32_t h = 0;
            if (ParseUint(val, h)) {
                settings.resolutionHeight = std::clamp(h, 360u, 4320u);
                sawAny = true;
            }
        } else if (EqualsIgnoreCase(key, "render_scale")) {
            float scale = 1.0f;
            if (ParseFloat(val, scale)) {
                settings.renderScale = std::clamp(scale, 0.5f, 2.0f);
                sawAny = true;
            }
        } else if (EqualsIgnoreCase(key, "msaa")) {
            if (EqualsIgnoreCase(val, "off") || EqualsIgnoreCase(val, "1") || EqualsIgnoreCase(val, "1x")) {
                settings.msaa = MsaaMode::Off;
            } else if (EqualsIgnoreCase(val, "2") || EqualsIgnoreCase(val, "2x")) {
                settings.msaa = MsaaMode::X2;
            } else if (EqualsIgnoreCase(val, "4") || EqualsIgnoreCase(val, "4x")) {
                settings.msaa = MsaaMode::X4;
            } else if (EqualsIgnoreCase(val, "8") || EqualsIgnoreCase(val, "8x")) {
                settings.msaa = MsaaMode::X8;
            }
            sawAny = true;
        } else if (EqualsIgnoreCase(key, "post_aa")) {
            if (EqualsIgnoreCase(val, "off")) settings.postAa = PostAaMode::Off;
            else if (EqualsIgnoreCase(val, "fxaa")) settings.postAa = PostAaMode::Fxaa;
            else if (EqualsIgnoreCase(val, "fxaa_high") || EqualsIgnoreCase(val, "fxaa+")) settings.postAa = PostAaMode::FxaaHigh;
            else if (EqualsIgnoreCase(val, "smaa")) settings.postAa = PostAaMode::Smaa;
            sawAny = true;
        } else if (EqualsIgnoreCase(key, "shadows")) {
            if (EqualsIgnoreCase(val, "off") || EqualsIgnoreCase(val, "0")) settings.shadows = ShadowQuality::Off;
            else if (EqualsIgnoreCase(val, "low") || EqualsIgnoreCase(val, "512")) settings.shadows = ShadowQuality::Low;
            else if (EqualsIgnoreCase(val, "medium") || EqualsIgnoreCase(val, "1024")) settings.shadows = ShadowQuality::Medium;
            else if (EqualsIgnoreCase(val, "high") || EqualsIgnoreCase(val, "2048") || EqualsIgnoreCase(val, "4096")) settings.shadows = ShadowQuality::High;
            sawAny = true;
        } else if (EqualsIgnoreCase(key, "lod_quality")) {
            if (EqualsIgnoreCase(val, "low")) settings.lodQuality = LodQuality::Low;
            else if (EqualsIgnoreCase(val, "medium")) settings.lodQuality = LodQuality::Medium;
            else if (EqualsIgnoreCase(val, "high")) settings.lodQuality = LodQuality::High;
            else if (EqualsIgnoreCase(val, "ultra")) settings.lodQuality = LodQuality::Ultra;
            sawAny = true;
        } else if (EqualsIgnoreCase(key, "ssao")) {
            sawAny |= ParseBool(val, settings.ssaoEnabled);
        } else if (EqualsIgnoreCase(key, "bloom")) {
            sawAny |= ParseBool(val, settings.bloomEnabled);
        } else if (EqualsIgnoreCase(key, "cel_shading")) {
            sawAny |= ParseBool(val, settings.celEnabled);
        } else if (EqualsIgnoreCase(key, "outline")) {
            sawAny |= ParseBool(val, settings.outlineEnabled);
        } else if (EqualsIgnoreCase(key, "hatching")) {
            sawAny |= ParseBool(val, settings.hatchingEnabled);
        } else if (EqualsIgnoreCase(key, "master_volume")) {
            float vol = 1.0f;
            if (ParseFloat(val, vol)) {
                settings.masterVolume = std::clamp(vol, 0.0f, 1.0f);
                sawAny = true;
            }
        } else if (EqualsIgnoreCase(key, "audio_muted")) {
            sawAny |= ParseBool(val, settings.audioMuted);
        }
    }

    if (sawAny) {
        settings.preset = DetectGraphicsPreset(settings);
    }
    return sawAny;
}

bool SaveGraphicsSettings(const GraphicsSettings& settings, const std::filesystem::path& path) {
    const std::filesystem::path resolvedPath = path.empty() ? DefaultSettingsPath() : path;
    std::ofstream out(resolvedPath, std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    char floatBuf[32]{};
    const GraphicsPreset effectivePreset = DetectGraphicsPreset(settings);

    out << "[Display]\n";
    out << "resolution_width=" << settings.resolutionWidth << "\n";
    out << "resolution_height=" << settings.resolutionHeight << "\n";
    std::snprintf(floatBuf, sizeof(floatBuf), "%.2f", static_cast<double>(settings.renderScale));
    out << "render_scale=" << floatBuf << "\n\n";

    out << "[Graphics]\n";
    out << "preset=" << PresetName(effectivePreset) << "\n";
    out << "msaa=" << MsaaName(settings.msaa) << "\n";
    out << "post_aa=" << PostAaName(settings.postAa) << "\n";
    out << "shadows=" << ShadowQualityName(settings.shadows) << "\n";
    out << "lod_quality=" << LodQualityName(settings.lodQuality) << "\n";
    out << "ssao=" << (settings.ssaoEnabled ? 1 : 0) << "\n";
    out << "bloom=" << (settings.bloomEnabled ? 1 : 0) << "\n\n";

    out << "[Style]\n";
    out << "cel_shading=" << (settings.celEnabled ? 1 : 0) << "\n";
    out << "outline=" << (settings.outlineEnabled ? 1 : 0) << "\n";
    out << "hatching=" << (settings.hatchingEnabled ? 1 : 0) << "\n\n";

    out << "[Audio]\n";
    std::snprintf(floatBuf, sizeof(floatBuf), "%.2f", static_cast<double>(std::clamp(settings.masterVolume, 0.0f, 1.0f)));
    out << "master_volume=" << floatBuf << "\n";
    out << "audio_muted=" << (settings.audioMuted ? 1 : 0) << "\n";

    return out.good();
}

} // namespace gck
