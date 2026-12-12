#pragma once

#ifdef GCK_ENABLE_MCP

#include "Export.hpp"
#include "GameApi.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>

namespace gck {

// Throw from any MCP tool handler to report JSON-RPC -32602 (Invalid params).
// Any other std::exception becomes a tool execution error (isError=true).
class McpInvalidParamsError final : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

// Standardized MCP tool response payload.
struct McpToolResult {
    nlohmann::json payload = nlohmann::json::object();

    GCK_ENGINE_API static McpToolResult Text(std::string text);
    GCK_ENGINE_API static McpToolResult Json(nlohmann::json data);
    GCK_ENGINE_API static McpToolResult ImagePngBase64(std::string base64Png);
    GCK_ENGINE_API static McpToolResult Error(std::string message);
};

// Main-thread game tool handler (dispatched safely on the engine main thread).
using McpGameToolHandler = std::function<McpToolResult(EngineContextView engine, const nlohmann::json& args)>;

// Convenience main-thread game tool handler returning structured JSON directly.
using McpSimpleJsonHandler = std::function<nlohmann::json(EngineContextView engine, const nlohmann::json& args)>;

struct McpToolSpec {
    std::string name;
    std::string description;
    nlohmann::json inputSchema = {
        {"type", "object"},
        {"additionalProperties", true},
    };
    bool readOnly = false;
    // Optional primary parameter name used by run_sequence scalar shorthand, e.g. {"load_level": "Tavern"}.
    // When empty, inferred from a single required/declared property in inputSchema, falling back to "value".
    std::string defaultArgKey;
};

namespace detail_mcp {
class McpToolContext;
using McpWorkerToolHandler = std::function<McpToolResult(const nlohmann::json& args, std::stop_token stop)>;
} // namespace detail_mcp

// Registry of engine and game-specific MCP tools. Games register custom commands in IGame::RegisterMcpTools().
class McpToolRegistry final {
public:
    GCK_ENGINE_API McpToolRegistry();
    GCK_ENGINE_API ~McpToolRegistry();

    McpToolRegistry(const McpToolRegistry&) = delete;
    McpToolRegistry& operator=(const McpToolRegistry&) = delete;

    GCK_ENGINE_API void Register(McpToolSpec spec, McpGameToolHandler handler);
    GCK_ENGINE_API void Register(std::string name, McpGameToolHandler handler,
        std::string description = {},
        nlohmann::json inputSchema = {{"type", "object"}, {"additionalProperties", true}},
        bool readOnly = false,
        std::string defaultArgKey = {});
    GCK_ENGINE_API void RegisterJson(McpToolSpec spec, McpSimpleJsonHandler handler);
    GCK_ENGINE_API void RegisterJson(std::string name, McpSimpleJsonHandler handler,
        std::string description = {},
        nlohmann::json inputSchema = {{"type", "object"}, {"additionalProperties", true}},
        bool readOnly = false,
        std::string defaultArgKey = {});

    [[nodiscard]] GCK_ENGINE_API bool HasTool(std::string_view name) const;
    GCK_ENGINE_API bool Unregister(std::string_view name);
    [[nodiscard]] GCK_ENGINE_API std::size_t ToolCount() const;

    // Engine-internal registration & dispatch (not part of the game-facing contract).
    void RegisterWorkerTool(McpToolSpec spec, detail_mcp::McpWorkerToolHandler handler);
    [[nodiscard]] nlohmann::json BuildToolListJson() const;
    [[nodiscard]] std::string ResolveDefaultArgKey(std::string_view name) const;
    [[nodiscard]] bool IsReadOnly(std::string_view name) const;
    [[nodiscard]] McpToolResult Dispatch(std::string_view name, const nlohmann::json& args,
        detail_mcp::McpToolContext& ctx, std::stop_token stop) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gck

#endif // GCK_ENABLE_MCP
