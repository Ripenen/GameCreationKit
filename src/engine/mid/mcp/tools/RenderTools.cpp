#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/GraphicsSettings.hpp"
#include "mid/McpDebug.hpp"
#include "mid/mcp/McpFrameCapture.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"
#include "mid/mcp/McpVideoRecorder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

struct ParsedViewSpec {
    std::string canonicalName;
    bool wireframe = false;
    DebugViewMode mode = DebugViewMode::Final;
};

CropRect ParseCropRect(const Json& argVal, const char* toolName) {
    if (!argVal.is_object() || argVal.size() != 4 || !argVal.contains("x") || !argVal.contains("y") ||
        !argVal.contains("width") || !argVal.contains("height") ||
        !argVal["x"].is_number_integer() || !argVal["y"].is_number_integer() ||
        !argVal["width"].is_number_integer() || !argVal["height"].is_number_integer()) {
        throw McpInvalidParamsError(std::string("Invalid 'region' for ") + toolName);
    }
    const auto rx = argVal["x"].get<std::int64_t>();
    const auto ry = argVal["y"].get<std::int64_t>();
    const auto rw = argVal["width"].get<std::int64_t>();
    const auto rh = argVal["height"].get<std::int64_t>();
    constexpr auto kMaxU32 = static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max());
    if (rx < 0 || ry < 0 || rw < 1 || rh < 1 || rx > kMaxU32 || ry > kMaxU32 || rw > kMaxU32 || rh > kMaxU32) {
        throw McpInvalidParamsError(std::string(toolName) + " 'region' bounds out of range");
    }
    return {
        static_cast<std::uint32_t>(rx),
        static_cast<std::uint32_t>(ry),
        static_cast<std::uint32_t>(rw),
        static_cast<std::uint32_t>(rh),
    };
}

ParsedViewSpec ParseViewSpec(const Json& val, const char* errMsg) {
    const std::string lower = ToLowerAscii(ParseString(val, errMsg));
    if (lower == "wireframe") {
        return {.canonicalName = "wireframe", .wireframe = true, .mode = DebugViewMode::Final};
    }
    const auto parsed = ParseDebugView(lower);
    if (!parsed) {
        throw McpInvalidParamsError("Unsupported 'debug_view' mode: " + lower);
    }
    return {.canonicalName = DebugViewToStr(*parsed), .wireframe = false, .mode = *parsed};
}

struct DebugOverrideGuard {
    McpToolContext& ctx;
    std::stop_token stop;
    bool active = false;
    bool prevWireframe = false;
    DebugViewMode prevView = DebugViewMode::Final;

    void SaveCurrent() {
        ctx.queue.RunOnMainThread(stop, [this](EngineContextView engine, IGame& game) {
            McpGameState current{};
            if (!game.QueryMcpState(engine, current) && !ctx.scene.ReadState(engine.window, current)) {
                throw std::runtime_error("Cannot restore debug view without scene state");
            }
            prevWireframe = current.wireframe;
            prevView = current.debugView;
            active = true;
        });
    }

    void Apply(const ParsedViewSpec& spec) {
        ctx.queue.RunOnMainThread(stop, [&spec](EngineContextView engine, IGame& game) {
            McpSettingsCommand overrideCmd{};
            overrideCmd.wireframe = spec.wireframe;
            overrideCmd.debugView = spec.mode;
            game.ApplyMcpSettings(engine, overrideCmd);
        });
        ctx.queue.WaitRenderedFrames(stop, 2u);
    }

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
};

void WriteBinaryFile(const std::filesystem::path& filePath, std::span<const std::uint8_t> bytes) {
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Could not open output file: " + filePath.string());
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        throw std::runtime_error("Could not write output file: " + filePath.string());
    }
}

McpToolResult HandleCaptureFrame(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    std::optional<CropRect> region;
    std::uint32_t scale = 1u;
    std::optional<ParsedViewSpec> debugViewSpec;

    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "region") {
            region = ParseCropRect(argVal, "capture_frame");
        } else if (argKey == "scale") {
            scale = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 4,
                "capture_frame 'scale' must be an integer", "capture_frame 'scale' must be in 1..4"));
        } else if (argKey == "debug_view") {
            debugViewSpec = ParseViewSpec(argVal, "capture_frame 'debug_view' must be a string");
        } else {
            throw McpInvalidParamsError("Unexpected argument for capture_frame");
        }
    }

    DebugOverrideGuard guard{ctx, stop};
    if (debugViewSpec) {
        guard.SaveCurrent();
        guard.Apply(*debugViewSpec);
    }

    std::string image = ctx.capture.CapturePngBase64(stop, region, scale, ctx.video.IsRecording());
    return McpToolResult::ImagePngBase64(std::move(image));
}

McpToolResult HandleCaptureDebugSet(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    static const std::vector<std::string> kDefaultViews{
        "final", "albedo", "normals", "roughness", "lighting_only", "depth",
    };

    std::vector<ParsedViewSpec> views;
    std::optional<CropRect> region;
    std::uint32_t scale = 1u;
    std::string layout = "separate";
    std::uint32_t columns = 0u;
    std::string outputDir;
    bool freezeSimulation = true;

    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "views") {
            if (!argVal.is_array() || argVal.empty() || argVal.size() > 16u) {
                throw McpInvalidParamsError("capture_debug_set 'views' must be an array of 1..16 view names");
            }
            views.reserve(argVal.size());
            for (const auto& item : argVal) {
                views.push_back(ParseViewSpec(item, "capture_debug_set 'views' entries must be strings"));
            }
        } else if (argKey == "region") {
            region = ParseCropRect(argVal, "capture_debug_set");
        } else if (argKey == "scale") {
            scale = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 4,
                "capture_debug_set 'scale' must be an integer", "capture_debug_set 'scale' must be in 1..4"));
        } else if (argKey == "layout") {
            layout = ToLowerAscii(ParseString(argVal, "capture_debug_set 'layout' must be a string"));
            if (layout != "separate" && layout != "grid") {
                throw McpInvalidParamsError("capture_debug_set 'layout' must be 'separate' or 'grid'");
            }
        } else if (argKey == "columns") {
            columns = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 8,
                "capture_debug_set 'columns' must be an integer", "capture_debug_set 'columns' must be in 1..8"));
        } else if (argKey == "output_dir") {
            outputDir = ParseString(argVal, "capture_debug_set 'output_dir' must be a string");
        } else if (argKey == "freeze_simulation") {
            freezeSimulation = ParseBool(argVal, "capture_debug_set 'freeze_simulation' must be a boolean");
        } else {
            throw McpInvalidParamsError("Unexpected argument for capture_debug_set");
        }
    }

    if (views.empty()) {
        views.reserve(kDefaultViews.size());
        for (const std::string& v : kDefaultViews) {
            views.push_back(ParseViewSpec(Json(v), "Invalid default debug view"));
        }
    }

    std::filesystem::path saveRoot;
    if (!outputDir.empty()) {
        saveRoot = std::filesystem::path(outputDir);
        std::filesystem::create_directories(saveRoot);
    }

    struct FreezeGuard {
        McpSimulationControl& sim;
        bool active = false;
        DeterministicScopeState saved{};

        ~FreezeGuard() {
            if (active) {
                sim.LeaveDeterministicScope(saved);
            }
        }
    } freezeGuard{ctx.sim};

    if (freezeSimulation) {
        freezeGuard.saved = ctx.sim.EnterDeterministicScope(std::nullopt);
        freezeGuard.active = true;
    }

    DebugOverrideGuard overrideGuard{ctx, stop};
    overrideGuard.SaveCurrent();

    const bool recording = ctx.video.IsRecording();
    Json viewNames = Json::array();
    Json savedFiles = Json::array();
    Json imageBlocks = Json::array();
    std::uint32_t outW = 0u;
    std::uint32_t outH = 0u;

    if (layout == "separate") {
        for (std::size_t i = 0; i < views.size(); ++i) {
            if (stop.stop_requested()) {
                throw std::runtime_error("MCP server stopped during capture_debug_set");
            }
            const ParsedViewSpec& spec = views[i];
            overrideGuard.Apply(spec);
            const auto pngBytes = ctx.capture.CapturePngBytes(stop, region, scale, recording, &outW, &outH);
            viewNames.push_back(spec.canonicalName);

            if (!saveRoot.empty()) {
                const std::filesystem::path dst = saveRoot / (std::to_string(i) + "_" + spec.canonicalName + ".png");
                WriteBinaryFile(dst, pngBytes);
                savedFiles.push_back(dst.string());
            }
            imageBlocks.push_back({
                {"type", "image"},
                {"mimeType", "image/png"},
                {"data", McpFrameCapture::Base64Encode(pngBytes)},
            });
        }
    } else {
        std::vector<RawRgbaImage> tiles;
        std::vector<std::string> labels;
        tiles.reserve(views.size());
        labels.reserve(views.size());
        for (const ParsedViewSpec& spec : views) {
            if (stop.stop_requested()) {
                throw std::runtime_error("MCP server stopped during capture_debug_set");
            }
            overrideGuard.Apply(spec);
            tiles.push_back(ctx.capture.CaptureRawRgba(stop, region, scale, recording));
            labels.push_back(spec.canonicalName);
            viewNames.push_back(spec.canonicalName);
        }
        const RawRgbaImage sheet = McpFrameCapture::ComposeContactSheet(tiles, labels, columns);
        outW = sheet.width;
        outH = sheet.height;
        const FramePixels sheetPixels{
            .rgba = sheet.rgba.data(),
            .width = sheet.width,
            .height = sheet.height,
            .rowPitch = sheet.width * 4u,
        };
        const auto pngBytes = McpFrameCapture::EncodePngBytes(sheetPixels, 1u);
        if (!saveRoot.empty()) {
            const std::filesystem::path dst = saveRoot / "debug_grid.png";
            WriteBinaryFile(dst, pngBytes);
            savedFiles.push_back(dst.string());
        }
        imageBlocks.push_back({
            {"type", "image"},
            {"mimeType", "image/png"},
            {"data", McpFrameCapture::Base64Encode(pngBytes)},
        });
    }

    const McpSimulationSnapshot snap = ctx.sim.Snapshot();
    Json summary = {
        {"layout", layout},
        {"views", std::move(viewNames)},
        {"frozen", freezeSimulation},
        {"simFrame", snap.simFrame},
        {"simTimeSeconds", snap.simTimeSeconds},
        {"width", outW},
        {"height", outH},
        {"imageCount", imageBlocks.size()},
    };
    if (!savedFiles.empty()) {
        summary["savedFiles"] = std::move(savedFiles);
    }

    McpToolResult out{};
    Json content = Json::array();
    content.push_back({{"type", "text"}, {"text", summary.dump()}});
    for (auto& img : imageBlocks) {
        content.push_back(std::move(img));
    }
    out.payload = {
        {"content", std::move(content)},
        {"structuredContent", std::move(summary)},
    };
    return out;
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
    const Json regionSchema = {
        {"type", "object"},
        {"properties", {
            {"x", {{"type", "integer"}, {"minimum", 0}}},
            {"y", {{"type", "integer"}, {"minimum", 0}}},
            {"width", {{"type", "integer"}, {"minimum", 1}}},
            {"height", {{"type", "integer"}, {"minimum", 1}}},
        }},
        {"required", Json::array({"x", "y", "width", "height"})},
        {"additionalProperties", false},
    };
    const Json allDebugViewsWithWireframe = DebugViewNamesJson(true);
    const Json allDebugViews = DebugViewNamesJson(false);

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "capture_frame",
            .description = "Capture a game frame as PNG with optional crop region, nearest scale, and debug view override",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"region", regionSchema},
                    {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}, {"default", 1}}},
                    {"debug_view", {{"type", "string"}, {"enum", allDebugViewsWithWireframe}}},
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
            .name = "capture_debug_set",
            .description = "Capture multiple graphics debug views of the exact same frozen simulation frame (separate PNGs or labeled grid contact sheet, optional disk save)",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"views", {
                        {"type", "array"},
                        {"items", {{"type", "string"}, {"enum", allDebugViewsWithWireframe}}},
                        {"minItems", 1},
                        {"maxItems", 16},
                        {"default", Json::array({"final", "albedo", "normals", "roughness", "lighting_only", "depth"})},
                    }},
                    {"region", regionSchema},
                    {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}, {"default", 1}}},
                    {"layout", {{"type", "string"}, {"enum", Json::array({"separate", "grid"})}, {"default", "separate"}}},
                    {"columns", {{"type", "integer"}, {"minimum", 1}, {"maximum", 8}}},
                    {"output_dir", {{"type", "string"}, {"description", "Optional directory path to save captured PNG files"}}},
                    {"freeze_simulation", {{"type", "boolean"}, {"default", true}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = true,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleCaptureDebugSet(ctx, args, stop);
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
                    {"debugView", {{"type", "string"}, {"enum", allDebugViews}}},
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
