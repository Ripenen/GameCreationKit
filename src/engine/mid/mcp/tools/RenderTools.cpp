#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/GraphicsSettings.hpp"
#include "mid/McpDebug.hpp"
#include "mid/mcp/McpFrameCapture.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"
#include "mid/mcp/McpVideoRecorder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

McpToolResult HandleCaptureFrame(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    std::optional<CropRect> region;
    std::uint32_t scale = 1u;
    std::optional<std::string> debugViewName;

    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "region") {
            if (!argVal.is_object() || argVal.size() != 4 || !argVal.contains("x") || !argVal.contains("y") ||
                !argVal.contains("width") || !argVal.contains("height") ||
                !argVal["x"].is_number_integer() || !argVal["y"].is_number_integer() ||
                !argVal["width"].is_number_integer() || !argVal["height"].is_number_integer()) {
                throw McpInvalidParamsError("Invalid 'region' for capture_frame");
            }
            const auto rx = argVal["x"].get<std::int64_t>();
            const auto ry = argVal["y"].get<std::int64_t>();
            const auto rw = argVal["width"].get<std::int64_t>();
            const auto rh = argVal["height"].get<std::int64_t>();
            constexpr auto kMaxU32 = static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max());
            if (rx < 0 || ry < 0 || rw < 1 || rh < 1 || rx > kMaxU32 || ry > kMaxU32 || rw > kMaxU32 || rh > kMaxU32) {
                throw McpInvalidParamsError("capture_frame 'region' bounds out of range");
            }
            region = CropRect{
                static_cast<std::uint32_t>(rx),
                static_cast<std::uint32_t>(ry),
                static_cast<std::uint32_t>(rw),
                static_cast<std::uint32_t>(rh),
            };
        } else if (argKey == "scale") {
            scale = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 4,
                "capture_frame 'scale' must be an integer", "capture_frame 'scale' must be in 1..4"));
        } else if (argKey == "debug_view") {
            debugViewName = ToLowerAscii(ParseString(argVal, "capture_frame 'debug_view' must be a string"));
            if (*debugViewName != "final" && *debugViewName != "wireframe" &&
                !ParseDebugView(*debugViewName).has_value()) {
                throw McpInvalidParamsError("Unsupported 'debug_view' mode");
            }
        } else {
            throw McpInvalidParamsError("Unexpected argument for capture_frame");
        }
    }

    struct DebugOverrideGuard {
        McpToolContext& ctx;
        std::stop_token stop;
        bool active = false;
        bool prevWireframe = false;
        DebugViewMode prevView = DebugViewMode::Final;

        ~DebugOverrideGuard() {
            if (!active) {
                return;
            }
            try {
                McpSettingsCommand restore{};
                restore.wireframe = prevWireframe;
                restore.debugView = prevView;
                ctx.queue.RunOnMainThread(stop, [&restore](EngineContextView engine, IGame& game) {
                    game.ApplyMcpSettings(engine, restore);
                });
            } catch (...) {
            }
        }
    } guard{ctx, stop};

    if (debugViewName) {
        ctx.queue.RunOnMainThread(stop, [&guard, &debugViewName](EngineContextView engine, IGame& game) {
            McpGameState current{};
            if (!game.QueryMcpState(engine, current) && !guard.ctx.scene.ReadState(engine.window, current)) {
                throw std::runtime_error("Cannot restore debug view without scene state");
            }
            guard.prevWireframe = current.wireframe;
            guard.prevView = current.debugView;
            guard.active = true;
            McpSettingsCommand overrideCmd{};
            if (*debugViewName == "wireframe") {
                overrideCmd.wireframe = true;
                overrideCmd.debugView = DebugViewMode::Final;
            } else {
                overrideCmd.wireframe = false;
                overrideCmd.debugView = ParseDebugView(*debugViewName);
            }
            game.ApplyMcpSettings(engine, overrideCmd);
        });
        ctx.queue.WaitRenderedFrames(stop, 2u);
    }

    std::string image = ctx.capture.CapturePngBase64(stop, region, scale, ctx.video.IsRecording());
    return McpToolResult::ImagePngBase64(std::move(image));
}

McpToolResult HandleSetSettings(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (args.empty()) {
        throw McpInvalidParamsError("Expected at least one setting");
    }

    McpSettingsCommand cmd{};
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "preset") {
            GraphicsPreset p{};
            if (!argVal.is_string() || !TryParseGraphicsPreset(argVal.get_ref<const std::string&>(), p) ||
                p == GraphicsPreset::Custom) {
                throw McpInvalidParamsError("Unsupported preset");
            }
            cmd.preset = p;
        } else if (argKey == "msaa") {
            MsaaMode m{};
            if (!argVal.is_string() || !TryParseMsaaMode(argVal.get_ref<const std::string&>(), m)) {
                throw McpInvalidParamsError("Unsupported MSAA mode");
            }
            cmd.msaa = m;
        } else if (argKey == "postAa") {
            PostAaMode a{};
            if (!argVal.is_string() || !TryParsePostAaMode(argVal.get_ref<const std::string&>(), a)) {
                throw McpInvalidParamsError("Unsupported postAa mode");
            }
            cmd.postAa = a;
        } else if (argKey == "shadows") {
            ShadowQuality s{};
            if (!argVal.is_string() || !TryParseShadowQuality(argVal.get_ref<const std::string&>(), s)) {
                throw McpInvalidParamsError("Unsupported shadows quality");
            }
            cmd.shadows = s;
        } else if (argKey == "lodQuality") {
            LodQuality l{};
            if (!argVal.is_string() || !TryParseLodQuality(argVal.get_ref<const std::string&>(), l)) {
                throw McpInvalidParamsError("Unsupported lodQuality");
            }
            cmd.lodQuality = l;
        } else if (argKey == "renderScale") {
            cmd.renderScale = std::clamp(ParseFiniteFloat(argVal, "'renderScale' must be a finite number"), 0.25f, 2.0f);
        } else if (argKey == "ssao") {
            cmd.ssaoEnabled = ParseBool(argVal, "'ssao' must be a boolean");
        } else if (argKey == "bloom") {
            cmd.bloomEnabled = ParseBool(argVal, "'bloom' must be a boolean");
        } else if (argKey == "wireframe") {
            cmd.wireframe = ParseBool(argVal, "'wireframe' must be a boolean");
        } else if (argKey == "debugView") {
            cmd.debugView = ParseDebugView(ParseString(argVal, "'debugView' must be a string"));
            if (!cmd.debugView) {
                throw McpInvalidParamsError("Unsupported debugView");
            }
        } else if (argKey == "showPerfWindow") {
            cmd.showPerfWindow = ParseBool(argVal, "'showPerfWindow' must be a boolean");
        } else if (argKey == "cursorLocked") {
            cmd.cursorLocked = ParseBool(argVal, "'cursorLocked' must be a boolean");
        } else if (argKey == "saveToDisk") {
            cmd.saveToDisk = ParseBool(argVal, "'saveToDisk' must be a boolean");
        } else {
            throw McpInvalidParamsError("Unexpected argument for set_settings");
        }
    }

    ctx.queue.RunOnMainThread(stop, [&cmd](EngineContextView engine, IGame& game) {
        game.ApplyMcpSettings(engine, cmd);
    });
    return McpToolResult::Text("Applied settings");
}

McpToolResult HandleSetSun(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (args.empty()) {
        throw McpInvalidParamsError("Expected at least one setting");
    }

    McpSunCommand cmd{};
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "angle") {
            cmd.angleRadians = ParseFiniteFloat(argVal, "'angle' must be a finite number");
        } else if (argKey == "orbitEnabled") {
            cmd.orbitEnabled = ParseBool(argVal, "'orbitEnabled' must be a boolean");
        } else {
            throw McpInvalidParamsError("Unexpected argument for set_sun");
        }
    }

    ctx.queue.RunOnMainThread(stop, [&cmd](EngineContextView, IGame& game) {
        game.ApplyMcpSun(cmd);
    });
    return McpToolResult::Text("Updated sun");
}

Json FormatVideoStats(const VideoRecordStats& st) {
    Json j = {
        {"recording", st.recording},
        {"outputPath", st.outputPath},
        {"width", st.width},
        {"height", st.height},
        {"fps", st.fps},
        {"frames", st.frames},
        {"durationSeconds", st.durationSeconds},
        {"fileBytes", st.fileBytes},
    };
    if (!st.lastError.empty()) {
        j["error"] = st.lastError;
    }
    return j;
}

McpToolResult HandleRecordVideo(McpToolContext& ctx, const Json& args) {
    if (!args.contains("action") || !args["action"].is_string()) {
        throw McpInvalidParamsError("record_video requires a string 'action' ('start', 'stop', or 'status')");
    }
    const std::string action = ToLowerAscii(args["action"].get_ref<const std::string&>());
    if (action != "start" && action != "stop" && action != "status") {
        throw McpInvalidParamsError("record_video 'action' must be 'start', 'stop', or 'status'");
    }

    VideoRecordOptions opts{};
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "action") {
            continue;
        } else if (argKey == "output_path") {
            opts.outputPath = ParseString(argVal, "record_video 'output_path' must be a string");
        } else if (argKey == "fps") {
            opts.fps = static_cast<std::uint32_t>(ParseIntInRange(argVal, 5, 60,
                "record_video 'fps' must be an integer", "record_video 'fps' must be in 5..60"));
        } else if (argKey == "scale") {
            opts.scale = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 4,
                "record_video 'scale' must be an integer", "record_video 'scale' must be in 1..4"));
        } else if (argKey == "max_seconds") {
            const float v = ParseFiniteFloat(argVal, "record_video 'max_seconds' must be a finite number");
            if (v < 1.0f || v > 120.0f) {
                throw McpInvalidParamsError("record_video 'max_seconds' must be in 1..120");
            }
            opts.maxSeconds = v;
        } else {
            throw McpInvalidParamsError("Unexpected argument for record_video");
        }
    }

    if (action == "start") {
        if (opts.outputPath.empty()) {
            throw McpInvalidParamsError("record_video action='start' requires 'output_path'");
        }
        ctx.video.Start(ctx.gpu, ctx.capture.CaptureMutex(), opts);
        return McpToolResult::Text(FormatVideoStats(ctx.video.Status()).dump());
    }
    if (action == "stop") {
        const VideoRecordStats st = ctx.video.Stop();
        if (!st.lastError.empty()) {
            throw std::runtime_error(st.lastError);
        }
        return McpToolResult::Text(FormatVideoStats(st).dump());
    }
    return McpToolResult::Text(FormatVideoStats(ctx.video.Status()).dump());
}

} // namespace

void RegisterRenderTools(McpToolRegistry& registry, McpToolContext& ctx) {
    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "capture_frame",
            .description = "Capture a game frame as PNG with optional crop region, nearest scale, and debug view override",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"region", {
                        {"type", "object"},
                        {"properties", {
                            {"x", {{"type", "integer"}, {"minimum", 0}}},
                            {"y", {{"type", "integer"}, {"minimum", 0}}},
                            {"width", {{"type", "integer"}, {"minimum", 1}}},
                            {"height", {{"type", "integer"}, {"minimum", 1}}},
                        }},
                        {"required", Json::array({"x", "y", "width", "height"})},
                        {"additionalProperties", false},
                    }},
                    {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}, {"default", 1}}},
                    {"debug_view", {
                        {"type", "string"},
                        {"enum", Json::array({"final", "wireframe", "shadow_mask", "ssao", "normals", "depth"})},
                    }},
                }},
                {"additionalProperties", false},
            },
            .readOnly = true,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleCaptureFrame(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "set_settings",
            .description = "Modify renderer settings. Presets, renderScale, HUD, cursor and persistence require game support.",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"preset", {{"type", "string"}, {"enum", Json::array({"low", "medium", "high", "ultra"})}}},
                    {"msaa", {{"type", "string"}, {"enum", Json::array({"off", "1x", "2x", "4x", "8x"})}}},
                    {"postAa", {{"type", "string"}, {"enum", Json::array({"off", "fxaa", "fxaa_high", "smaa"})}}},
                    {"shadows", {{"type", "string"}, {"enum", Json::array({"off", "low", "medium", "high"})}}},
                    {"lodQuality", {{"type", "string"}, {"enum", Json::array({"low", "medium", "high", "ultra"})}}},
                    {"renderScale", {{"type", "number"}}},
                    {"ssao", {{"type", "boolean"}}},
                    {"bloom", {{"type", "boolean"}}},
                    {"wireframe", {{"type", "boolean"}}},
                    {"debugView", {{"type", "string"}, {"enum", Json::array({"final", "shadow_mask", "ssao", "normals", "depth"})}}},
                    {"showPerfWindow", {{"type", "boolean"}}},
                    {"cursorLocked", {{"type", "boolean"}}},
                    {"saveToDisk", {{"type", "boolean"}, {"default", false}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleSetSettings(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "set_sun",
            .description = "Set directional sun orbit angle (radians) and/or enable/disable sun orbit",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"angle", {{"type", "number"}}},
                    {"orbitEnabled", {{"type", "boolean"}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleSetSun(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "record_video",
            .description = "Record live gameplay frames to an H.264 MP4 video without blocking input tools (action: start, stop, status)",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"action", {{"type", "string"}, {"enum", Json::array({"start", "stop", "status"})}}},
                    {"output_path", {{"type", "string"}, {"description", "Destination .mp4 file path (required for action='start')"}}},
                    {"fps", {{"type", "integer"}, {"minimum", 5}, {"maximum", 60}, {"default", 20}}},
                    {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}, {"default", 2}}},
                    {"max_seconds", {{"type", "number"}, {"minimum", 1}, {"maximum", 120}, {"default", 30}}},
                }},
                {"required", Json::array({"action"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token) {
            return HandleRecordVideo(ctx, args);
        });
}

} // namespace gck::detail_mcp
