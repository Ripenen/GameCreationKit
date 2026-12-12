#pragma once

#ifdef GCK_ENABLE_MCP

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <functional>
#include <stop_token>
#include <string_view>

namespace gck::detail_mcp {

// Line-delimited JSON-RPC stdio pipe transport for the MCP server (Win32 HANDLEs).
class McpStdioTransport final {
public:
    static constexpr std::size_t MaxLineBytes = 64u * 1024u;

    using LineHandler = std::function<nlohmann::json(std::string_view line, std::stop_token stop)>;

    // Returns true if stdin and stdout are connected to pipes (eligible for MCP stdio transport).
    [[nodiscard]] static bool IsPipeAttached() noexcept;

    // Reads newline-delimited messages from stdin, calls handler, and writes non-null JSON responses to stdout.
    static void Serve(std::stop_token stop, const LineHandler& handler);

    // Cancels blocking synchronous ReadFile on the given native Win32 thread handle.
    static void CancelBlockingIo(void* nativeThreadHandle) noexcept;
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
