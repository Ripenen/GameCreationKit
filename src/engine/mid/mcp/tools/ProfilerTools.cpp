#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/GraphicsSettings.hpp"
#include "mid/McpDebug.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"

#include <nlohmann/json.hpp>

#include <stdexcept>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

Json StateToJson(const McpGameState& s, const McpSimulationSnapshot& sim) {
    Json data = {
        {"perf", {
            {"fps", s.perf.fps},
            {"frameTimeMs", s.perf.frameTimeMs},
            {"minFrameTimeMs", s.minFrameTimeMs},
            {"maxFrameTimeMs", s.maxFrameTimeMs},
            {"p99FrameTimeMs", s.p99FrameTimeMs},
            {"gpuFrameMs", s.perf.gpuFrameMs},
            {"gpuUsagePercent", s.perf.gpuUsagePercent},
            {"cpuProcessPercent", s.perf.cpuProcessPercent},
            {"cpuSystemPercent", s.perf.cpuSystemPercent},
        }},
        {"render", {
            {"windowWidth", s.windowSize.width},
            {"windowHeight", s.windowSize.height},
            {"renderWidth", s.renderSize.width},
            {"renderHeight", s.renderSize.height},
            {"totalObjects", s.render.totalObjects},
            {"visibleObjects", s.render.visibleObjects},
            {"instancedDrawCalls", s.render.instancedDrawCalls},
            {"shadowDrawCalls", s.render.shadowDrawCalls},
            {"renderedTriangles", s.render.renderedTriangles},
            {"shadowTriangles", s.render.shadowTriangles},
            {"localLightCount", s.render.localLightCount},
            {"particleCount", s.render.particleCount},
            {"skinnedDispatches", s.render.skinnedDispatches},
            {"skinnedVertices", s.render.skinnedVertices},
        }},
        {"settings", {
            {"msaa", MsaaModeToString(s.settings.msaa)},
            {"postAa", PostAaModeToString(s.settings.postAa)},
            {"shadows", ShadowQualityToString(s.settings.shadows)},
            {"ssao", s.settings.ssaoEnabled},
            {"bloom", s.settings.bloomEnabled},
            {"wireframe", s.wireframe},
            {"debugView", DebugViewToStr(s.debugView)},
            {"cursorLocked", s.cursorLocked},
        }},
        {"camera", {
            {"position", Json::array({s.cameraPos.x, s.cameraPos.y, s.cameraPos.z})},
            {"yawRadians", s.cameraYaw},
            {"pitchRadians", s.cameraPitch},
            {"fovYRadians", s.cameraFovY},
            {"freeCamera", s.freeCamera},
        }},
        {"sun", {
            {"angleRadians", s.sunAngle},
            {"direction", Json::array({s.sunDir.x, s.sunDir.y, s.sunDir.z})},
            {"orbitEnabled", s.sunOrbitEnabled},
        }},
        {"simulation", SimulationSnapshotToJson(sim)},
    };

    auto& settings = data["settings"];
    if (s.rendererLodBias) {
        settings["lodBias"] = *s.rendererLodBias;
    } else {
        settings["preset"] = GraphicsPresetToString(s.settings.preset);
        settings["lodQuality"] = LodQualityToString(s.settings.lodQuality);
        settings["renderScale"] = s.settings.renderScale;
        settings["showPerfWindow"] = s.showPerfWindow;
        data["player"] = {
            {"inVehicle", s.inVehicle},
            {"position", Json::array({s.playerPos.x, s.playerPos.y, s.playerPos.z})},
        };
        data["vehicle"] = {
            {"position", Json::array({s.vehiclePos.x, s.vehiclePos.y, s.vehiclePos.z})},
            {"speedMps", s.vehicleSpeedMps},
        };
    }
    return data;
}

McpToolResult HandleGetStats(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (!args.empty()) {
        throw McpInvalidParamsError("get_stats accepts an empty arguments object");
    }

    McpGameState state{};
    ctx.queue.RunOnMainThread(stop, [&ctx, &state](EngineContextView engine, IGame& game) {
        if (!game.QueryMcpState(engine, state) && !ctx.scene.ReadState(engine.window, state)) {
            throw std::runtime_error("Game state unavailable");
        }
    });
    return McpToolResult::Json(StateToJson(state, ctx.sim.Snapshot()));
}

} // namespace

void RegisterProfilerTools(McpToolRegistry& registry, McpToolContext& ctx) {
    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "get_stats",
            .description = "Query renderer performance, settings, camera, sunlight, and simulation state. Game-specific fields depend on the host.",
            .inputSchema = {{"type", "object"}, {"additionalProperties", false}},
            .readOnly = true,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleGetStats(ctx, args, stop);
        });
}

} // namespace gck::detail_mcp
