#pragma once

#ifdef GCK_ENABLE_MCP

#include "core/Input.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/mcp/McpSimulationControl.hpp"
#include "mid/mcp/McpToolRegistry.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace gck::detail_mcp {

inline std::string ToLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch));
    }
    return out;
}

inline std::optional<Key> ParseKeyName(std::string_view key) noexcept {
    if (key.empty() || key.size() > 16) {
        return std::nullopt;
    }
    if (key == " ") {
        return Key::Space;
    }

    std::array<char, 16> upper{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(key[i]);
        upper[i] = (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : static_cast<char>(ch);
    }
    const std::string_view name(upper.data(), key.size());

    if (name.size() == 1) {
        const char ch = name[0];
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<Key>(static_cast<std::uint8_t>(Key::A) + (ch - 'A'));
        }
        if (ch >= '0' && ch <= '9') {
            return static_cast<Key>(static_cast<std::uint8_t>(Key::Digit0) + (ch - '0'));
        }
        return std::nullopt;
    }

    if (name[0] == 'F' && name.size() >= 2 && name.size() <= 3) {
        int num = 0;
        bool digits = true;
        for (std::size_t i = 1; i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') {
                digits = false;
                break;
            }
            num = num * 10 + (name[i] - '0');
        }
        if (digits && num >= 1 && num <= 12) {
            return static_cast<Key>(static_cast<std::uint8_t>(Key::F1) + (num - 1));
        }
    }

    if (name == "ESCAPE" || name == "ESC") return Key::Escape;
    if (name == "ENTER" || name == "RETURN") return Key::Enter;
    if (name == "SPACE") return Key::Space;
    if (name == "TAB") return Key::Tab;
    if (name == "BACKSPACE") return Key::Backspace;
    if (name == "DELETE" || name == "DEL") return Key::Delete;
    if (name == "UP" || name == "ARROWUP") return Key::Up;
    if (name == "DOWN" || name == "ARROWDOWN") return Key::Down;
    if (name == "LEFT" || name == "ARROWLEFT") return Key::Left;
    if (name == "RIGHT" || name == "ARROWRIGHT") return Key::Right;
    if (name == "SHIFT") return Key::Shift;
    if (name == "CTRL" || name == "CONTROL") return Key::Control;
    if (name == "ALT") return Key::Alt;
    if (name == "HOME") return Key::Home;
    if (name == "END") return Key::End;
    if (name == "PAGEUP") return Key::PageUp;
    if (name == "PAGEDOWN") return Key::PageDown;
    return std::nullopt;
}

inline const char* DebugViewToStr(DebugViewMode d) noexcept {
    switch (d) {
    case DebugViewMode::ShadowMask:     return "shadow_mask";
    case DebugViewMode::Ssao:           return "ssao";
    case DebugViewMode::Normals:        return "normals";
    case DebugViewMode::Depth:          return "depth";
    case DebugViewMode::Albedo:         return "albedo";
    case DebugViewMode::Roughness:      return "roughness";
    case DebugViewMode::LightingOnly:   return "lighting_only";
    case DebugViewMode::ShadowCascades: return "shadow_cascades";
    case DebugViewMode::Overdraw:       return "overdraw";
    case DebugViewMode::Lod:            return "lod";
    case DebugViewMode::Collision:      return "collision";
    case DebugViewMode::BoundingBoxes:  return "bounding_boxes";
    case DebugViewMode::Skeleton:       return "skeleton";
    case DebugViewMode::ObjectId:       return "object_id";
    case DebugViewMode::Final:
    default:                            return "final";
    }
}

inline std::optional<DebugViewMode> ParseDebugView(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "final") return DebugViewMode::Final;
    if (l == "shadow_mask" || l == "shadow") return DebugViewMode::ShadowMask;
    if (l == "ssao") return DebugViewMode::Ssao;
    if (l == "normals" || l == "normal") return DebugViewMode::Normals;
    if (l == "depth") return DebugViewMode::Depth;
    if (l == "albedo") return DebugViewMode::Albedo;
    if (l == "roughness") return DebugViewMode::Roughness;
    if (l == "lighting_only" || l == "lighting") return DebugViewMode::LightingOnly;
    if (l == "shadow_cascades" || l == "cascades") return DebugViewMode::ShadowCascades;
    if (l == "overdraw") return DebugViewMode::Overdraw;
    if (l == "lod") return DebugViewMode::Lod;
    if (l == "collision" || l == "colliders") return DebugViewMode::Collision;
    if (l == "bounding_boxes" || l == "bounds" || l == "aabb") return DebugViewMode::BoundingBoxes;
    if (l == "skeleton" || l == "bones") return DebugViewMode::Skeleton;
    if (l == "object_id" || l == "id") return DebugViewMode::ObjectId;
    return std::nullopt;
}

inline nlohmann::json DebugViewNamesJson(bool includeWireframe) {
    nlohmann::json arr = nlohmann::json::array({
        "final", "shadow_mask", "ssao", "normals", "depth",
        "albedo", "roughness", "lighting_only", "shadow_cascades",
        "overdraw", "lod", "collision", "bounding_boxes", "skeleton", "object_id",
    });
    if (includeWireframe) {
        arr.push_back("wireframe");
    }
    return arr;
}

inline float ParseFiniteFloat(const nlohmann::json& val, const char* errMsg) {
    if (!val.is_number()) {
        throw McpInvalidParamsError(errMsg);
    }
    const float f = val.get<float>();
    if (!std::isfinite(f)) {
        throw McpInvalidParamsError(errMsg);
    }
    return f;
}

inline double ParseFiniteDouble(const nlohmann::json& val, const char* errMsg) {
    if (!val.is_number()) {
        throw McpInvalidParamsError(errMsg);
    }
    const double d = val.get<double>();
    if (!std::isfinite(d)) {
        throw McpInvalidParamsError(errMsg);
    }
    return d;
}

inline float ParseFixedDt(const nlohmann::json& val, const char* typeErrMsg) {
    const float dt = ParseFiniteFloat(val, typeErrMsg);
    if (dt <= 0.0f || dt > 0.25f) {
        throw McpInvalidParamsError("'fixed_dt' must be in (0, 0.25]");
    }
    return dt;
}

inline nlohmann::json SimulationSnapshotToJson(const McpSimulationSnapshot& s) {
    nlohmann::json fixedDtJson = nullptr;
    if (s.fixedDt) {
        fixedDtJson = *s.fixedDt;
    }
    return {
        {"paused", s.paused},
        {"simFrame", s.simFrame},
        {"renderedFrame", s.renderedFrame},
        {"simTimeSeconds", s.simTimeSeconds},
        {"timeScale", s.timeScale},
        {"fixedDt", std::move(fixedDtJson)},
        {"randomSeed", s.randomSeed},
    };
}

inline std::int64_t ParseIntInRange(const nlohmann::json& val, std::int64_t minVal, std::int64_t maxVal,
    const char* typeErrMsg, const char* rangeErrMsg) {
    if (!val.is_number_integer()) {
        throw McpInvalidParamsError(typeErrMsg);
    }
    const auto v = val.get<std::int64_t>();
    if (v < minVal || v > maxVal) {
        throw McpInvalidParamsError(rangeErrMsg);
    }
    return v;
}

inline bool ParseBool(const nlohmann::json& val, const char* errMsg) {
    if (!val.is_boolean()) {
        throw McpInvalidParamsError(errMsg);
    }
    return val.get<bool>();
}

inline const std::string& ParseString(const nlohmann::json& val, const char* errMsg) {
    if (!val.is_string()) {
        throw McpInvalidParamsError(errMsg);
    }
    return val.get_ref<const std::string&>();
}

inline nlohmann::json JsonRpcError(const nlohmann::json& id, int code, std::string_view message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
