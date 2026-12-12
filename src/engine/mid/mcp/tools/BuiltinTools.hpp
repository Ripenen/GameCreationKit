#pragma once

#ifdef GCK_ENABLE_MCP

#include "mid/mcp/McpToolContext.hpp"
#include "mid/mcp/McpToolRegistry.hpp"

namespace gck::detail_mcp {

void RegisterInputTools(McpToolRegistry& registry, McpToolContext& ctx);
void RegisterCameraTools(McpToolRegistry& registry, McpToolContext& ctx);
void RegisterSceneTools(McpToolRegistry& registry, McpToolContext& ctx);
void RegisterRenderTools(McpToolRegistry& registry, McpToolContext& ctx);
void RegisterProfilerTools(McpToolRegistry& registry, McpToolContext& ctx);
void RegisterSimulationTools(McpToolRegistry& registry, McpToolContext& ctx);

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
