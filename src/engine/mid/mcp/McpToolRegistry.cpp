#include "mid/mcp/McpToolRegistry.hpp"

#include "core/StringHash.hpp"
#include "mid/mcp/McpToolContext.hpp"

#include <functional>
#include <shared_mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gck {
namespace {

using Json = nlohmann::json;

std::string InferDefaultArgKey(const McpToolSpec& spec) {
    if (!spec.defaultArgKey.empty()) {
        return spec.defaultArgKey;
    }
    if (spec.inputSchema.is_object()) {
        if (spec.inputSchema.contains("required") && spec.inputSchema["required"].is_array() &&
            spec.inputSchema["required"].size() == 1u && spec.inputSchema["required"][0].is_string()) {
            return spec.inputSchema["required"][0].get<std::string>();
        }
        if (spec.inputSchema.contains("properties") && spec.inputSchema["properties"].is_object() &&
            spec.inputSchema["properties"].size() == 1u) {
            return spec.inputSchema["properties"].begin().key();
        }
    }
    return "value";
}

} // namespace

McpToolResult McpToolResult::Text(std::string text) {
    McpToolResult out{};
    out.payload = {
        {"content", Json::array({{{"type", "text"}, {"text", std::move(text)}}})},
    };
    return out;
}

McpToolResult McpToolResult::Json(nlohmann::json data) {
    McpToolResult out{};
    out.payload = {
        {"content", Json::array({{{"type", "text"}, {"text", data.dump()}}})},
        {"structuredContent", std::move(data)},
    };
    return out;
}

McpToolResult McpToolResult::ImagePngBase64(std::string base64Png) {
    McpToolResult out{};
    out.payload = {
        {"content", Json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", std::move(base64Png)}}})},
    };
    return out;
}

McpToolResult McpToolResult::Error(std::string message) {
    McpToolResult out{};
    out.payload = {
        {"isError", true},
        {"content", Json::array({{{"type", "text"}, {"text", std::move(message)}}})},
    };
    return out;
}

struct McpToolRegistry::Impl {
    struct Entry {
        McpToolSpec spec;
        std::string resolvedDefaultArgKey;
        McpGameToolHandler gameHandler;
        detail_mcp::McpWorkerToolHandler workerHandler;
        bool active = true;
    };

    mutable std::shared_mutex mutex;
    std::vector<std::shared_ptr<Entry>> entries;
    std::unordered_map<std::string, std::size_t, TransparentStringHash, std::equal_to<>> byName;

    void InsertLocked(McpToolSpec spec, McpGameToolHandler gameHandler,
        detail_mcp::McpWorkerToolHandler workerHandler) {
        if (spec.name.empty()) {
            throw std::invalid_argument("MCP tool name cannot be empty");
        }
        if (!gameHandler && !workerHandler) {
            throw std::invalid_argument("MCP tool handler cannot be empty");
        }
        if (byName.contains(spec.name)) {
            throw std::invalid_argument("Duplicate MCP tool registration: " + spec.name);
        }
        if (!spec.inputSchema.is_object()) {
            spec.inputSchema = {{"type", "object"}, {"additionalProperties", true}};
        }

        std::string resolvedKey = InferDefaultArgKey(spec);
        const std::size_t index = entries.size();
        const std::string keyCopy = spec.name;
        entries.push_back(std::make_shared<Entry>(Entry{
            .spec = std::move(spec),
            .resolvedDefaultArgKey = std::move(resolvedKey),
            .gameHandler = std::move(gameHandler),
            .workerHandler = std::move(workerHandler),
            .active = true,
        }));
        byName.emplace(keyCopy, index);
    }
};

McpToolRegistry::McpToolRegistry() : impl_(std::make_unique<Impl>()) {}
McpToolRegistry::~McpToolRegistry() = default;

void McpToolRegistry::Register(McpToolSpec spec, McpGameToolHandler handler) {
    const std::unique_lock<std::shared_mutex> lock(impl_->mutex);
    impl_->InsertLocked(std::move(spec), std::move(handler), nullptr);
}

void McpToolRegistry::Register(std::string name, McpGameToolHandler handler, std::string description,
    nlohmann::json inputSchema, bool readOnly, std::string defaultArgKey) {
    McpToolSpec spec{
        .name = std::move(name),
        .description = std::move(description),
        .inputSchema = std::move(inputSchema),
        .readOnly = readOnly,
        .defaultArgKey = std::move(defaultArgKey),
    };
    Register(std::move(spec), std::move(handler));
}

void McpToolRegistry::RegisterJson(McpToolSpec spec, McpSimpleJsonHandler handler) {
    if (!handler) {
        throw std::invalid_argument("MCP JSON tool handler cannot be empty");
    }
    Register(std::move(spec), [fn = std::move(handler)](EngineContextView engine, const nlohmann::json& args) {
        return McpToolResult::Json(fn(engine, args));
    });
}

void McpToolRegistry::RegisterJson(std::string name, McpSimpleJsonHandler handler, std::string description,
    nlohmann::json inputSchema, bool readOnly, std::string defaultArgKey) {
    McpToolSpec spec{
        .name = std::move(name),
        .description = std::move(description),
        .inputSchema = std::move(inputSchema),
        .readOnly = readOnly,
        .defaultArgKey = std::move(defaultArgKey),
    };
    RegisterJson(std::move(spec), std::move(handler));
}

void McpToolRegistry::RegisterWorkerTool(McpToolSpec spec, detail_mcp::McpWorkerToolHandler handler) {
    const std::unique_lock<std::shared_mutex> lock(impl_->mutex);
    impl_->InsertLocked(std::move(spec), nullptr, std::move(handler));
}

bool McpToolRegistry::HasTool(std::string_view name) const {
    const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return impl_->byName.find(name) != impl_->byName.end();
}

bool McpToolRegistry::Unregister(std::string_view name) {
    const std::unique_lock<std::shared_mutex> lock(impl_->mutex);
    const auto it = impl_->byName.find(name);
    if (it == impl_->byName.end()) {
        return false;
    }
    impl_->entries[it->second].reset();
    impl_->byName.erase(it);
    return true;
}

std::size_t McpToolRegistry::ToolCount() const {
    const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    return impl_->byName.size();
}

nlohmann::json McpToolRegistry::BuildToolListJson() const {
    const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    Json tools = Json::array();
    for (const auto& entry : impl_->entries) {
        if (!entry || !entry->active) {
            continue;
        }
        Json tool = {
            {"name", entry->spec.name},
            {"description", entry->spec.description},
            {"inputSchema", entry->spec.inputSchema},
        };
        if (entry->spec.readOnly) {
            tool["annotations"] = {{"readOnlyHint", true}};
        }
        tools.push_back(std::move(tool));
    }
    return tools;
}

std::string McpToolRegistry::ResolveDefaultArgKey(std::string_view name) const {
    const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    const auto it = impl_->byName.find(name);
    if (it == impl_->byName.end() || !impl_->entries[it->second]) {
        return "value";
    }
    return impl_->entries[it->second]->resolvedDefaultArgKey;
}

bool McpToolRegistry::IsReadOnly(std::string_view name) const {
    const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
    const auto it = impl_->byName.find(name);
    if (it == impl_->byName.end() || !impl_->entries[it->second]) {
        return false;
    }
    return impl_->entries[it->second]->spec.readOnly;
}

McpToolResult McpToolRegistry::Dispatch(std::string_view name, const nlohmann::json& args,
    detail_mcp::McpToolContext& ctx, std::stop_token stop) const {
    std::shared_ptr<const Impl::Entry> entry;
    {
        const std::shared_lock<std::shared_mutex> lock(impl_->mutex);
        const auto it = impl_->byName.find(name);
        if (it == impl_->byName.end()) {
            throw McpInvalidParamsError("Unknown tool");
        }
        entry = impl_->entries[it->second];
    }

    McpToolResult result{};
    if (entry && entry->workerHandler) {
        result = entry->workerHandler(args, stop);
    } else if (entry && entry->gameHandler) {
        ctx.queue.RunOnMainThread(stop, [&](EngineContextView engine, IGame&) {
            result = entry->gameHandler(engine, args);
        });
    } else {
        throw McpInvalidParamsError("Unknown tool");
    }

    if (!result.payload.is_object() || !result.payload.contains("content")) {
        return McpToolResult::Text("OK");
    }
    return result;
}

} // namespace gck
