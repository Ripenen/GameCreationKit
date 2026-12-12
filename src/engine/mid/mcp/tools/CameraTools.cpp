#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/McpDebug.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"
#include "mid/mcp/McpSceneInspector.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

McpToolResult HandleSetCamera(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (args.empty()) {
        throw McpInvalidParamsError("Expected at least one setting");
    }

    McpCameraCommand cmd{};
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "mode") {
            const std::string m = ToLowerAscii(ParseString(argVal, "'mode' must be a string"));
            if (m == "free") cmd.mode = McpCameraCommand::Mode::Free;
            else if (m == "player") cmd.mode = McpCameraCommand::Mode::Player;
            else if (m == "vehicle") cmd.mode = McpCameraCommand::Mode::Vehicle;
            else throw McpInvalidParamsError("Unsupported camera mode");
        } else if (argKey == "position") {
            cmd.position = ParseMcpVec3(argVal);
            if (!cmd.position) {
                throw McpInvalidParamsError("'position' must be finite [x, y, z]");
            }
        } else if (argKey == "lookAt") {
            cmd.lookAt = ParseMcpVec3(argVal);
            if (!cmd.lookAt) {
                throw McpInvalidParamsError("'lookAt' must be finite [x, y, z]");
            }
        } else if (argKey == "yaw") {
            cmd.yawRadians = ParseFiniteFloat(argVal, "'yaw' must be a finite number");
        } else if (argKey == "pitch") {
            cmd.pitchRadians = ParseFiniteFloat(argVal, "'pitch' must be a finite number");
        } else if (argKey == "fovYRadians") {
            cmd.fovYRadians = std::clamp(ParseFiniteFloat(argVal, "'fovYRadians' must be a finite number"), 0.2f, 2.6f);
        } else {
            throw McpInvalidParamsError("Unexpected argument for set_camera");
        }
    }

    ctx.queue.RunOnMainThread(stop, [&cmd](EngineContextView engine, IGame& game) {
        game.ApplyMcpCamera(engine, cmd);
    });
    return McpToolResult::Text("Updated camera");
}

} // namespace

void RegisterCameraTools(McpToolRegistry& registry, McpToolContext& ctx) {
    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "set_camera",
            .description = "Override render camera with free mode. Player restores game control. Vehicle requires game support.",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"mode", {{"type", "string"}, {"enum", Json::array({"free", "player", "vehicle"})}}},
                    {"position", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                    {"lookAt", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                    {"yaw", {{"type", "number"}}},
                    {"pitch", {{"type", "number"}}},
                    {"fovYRadians", {{"type", "number"}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleSetCamera(ctx, args, stop);
        });
}

} // namespace gck::detail_mcp
