#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/mcp/McpSceneInspector.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace gck::detail_mcp {

void RegisterSceneTools(McpToolRegistry& registry, McpToolContext& ctx) {
    nlohmann::json specs = nlohmann::json::array();
    McpSceneRequest::AppendTools(specs);

    for (auto& specJson : specs) {
        const std::string toolName = specJson["name"].get<std::string>();
        const bool readOnly = specJson.contains("annotations") &&
            specJson["annotations"].value("readOnlyHint", false);

        McpToolSpec spec{
            .name = toolName,
            .description = specJson.value("description", std::string{}),
            .inputSchema = std::move(specJson["inputSchema"]),
            .readOnly = readOnly,
        };

        registry.RegisterWorkerTool(std::move(spec),
            [&ctx, name = toolName](const nlohmann::json& args, std::stop_token stop) {
                auto sceneRequest = McpSceneRequest::Parse(name, args);
                ctx.queue.RunOnMainThread(stop, [&ctx, sceneRequest](EngineContextView engine, IGame&) {
                    sceneRequest->window = engine.window.ClientSize();
                    ctx.scene.pending = sceneRequest;
                });
                ctx.queue.WaitRenderedFrames(stop, 1u);
                return McpToolResult::Json(sceneRequest->Result());
            });
    }
}

} // namespace gck::detail_mcp
