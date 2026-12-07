#include "mid/GraphicsSettings.hpp"

#include "core/AssetPath.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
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
    if (ec == std::errc{} && ptr == value.data() + value.size() && std::isfinite(parsed)) {
        out = parsed;
        return true;
    }
    return false;
}

bool ParseKeyValueLine(std::string_view line, std::string_view& outKey, std::string_view& outVal) noexcept {
    const std::string_view view = Trim(line);
    if (view.empty() || view.front() == '#' || view.front() == ';' || view.front() == '[') {
        return false;
    }
    const std::size_t eq = view.find('=');
    if (eq == std::string_view::npos) {
        return false;
    }
    outKey = Trim(view.substr(0, eq));
    outVal = Trim(view.substr(eq + 1));
    return !outKey.empty() && !outVal.empty();
}

void WriteFixed2(std::ostream& out, float value) {
    char buf[32]{};
    const auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::fixed, 2);
    if (res.ec == std::errc{}) {
        out.write(buf, res.ptr - buf);
    } else {
        out << "1.00";
    }
}

} // namespace

const char* GraphicsPresetToString(GraphicsPreset preset) noexcept {
    switch (preset) {
    case GraphicsPreset::Low: return "low";
    case GraphicsPreset::Medium: return "medium";
    case GraphicsPreset::High: return "high";
    case GraphicsPreset::Ultra: return "ultra";
    case GraphicsPreset::Custom:
    default: return "custom";
    }
}

const char* MsaaModeToString(MsaaMode mode) noexcept {
    switch (mode) {
    case MsaaMode::Off: return "off";
    case MsaaMode::X2: return "2x";
    case MsaaMode::X8: return "8x";
    case MsaaMode::X4:
    default: return "4x";
    }
}

const char* PostAaModeToString(PostAaMode mode) noexcept {
    switch (mode) {
    case PostAaMode::Off: return "off";
    case PostAaMode::Fxaa: return "fxaa";
    case PostAaMode::FxaaHigh: return "fxaa_high";
    case PostAaMode::Smaa:
    default: return "smaa";
    }
}

const char* ShadowQualityToString(ShadowQuality quality) noexcept {
    switch (quality) {
    case ShadowQuality::Off: return "off";
    case ShadowQuality::Low: return "low";
    case ShadowQuality::Medium: return "medium";
    case ShadowQuality::High: return "high";
    default: return "medium";
    }
}

const char* LodQualityToString(LodQuality quality) noexcept {
    switch (quality) {
    case LodQuality::Low: return "low";
    case LodQuality::Medium: return "medium";
    case LodQuality::Ultra: return "ultra";
    case LodQuality::High:
    default: return "high";
    }
}

bool TryParseGraphicsPreset(std::string_view text, GraphicsPreset& out) noexcept {
    if (EqualsIgnoreCase(text, "low")) { out = GraphicsPreset::Low; return true; }
    if (EqualsIgnoreCase(text, "medium")) { out = GraphicsPreset::Medium; return true; }
    if (EqualsIgnoreCase(text, "high")) { out = GraphicsPreset::High; return true; }
    if (EqualsIgnoreCase(text, "ultra")) { out = GraphicsPreset::Ultra; return true; }
    if (EqualsIgnoreCase(text, "custom")) { out = GraphicsPreset::Custom; return true; }
    return false;
}

bool TryParseMsaaMode(std::string_view text, MsaaMode& out) noexcept {
    if (EqualsIgnoreCase(text, "off") || EqualsIgnoreCase(text, "1") || EqualsIgnoreCase(text, "1x")) {
        out = MsaaMode::Off;
        return true;
    }
    if (EqualsIgnoreCase(text, "2") || EqualsIgnoreCase(text, "2x")) {
        out = MsaaMode::X2;
        return true;
    }
    if (EqualsIgnoreCase(text, "4") || EqualsIgnoreCase(text, "4x")) {
        out = MsaaMode::X4;
        return true;
    }
    if (EqualsIgnoreCase(text, "8") || EqualsIgnoreCase(text, "8x")) {
        out = MsaaMode::X8;
        return true;
    }
    return false;
}

bool TryParsePostAaMode(std::string_view text, PostAaMode& out) noexcept {
    if (EqualsIgnoreCase(text, "off")) { out = PostAaMode::Off; return true; }
    if (EqualsIgnoreCase(text, "fxaa")) { out = PostAaMode::Fxaa; return true; }
    if (EqualsIgnoreCase(text, "fxaa_high") || EqualsIgnoreCase(text, "fxaa+")) {
        out = PostAaMode::FxaaHigh;
        return true;
    }
    if (EqualsIgnoreCase(text, "smaa")) { out = PostAaMode::Smaa; return true; }
    return false;
}

bool TryParseShadowQuality(std::string_view text, ShadowQuality& out) noexcept {
    if (EqualsIgnoreCase(text, "off") || EqualsIgnoreCase(text, "0")) { out = ShadowQuality::Off; return true; }
    if (EqualsIgnoreCase(text, "low") || EqualsIgnoreCase(text, "512")) { out = ShadowQuality::Low; return true; }
    if (EqualsIgnoreCase(text, "medium") || EqualsIgnoreCase(text, "1024")) { out = ShadowQuality::Medium; return true; }
    if (EqualsIgnoreCase(text, "high") || EqualsIgnoreCase(text, "2048") || EqualsIgnoreCase(text, "4096")) {
        out = ShadowQuality::High;
        return true;
    }
    return false;
}

bool TryParseLodQuality(std::string_view text, LodQuality& out) noexcept {
    if (EqualsIgnoreCase(text, "low")) { out = LodQuality::Low; return true; }
    if (EqualsIgnoreCase(text, "medium")) { out = LodQuality::Medium; return true; }
    if (EqualsIgnoreCase(text, "high")) { out = LodQuality::High; return true; }
    if (EqualsIgnoreCase(text, "ultra")) { out = LodQuality::Ultra; return true; }
    return false;
}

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
    const std::filesystem::path& exeDir = ExecutableDirectory();
    if (!exeDir.empty()) {
        return exeDir / "settings.ini";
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

    // Pass 1: apply preset baseline first so subsequent explicit keys override it cleanly.
    while (std::getline(in, line)) {
        std::string_view key;
        std::string_view val;
        if (!ParseKeyValueLine(line, key, val)) {
            continue;
        }
        if (EqualsIgnoreCase(key, "preset")) {
            GraphicsPreset parsedPreset = GraphicsPreset::Custom;
            if (TryParseGraphicsPreset(val, parsedPreset)) {
                if (parsedPreset != GraphicsPreset::Custom) {
                    settings = GraphicsSettings::FromPreset(parsedPreset, settings);
                } else {
                    settings.preset = GraphicsPreset::Custom;
                }
                sawAny = true;
            }
        }
    }

    // Pass 2: apply explicit overrides.
    in.clear();
    in.seekg(0);
    while (std::getline(in, line)) {
        std::string_view key;
        std::string_view val;
        if (!ParseKeyValueLine(line, key, val)) {
            continue;
        }

        if (EqualsIgnoreCase(key, "resolution_width")) {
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
            sawAny |= TryParseMsaaMode(val, settings.msaa);
        } else if (EqualsIgnoreCase(key, "post_aa")) {
            sawAny |= TryParsePostAaMode(val, settings.postAa);
        } else if (EqualsIgnoreCase(key, "shadows")) {
            sawAny |= TryParseShadowQuality(val, settings.shadows);
        } else if (EqualsIgnoreCase(key, "lod_quality")) {
            sawAny |= TryParseLodQuality(val, settings.lodQuality);
        } else if (EqualsIgnoreCase(key, "ssao")) {
            sawAny |= ParseBool(val, settings.ssaoEnabled);
        } else if (EqualsIgnoreCase(key, "bloom")) {
            sawAny |= ParseBool(val, settings.bloomEnabled);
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

    const GraphicsPreset effectivePreset = DetectGraphicsPreset(settings);

    out << "[Display]\n";
    out << "resolution_width=" << settings.resolutionWidth << "\n";
    out << "resolution_height=" << settings.resolutionHeight << "\n";
    out << "render_scale=";
    WriteFixed2(out, settings.renderScale);
    out << "\n\n";

    out << "[Graphics]\n";
    out << "preset=" << GraphicsPresetToString(effectivePreset) << "\n";
    out << "msaa=" << MsaaModeToString(settings.msaa) << "\n";
    out << "post_aa=" << PostAaModeToString(settings.postAa) << "\n";
    out << "shadows=" << ShadowQualityToString(settings.shadows) << "\n";
    out << "lod_quality=" << LodQualityToString(settings.lodQuality) << "\n";
    out << "ssao=" << (settings.ssaoEnabled ? 1 : 0) << "\n";
    out << "bloom=" << (settings.bloomEnabled ? 1 : 0) << "\n\n";

    out << "[Audio]\n";
    out << "master_volume=";
    WriteFixed2(out, std::clamp(settings.masterVolume, 0.0f, 1.0f));
    out << "\n";
    out << "audio_muted=" << (settings.audioMuted ? 1 : 0) << "\n";

    return out.good();
}

} // namespace gck
