#include "mid/mcp/tools/BuiltinTools.hpp"

#include "core/Random.hpp"
#include "core/SimulationClock.hpp"
#include "mid/mcp/McpJsonHelpers.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gck::detail_mcp {
namespace {

using Json = nlohmann::json;

McpToolResult HandlePause(McpToolContext& ctx, const Json& args) {
    if (!args.empty()) {
        throw McpInvalidParamsError("pause accepts an empty arguments object");
    }
    return McpToolResult::Json(SimulationSnapshotToJson(ctx.sim.Pause()));
}

McpToolResult HandleResume(McpToolContext& ctx, const Json& args) {
    if (!args.empty()) {
        throw McpInvalidParamsError("resume accepts an empty arguments object");
    }
    return McpToolResult::Json(SimulationSnapshotToJson(ctx.sim.Resume()));
}

McpToolResult HandleStepFrames(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    std::uint32_t count = 1u;
    std::optional<float> fixedDt;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "count") {
            count = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 6000,
                "step_frames 'count' must be an integer", "step_frames 'count' must be in 1..6000"));
        } else if (argKey == "fixed_dt") {
            fixedDt = ParseFixedDt(argVal, "step_frames 'fixed_dt' must be a finite number");
        } else {
            throw McpInvalidParamsError("Unexpected argument for step_frames");
        }
    }
    Json out = SimulationSnapshotToJson(ctx.sim.StepFrames(stop, count, fixedDt));
    out["stepped"] = count;
    return McpToolResult::Json(std::move(out));
}

McpToolResult HandleWaitFrames(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    std::uint32_t count = 1u;
    std::optional<float> fixedDt;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "count") {
            count = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 6000,
                "'count' must be an integer", "'count' must be in 1..6000"));
        } else if (argKey == "fixed_dt") {
            fixedDt = ParseFixedDt(argVal, "wait_frames 'fixed_dt' must be a finite number");
        } else {
            throw McpInvalidParamsError("Unexpected argument for wait_frames");
        }
    }
    const McpSimulationSnapshot snap = ctx.sim.WaitSimulationFrames(stop, count, fixedDt);
    Json out = SimulationSnapshotToJson(snap);
    out["waited"] = count;
    return McpToolResult::Json(std::move(out));
}

McpToolResult HandleSetTimeScale(McpToolContext& ctx, const Json& args) {
    if (args.empty()) {
        throw McpInvalidParamsError("set_time_scale requires 'scale' and/or 'fixed_dt'");
    }
    std::optional<float> scale;
    std::optional<std::optional<float>> fixedDt;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "scale") {
            const float s = ParseFiniteFloat(argVal, "set_time_scale 'scale' must be a finite number");
            if (s < 0.0f || s > 100.0f) {
                throw McpInvalidParamsError("set_time_scale 'scale' must be in [0, 100]");
            }
            scale = s;
        } else if (argKey == "fixed_dt") {
            if (argVal.is_null()) {
                fixedDt = std::optional<float>{};
            } else {
                const float dt = ParseFiniteFloat(argVal, "set_time_scale 'fixed_dt' must be a finite number or null");
                if (dt == 0.0f) {
                    fixedDt = std::optional<float>{};
                } else if (dt > 0.0f && dt <= 0.25f) {
                    fixedDt = std::optional<float>{dt};
                } else {
                    throw McpInvalidParamsError("set_time_scale 'fixed_dt' must be null, 0, or in (0, 0.25]");
                }
            }
        } else {
            throw McpInvalidParamsError("Unexpected argument for set_time_scale");
        }
    }
    return McpToolResult::Json(SimulationSnapshotToJson(ctx.sim.SetTimeScale(scale, fixedDt)));
}

McpToolResult HandleSetRandomSeed(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (!args.contains("seed")) {
        throw McpInvalidParamsError("set_random_seed requires an integer 'seed'");
    }

    std::uint64_t seed = 0;
    bool resetVisualClocks = true;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "seed") {
            if (argVal.is_number_unsigned()) {
                seed = argVal.get<std::uint64_t>();
            } else if (argVal.is_number_integer()) {
                const auto v = argVal.get<std::int64_t>();
                if (v < 0) {
                    throw McpInvalidParamsError("set_random_seed 'seed' must be non-negative");
                }
                seed = static_cast<std::uint64_t>(v);
            } else {
                throw McpInvalidParamsError("set_random_seed 'seed' must be a non-negative integer");
            }
        } else if (argKey == "reset_visual_clocks") {
            resetVisualClocks = ParseBool(argVal, "set_random_seed 'reset_visual_clocks' must be a boolean");
        } else {
            throw McpInvalidParamsError("Unexpected argument for set_random_seed");
        }
    }

    std::uint64_t epoch = 0;
    ctx.queue.RunOnMainThread(stop, [seed, resetVisualClocks, &epoch](EngineContextView engine, IGame& game) {
        SetRandomSeed(seed);
        epoch = RandomSeedEpoch();
        if (resetVisualClocks) {
            ResetSimulationVisualClock();
        }
        game.ApplyMcpRandomSeed(engine, seed);
    });
    ctx.sim.RecordRandomSeed(seed);

    return McpToolResult::Json({
        {"seed", seed},
        {"seedEpoch", epoch},
        {"resetVisualClocks", resetVisualClocks},
    });
}

// Resolves dot-separated ("a.b.0") or JSON Pointer ("/a/b/0") path into a JSON document.
const Json* ResolveJsonPath(const Json& root, std::string_view path) noexcept {
    if (path.empty()) {
        return &root;
    }
    const char sep = (path.front() == '/') ? '/' : '.';
    if (sep == '/') {
        path.remove_prefix(1);
    }

    const Json* cur = &root;
    while (!path.empty()) {
        const std::size_t nextSep = path.find(sep);
        const std::string_view token = (nextSep == std::string_view::npos) ? path : path.substr(0, nextSep);
        if (token.empty()) {
            return nullptr;
        }
        if (cur->is_object()) {
            const auto it = cur->find(token);
            if (it == cur->end()) {
                return nullptr;
            }
            cur = &(*it);
        } else if (cur->is_array()) {
            std::size_t idx = 0;
            const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), idx);
            if (ec != std::errc{} || ptr != token.data() + token.size() || idx >= cur->size()) {
                return nullptr;
            }
            cur = &((*cur)[idx]);
        } else {
            return nullptr;
        }
        if (nextSep == std::string_view::npos) {
            break;
        }
        path.remove_prefix(nextSep + 1);
    }
    return cur;
}

bool JsonEqualsWithEpsilon(const Json& a, const Json& b, double epsilon) noexcept {
    if (a.is_number() && b.is_number()) {
        return std::abs(a.get<double>() - b.get<double>()) <= epsilon;
    }
    return a == b;
}

struct WaitPredicates {
    std::optional<bool> exists;
    std::optional<Json> eq;
    std::optional<Json> ne;
    std::optional<double> gt;
    std::optional<double> gte;
    std::optional<double> lt;
    std::optional<double> lte;
    std::optional<Json> contains;
    double epsilon = 0.0;

    [[nodiscard]] bool HasAny() const noexcept {
        return exists || eq || ne || gt || gte || lt || lte || contains;
    }

    [[nodiscard]] bool Matches(const Json* node) const noexcept {
        if (exists) {
            if ((node != nullptr) != *exists) {
                return false;
            }
            if (!*exists) {
                return true;
            }
        }
        if (!node) {
            return false;
        }
        if (eq && !JsonEqualsWithEpsilon(*node, *eq, epsilon)) {
            return false;
        }
        if (ne && JsonEqualsWithEpsilon(*node, *ne, epsilon)) {
            return false;
        }
        if (gt || gte || lt || lte) {
            if (!node->is_number()) {
                return false;
            }
            const double val = node->get<double>();
            if (gt && !(val > *gt)) return false;
            if (gte && !(val >= *gte)) return false;
            if (lt && !(val < *lt)) return false;
            if (lte && !(val <= *lte)) return false;
        }
        if (contains) {
            if (node->is_string() && contains->is_string()) {
                const auto& haystack = node->get_ref<const std::string&>();
                const auto& needle = contains->get_ref<const std::string&>();
                if (haystack.find(needle) == std::string::npos) {
                    return false;
                }
            } else if (node->is_array()) {
                bool found = false;
                for (const auto& elem : *node) {
                    if (JsonEqualsWithEpsilon(elem, *contains, epsilon)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return false;
                }
            } else if (node->is_object() && contains->is_string()) {
                if (!node->contains(contains->get_ref<const std::string&>())) {
                    return false;
                }
            } else {
                return false;
            }
        }
        return true;
    }
};

Json ExtractToolJsonPayload(const McpToolResult& res) {
    if (res.payload.contains("structuredContent")) {
        return res.payload["structuredContent"];
    }
    if (res.payload.contains("content") && res.payload["content"].is_array() && !res.payload["content"].empty()) {
        const auto& first = res.payload["content"][0];
        if (first.is_object() && first.contains("text") && first["text"].is_string()) {
            const auto parsed = Json::parse(first["text"].get_ref<const std::string&>(), nullptr, false);
            if (!parsed.is_discarded()) {
                return parsed;
            }
        }
    }
    return Json::object();
}

McpToolResult HandleWaitUntil(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (!args.contains("path") || !args["path"].is_string() || args["path"].get_ref<const std::string&>().empty()) {
        throw McpInvalidParamsError("wait_until requires a non-empty string 'path'");
    }

    std::string path;
    std::string toolName = "get_stats";
    Json toolArgs = Json::object();
    WaitPredicates pred{};
    std::uint32_t timeoutFrames = 600u;
    std::uint32_t pollInterval = 1u;
    std::optional<float> fixedDt;

    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "path") {
            path = argVal.get<std::string>();
        } else if (argKey == "tool") {
            toolName = ParseString(argVal, "wait_until 'tool' must be a string");
        } else if (argKey == "arguments") {
            if (!argVal.is_object()) {
                throw McpInvalidParamsError("wait_until 'arguments' must be an object");
            }
            toolArgs = argVal;
        } else if (argKey == "exists") {
            pred.exists = ParseBool(argVal, "wait_until 'exists' must be a boolean");
        } else if (argKey == "eq") {
            pred.eq = argVal;
        } else if (argKey == "ne") {
            pred.ne = argVal;
        } else if (argKey == "gt") {
            pred.gt = ParseFiniteDouble(argVal, "wait_until 'gt' must be a finite number");
        } else if (argKey == "gte") {
            pred.gte = ParseFiniteDouble(argVal, "wait_until 'gte' must be a finite number");
        } else if (argKey == "lt") {
            pred.lt = ParseFiniteDouble(argVal, "wait_until 'lt' must be a finite number");
        } else if (argKey == "lte") {
            pred.lte = ParseFiniteDouble(argVal, "wait_until 'lte' must be a finite number");
        } else if (argKey == "contains") {
            pred.contains = argVal;
        } else if (argKey == "epsilon") {
            const double eps = ParseFiniteDouble(argVal, "wait_until 'epsilon' must be a finite number");
            if (eps < 0.0) {
                throw McpInvalidParamsError("wait_until 'epsilon' must be >= 0");
            }
            pred.epsilon = eps;
        } else if (argKey == "timeout_frames") {
            timeoutFrames = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 6000,
                "wait_until 'timeout_frames' must be an integer", "wait_until 'timeout_frames' must be in 1..6000"));
        } else if (argKey == "poll_interval_frames") {
            pollInterval = static_cast<std::uint32_t>(ParseIntInRange(argVal, 1, 600,
                "wait_until 'poll_interval_frames' must be an integer",
                "wait_until 'poll_interval_frames' must be in 1..600"));
        } else if (argKey == "fixed_dt") {
            fixedDt = ParseFixedDt(argVal, "wait_until 'fixed_dt' must be a finite number");
        } else {
            throw McpInvalidParamsError("Unexpected argument for wait_until");
        }
    }

    if (!pred.HasAny()) {
        throw McpInvalidParamsError("wait_until requires at least one predicate (exists, eq, ne, gt, gte, lt, lte, contains)");
    }
    if (toolName == "wait_until" || toolName == "run_sequence" || toolName == "wait_frames" ||
        toolName == "step_frames" || toolName == "hold_key") {
        throw McpInvalidParamsError("wait_until cannot poll a blocking or recursive tool");
    }
    if (!ctx.registry.HasTool(toolName)) {
        throw McpInvalidParamsError("wait_until references unknown tool: " + toolName);
    }

    std::uint32_t waited = 0u;
    Json lastValue = nullptr;
    bool hadValue = false;

    while (!stop.stop_requested()) {
        const McpToolResult queryResult = ctx.registry.Dispatch(toolName, toolArgs, ctx, stop);
        if (queryResult.payload.value("isError", false)) {
            std::string errMsg = "wait_until query tool failed";
            if (queryResult.payload.contains("content") && !queryResult.payload["content"].empty()) {
                errMsg = queryResult.payload["content"][0].value("text", errMsg);
            }
            throw std::runtime_error(errMsg);
        }

        const Json doc = ExtractToolJsonPayload(queryResult);
        const Json* resolved = ResolveJsonPath(doc, path);
        hadValue = (resolved != nullptr);
        lastValue = resolved ? *resolved : Json(nullptr);

        if (pred.Matches(resolved)) {
            const McpSimulationSnapshot snap = ctx.sim.Snapshot();
            return McpToolResult::Json({
                {"matched", true},
                {"waitedFrames", waited},
                {"tool", toolName},
                {"path", path},
                {"value", std::move(lastValue)},
                {"simFrame", snap.simFrame},
                {"simTimeSeconds", snap.simTimeSeconds},
            });
        }

        if (waited >= timeoutFrames) {
            return McpToolResult::Error("wait_until timed out after " + std::to_string(waited) +
                " frame(s) waiting for '" + path + "' on tool '" + toolName + "' (last value: " +
                (hadValue ? lastValue.dump() : std::string("<missing>")) + ")");
        }

        const std::uint32_t step = std::min(pollInterval, timeoutFrames - waited);
        ctx.sim.WaitSimulationFrames(stop, step, fixedDt);
        waited += step;
    }

    throw std::runtime_error("MCP server stopped during wait_until");
}

struct NormalizedStep {
    std::string toolName;
    Json arguments = Json::object();
};

NormalizedStep ParseSequenceStep(const McpToolRegistry& registry, const Json& stepObj, std::size_t index) {
    if (!stepObj.is_object() || stepObj.empty()) {
        throw McpInvalidParamsError("run_sequence step " + std::to_string(index) + " must be a non-empty object");
    }

    // Explicit form: { "tool": "<name>", "arguments": { ... } } or { "name": "<name>", "arguments": { ... } }
    const bool hasToolKey = stepObj.contains("tool") && !registry.HasTool("tool");
    const bool hasNameKey = stepObj.contains("name") && !registry.HasTool("name");
    if (hasToolKey || hasNameKey) {
        const char* idKey = hasToolKey ? "tool" : "name";
        for (const auto& [k, _] : stepObj.items()) {
            if (k != idKey && k != "arguments") {
                throw McpInvalidParamsError("Unexpected key '" + k + "' in explicit run_sequence step " +
                    std::to_string(index));
            }
        }
        const std::string& name = ParseString(stepObj[idKey], "Explicit run_sequence step tool name must be a string");
        if (name == "run_sequence") {
            throw McpInvalidParamsError("Nested run_sequence is not allowed");
        }
        if (!registry.HasTool(name)) {
            throw McpInvalidParamsError("Unknown tool '" + name + "' in run_sequence step " + std::to_string(index));
        }
        Json args = Json::object();
        if (stepObj.contains("arguments")) {
            if (!stepObj["arguments"].is_object()) {
                throw McpInvalidParamsError("run_sequence step 'arguments' must be an object");
            }
            args = stepObj["arguments"];
        }
        return {name, std::move(args)};
    }

    // Shorthand form: match keys against registered tool names (order-independent!).
    std::string matchedTool;
    for (const auto& [k, _] : stepObj.items()) {
        if (k == "run_sequence") {
            throw McpInvalidParamsError("Nested run_sequence is not allowed");
        }
        if (registry.HasTool(k)) {
            if (!matchedTool.empty()) {
                throw McpInvalidParamsError("Ambiguous run_sequence step " + std::to_string(index) +
                    ": multiple tool names ('" + matchedTool + "', '" + k +
                    "'); use explicit {\"tool\": ..., \"arguments\": ...}");
            }
            matchedTool = k;
        }
    }
    if (matchedTool.empty()) {
        throw McpInvalidParamsError("Unknown tool in run_sequence step " + std::to_string(index));
    }

    const Json& primaryVal = stepObj[matchedTool];
    Json args = Json::object();
    if (primaryVal.is_object()) {
        args = primaryVal;
    } else if (primaryVal.is_boolean()) {
        if (!primaryVal.get<bool>()) {
            throw McpInvalidParamsError("Shorthand run_sequence step '" + matchedTool +
                "' boolean value must be true");
        }
    } else if (!primaryVal.is_null()) {
        const std::string primaryArgKey = registry.ResolveDefaultArgKey(matchedTool);
        args[primaryArgKey] = primaryVal;
    }

    for (const auto& [k, v] : stepObj.items()) {
        if (k == matchedTool) {
            continue;
        }
        if (args.contains(k)) {
            throw McpInvalidParamsError("Duplicate argument '" + k + "' in run_sequence step " + std::to_string(index));
        }
        args[k] = v;
    }

    return {std::move(matchedTool), std::move(args)};
}

McpToolResult HandleRunSequence(McpToolContext& ctx, const Json& args, std::stop_token stop) {
    if (!args.contains("steps") || !args["steps"].is_array() || args["steps"].empty()) {
        throw McpInvalidParamsError("run_sequence requires a non-empty 'steps' array");
    }

    bool deterministic = true;
    bool stopOnError = true;
    std::optional<float> fixedDt;
    for (const auto& [argKey, argVal] : args.items()) {
        if (argKey == "steps") {
            continue;
        } else if (argKey == "deterministic") {
            deterministic = ParseBool(argVal, "run_sequence 'deterministic' must be a boolean");
        } else if (argKey == "stop_on_error") {
            stopOnError = ParseBool(argVal, "run_sequence 'stop_on_error' must be a boolean");
        } else if (argKey == "fixed_dt") {
            fixedDt = ParseFixedDt(argVal, "run_sequence 'fixed_dt' must be a finite number");
        } else {
            throw McpInvalidParamsError("Unexpected argument for run_sequence");
        }
    }

    const auto& rawSteps = args["steps"];
    if (rawSteps.size() > 256u) {
        throw McpInvalidParamsError("run_sequence supports at most 256 steps");
    }

    // Validate and normalize every step up front before mutating simulation state.
    std::vector<NormalizedStep> steps;
    steps.reserve(rawSteps.size());
    for (std::size_t i = 0; i < rawSteps.size(); ++i) {
        steps.push_back(ParseSequenceStep(ctx.registry, rawSteps[i], i));
    }

    struct DeterministicGuard {
        McpSimulationControl& sim;
        bool active = false;
        DeterministicScopeState saved{};

        ~DeterministicGuard() {
            if (active) {
                sim.LeaveDeterministicScope(saved);
            }
        }
    } detGuard{ctx.sim};

    if (deterministic) {
        detGuard.saved = ctx.sim.EnterDeterministicScope(fixedDt);
        detGuard.active = true;
    }

    Json stepReports = Json::array();
    Json attachedImages = Json::array();
    bool anyError = false;
    std::size_t completedSteps = 0u;

    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (stop.stop_requested()) {
            throw std::runtime_error("MCP server stopped during run_sequence");
        }
        const auto& step = steps[i];
        Json report = {
            {"index", i},
            {"tool", step.toolName},
        };

        try {
            const McpToolResult res = ctx.registry.Dispatch(step.toolName, step.arguments, ctx, stop);
            const bool isErr = res.payload.value("isError", false);
            report["ok"] = !isErr;
            if (isErr) {
                anyError = true;
                std::string msg = "Step failed";
                if (res.payload.contains("content") && res.payload["content"].is_array() &&
                    !res.payload["content"].empty()) {
                    msg = res.payload["content"][0].value("text", msg);
                }
                report["error"] = std::move(msg);
            } else {
                ++completedSteps;
                if (res.payload.contains("structuredContent")) {
                    report["result"] = res.payload["structuredContent"];
                }
                if (res.payload.contains("content") && res.payload["content"].is_array()) {
                    Json textParts = Json::array();
                    Json imageIndices = Json::array();
                    for (const auto& block : res.payload["content"]) {
                        if (!block.is_object()) continue;
                        const std::string type = block.value("type", std::string{});
                        if (type == "image") {
                            imageIndices.push_back(attachedImages.size());
                            attachedImages.push_back(block);
                        } else if (type == "text" && !res.payload.contains("structuredContent")) {
                            textParts.push_back(block.value("text", std::string{}));
                        }
                    }
                    if (imageIndices.size() == 1u) {
                        report["imageIndex"] = imageIndices[0];
                    } else if (imageIndices.size() > 1u) {
                        report["imageIndices"] = std::move(imageIndices);
                    }
                    if (!res.payload.contains("structuredContent")) {
                        if (textParts.size() == 1u) {
                            report["result"] = std::move(textParts[0]);
                        } else if (!textParts.empty()) {
                            report["result"] = std::move(textParts);
                        }
                    }
                }
            }
        } catch (const McpInvalidParamsError&) {
            throw;
        } catch (const std::exception& err) {
            anyError = true;
            report["ok"] = false;
            report["error"] = err.what();
        }

        stepReports.push_back(std::move(report));
        if (anyError && stopOnError) {
            break;
        }
    }

    const McpSimulationSnapshot finalSnap = ctx.sim.Snapshot();
    Json summary = {
        {"completedSteps", completedSteps},
        {"totalSteps", steps.size()},
        {"deterministic", deterministic},
        {"simFrame", finalSnap.simFrame},
        {"simTimeSeconds", finalSnap.simTimeSeconds},
        {"steps", std::move(stepReports)},
    };

    McpToolResult out{};
    Json content = Json::array();
    content.push_back({{"type", "text"}, {"text", summary.dump()}});
    for (auto& img : attachedImages) {
        content.push_back(std::move(img));
    }
    out.payload = {
        {"content", std::move(content)},
        {"structuredContent", std::move(summary)},
    };
    if (anyError) {
        out.payload["isError"] = true;
    }
    return out;
}

} // namespace

void RegisterSimulationTools(McpToolRegistry& registry, McpToolContext& ctx) {
    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "pause",
            .description = "Pause game simulation updates while keeping rendering and MCP tools responsive",
            .inputSchema = {{"type", "object"}, {"additionalProperties", false}},
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token) {
            return HandlePause(ctx, args);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "resume",
            .description = "Resume game simulation updates",
            .inputSchema = {{"type", "object"}, {"additionalProperties", false}},
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token) {
            return HandleResume(ctx, args);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "step_frames",
            .description = "Execute exactly N simulation steps with a fixed dt (default 1/60s) and leave simulation paused",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6000}, {"default", 1}}},
                    {"fixed_dt", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"maximum", 0.25}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "count",
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleStepFrames(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "wait_frames",
            .description = "Wait deterministically for N simulation frames (automatically steps frames when paused)",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6000}, {"default", 1}}},
                    {"fixed_dt", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"maximum", 0.25}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "count",
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleWaitFrames(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "set_time_scale",
            .description = "Change simulation time scale and/or enable/disable fixed simulation timestep (fixed_dt)",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"scale", {{"type", "number"}, {"minimum", 0.0}, {"maximum", 100.0}}},
                    {"fixed_dt", {{"type", Json::array({"number", "null"})}, {"minimum", 0.0}, {"maximum", 0.25}}},
                }},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "scale",
        },
        [&ctx](const Json& args, std::stop_token) {
            return HandleSetTimeScale(ctx, args);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "set_random_seed",
            .description = "Set deterministic engine and game random seed and optionally reset visual clocks",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"seed", {{"type", "integer"}, {"minimum", 0}}},
                    {"reset_visual_clocks", {{"type", "boolean"}, {"default", true}}},
                }},
                {"required", Json::array({"seed"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
            .defaultArgKey = "seed",
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleSetRandomSeed(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "wait_until",
            .description = "Wait until a JSON path returned by get_stats (or a custom tool) satisfies a predicate",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"path", {{"type", "string"}, {"minLength", 1}}},
                    {"tool", {{"type", "string"}, {"default", "get_stats"}}},
                    {"arguments", {{"type", "object"}}},
                    {"exists", {{"type", "boolean"}}},
                    {"eq", Json::object()},
                    {"ne", Json::object()},
                    {"gt", {{"type", "number"}}},
                    {"gte", {{"type", "number"}}},
                    {"lt", {{"type", "number"}}},
                    {"lte", {{"type", "number"}}},
                    {"contains", Json::object()},
                    {"epsilon", {{"type", "number"}, {"minimum", 0.0}, {"default", 0.0}}},
                    {"timeout_frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6000}, {"default", 600}}},
                    {"poll_interval_frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", 600}, {"default", 1}}},
                    {"fixed_dt", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"maximum", 0.25}}},
                }},
                {"required", Json::array({"path"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleWaitUntil(ctx, args, stop);
        });

    registry.RegisterWorkerTool(
        McpToolSpec{
            .name = "run_sequence",
            .description = "Execute a reproducible sequence of MCP actions with simulation frozen between steps by default",
            .inputSchema = {
                {"type", "object"},
                {"properties", {
                    {"steps", {{"type", "array"}, {"items", {{"type", "object"}}}, {"minItems", 1}, {"maxItems", 256}}},
                    {"deterministic", {{"type", "boolean"}, {"default", true}}},
                    {"fixed_dt", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"maximum", 0.25}}},
                    {"stop_on_error", {{"type", "boolean"}, {"default", true}}},
                }},
                {"required", Json::array({"steps"})},
                {"additionalProperties", false},
            },
            .readOnly = false,
        },
        [&ctx](const Json& args, std::stop_token stop) {
            return HandleRunSequence(ctx, args, stop);
        });
}

} // namespace gck::detail_mcp
