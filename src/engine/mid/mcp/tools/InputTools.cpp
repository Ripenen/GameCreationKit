#include "mid/mcp/tools/BuiltinTools.hpp"

#include "mid/mcp/McpJsonHelpers.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

McpToolResult HandlePressKey(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    for (const auto& [argKey, _] : args.items()) {
        if (argKey != "key" && argKey != "action") {
            throw McpInvalidParamsError("Unexpected argument for press_key");
        }
    }
    if (!args.contains("key") || !args["key"].is_string()) {
        throw McpInvalidParamsError("press_key requires a string 'key'");
    }
    const auto& keyName = args["key"].get_ref<const std::string&>();
    const auto key = ParseKeyName(keyName);
    if (!key) {
        throw McpInvalidParamsError("Unsupported key name");
    }

    std::string action = "press";
    if (args.contains("action")) {
        action = ToLowerAscii(ParseString(args["action"], "press_key 'action' must be a string"));
        if (action != "press" && action != "down" && action != "up") {
            throw McpInvalidParamsError("press_key 'action' must be 'press', 'down', or 'up'");
        }
    }

    if (action == "down") {
        ctx.sim.SetPersistentKey(*key, true);
        ctx.queue.RunOnMainThread(stop, [k = *key](EngineContextView engine, IGame&) {
            engine.window.InjectKeyInput(k, true, false);
        });
    } else if (action == "up") {
        ctx.sim.SetPersistentKey(*key, false);
        ctx.queue.RunOnMainThread(stop, [k = *key](EngineContextView engine, IGame&) {
            engine.window.InjectKeyInput(k, false);
        });
    } else {
        ctx.sim.QueueTapKey(*key);
    }

    return McpToolResult::Text("Sent key " + keyName + " (" + action + ")");
}

McpToolResult HandleHoldKey(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (!args.contains("key") || !args["key"].is_string()) {
        throw McpInvalidParamsError("hold_key requires a string 'key'");
    }
    if (!args.contains("frames")) {
        throw McpInvalidParamsError("hold_key requires an integer 'frames'");
    }

    std::optional<float> fixedDt;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "key" || argKey == "frames") {
            continue;
        }
        if (argKey == "fixed_dt") {
            fixedDt = ParseFixedDt(argVal, "hold_key 'fixed_dt' must be a finite number");
        } else {
            throw McpInvalidParamsError("Unexpected argument for hold_key");
        }
    }

    const auto& keyName = args["key"].get_ref<const std::string&>();
    const auto key = ParseKeyName(keyName);
    if (!key) {
        throw McpInvalidParamsError("Unsupported key name");
    }
    const auto frames = static_cast<std::uint32_t>(ParseIntInRange(args["frames"], 1, 6000,
        "hold_key 'frames' must be an integer", "hold_key 'frames' must be in 1..6000"));

    const McpSimulationSnapshot snap = ctx.sim.HoldKey(stop, *key, frames, fixedDt);
    return McpToolResult::Json({
        {"key", keyName},
        {"frames", frames},
        {"paused", snap.paused},
        {"simFrame", snap.simFrame},
        {"simTimeSeconds", snap.simTimeSeconds},
    });
}

McpToolResult HandleMouseInput(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    SyntheticMouseEvent ev{};
    std::string action = "click";
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "dx") {
            ev.dx = ParseFiniteFloat(argVal, "'dx' must be a finite number");
            ev.hasDelta = true;
        } else if (argKey == "dy") {
            ev.dy = ParseFiniteFloat(argVal, "'dy' must be a finite number");
            ev.hasDelta = true;
        } else if (argKey == "x") {
            ev.x = ParseFiniteFloat(argVal, "'x' must be a finite number");
            ev.hasPosition = true;
        } else if (argKey == "y") {
            ev.y = ParseFiniteFloat(argVal, "'y' must be a finite number");
            ev.hasPosition = true;
        } else if (argKey == "wheel") {
            ev.wheel = ParseFiniteFloat(argVal, "'wheel' must be a finite number");
        } else if (argKey == "button") {
            const std::string b = ToLowerAscii(ParseString(argVal, "'button' must be a string"));
            ev.hasButton = true;
            if (b == "left") ev.button = MouseButton::Left;
            else if (b == "right") ev.button = MouseButton::Right;
            else if (b == "middle") ev.button = MouseButton::Middle;
            else throw McpInvalidParamsError("Unsupported mouse button");
        } else if (argKey == "action") {
            action = ToLowerAscii(ParseString(argVal, "'action' must be a string"));
            if (action != "click" && action != "down" && action != "up") {
                throw McpInvalidParamsError("mouse_input 'action' must be 'click', 'down', or 'up'");
            }
        } else {
            throw McpInvalidParamsError("Unexpected argument for mouse_input");
        }
    }

    if (ev.hasButton && action == "click") {
        SyntheticMouseEvent downEv = ev;
        downEv.buttonDown = true;
        ctx.queue.RunOnMainThread(stop, [downEv](EngineContextView engine, IGame&) {
            engine.window.InjectMouseInput(downEv);
        });
        ctx.queue.WaitRenderedFrames(stop, 1u);

        SyntheticMouseEvent upEv{};
        upEv.hasButton = true;
        upEv.button = ev.button;
        upEv.buttonDown = false;
        ctx.queue.RunOnMainThread(stop, [upEv](EngineContextView engine, IGame&) {
            engine.window.InjectMouseInput(upEv);
        });
    } else {
        ev.buttonDown = (action == "down");
        ctx.queue.RunOnMainThread(stop, [ev](EngineContextView engine, IGame&) {
            engine.window.InjectMouseInput(ev);
        });
    }
    return McpToolResult::Text("Injected mouse input");
}

} // namespace

void RegisterInputTools(McpToolRegistry& registry, McpToolContext& ctx) {
    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "press_key",
            .description = "Send a deterministic keyboard key event ('press', 'down', or 'up') to the game window",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"key", {{"type", "string"},
                        {"description", "Key name (F1-F12, Escape, Enter, Space, Tab, Backspace, Delete, Up/Down/Left/Right, A-Z, 0-9, Shift, Ctrl, Alt)"}}},
                    {"action", {{"type", "string"}, {"enum", Json::array({"press", "down", "up"})},
                        {"default", "press"}}},
                }},
                {"required", Json::array({"key"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "key",
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandlePressKey(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "hold_key",
            .description = "Hold a keyboard key down for an exact number of simulation frames, then release it",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"key", {{"type", "string"},
                        {"description", "Key name (A-Z, 0-9, F1-F12, Space, Shift, Ctrl, Alt, Escape, Enter, Tab, Arrows, etc.)"}}},
                    {"frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6000}}},
                    {"fixed_dt", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"maximum", 0.25}}},
                }},
                {"required", Json::array({"key", "frames"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "key",
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleHoldKey(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "mouse_input",
            .description = "Inject mouse delta, cursor position, button click/up/down, or scroll wheel",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"dx", {{"type", "number"}}},
                    {"dy", {{"type", "number"}}},
                    {"x", {{"type", "number"}}},
                    {"y", {{"type", "number"}}},
                    {"button", {{"type", "string"}, {"enum", Json::array({"left", "right", "middle"})}}},
                    {"action", {{"type", "string"}, {"enum", Json::array({"click", "down", "up"})}, {"default", "click"}}},
                    {"wheel", {{"type", "number"}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleMouseInput(ctx, args, stop);
        });
}

} // namespace gck::detail_mcp
