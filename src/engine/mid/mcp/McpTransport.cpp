#include "mid/mcp/McpTransport.hpp"

#include "mid/mcp/McpJsonHelpers.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <algorithm>
#include <string>

namespace gck::detail_mcp {
namespace {

bool WriteResponse(HANDLE output, const nlohmann::json& response) {
    auto message = response.dump();
    message.push_back('\n');
    std::string_view remaining = message;
    while (!remaining.empty()) {
        const auto bytes = static_cast<DWORD>(std::min<std::size_t>(remaining.size(), 64u * 1024u));
        DWORD written = 0;
        if (!WriteFile(output, remaining.data(), bytes, &written, nullptr) || written == 0) {
            return false;
        }
        remaining.remove_prefix(written);
    }
    return true;
}

} // namespace

bool McpStdioTransport::IsPipeAttached() noexcept {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    return GetFileType(input) == FILE_TYPE_PIPE && GetFileType(output) == FILE_TYPE_PIPE;
}

void McpStdioTransport::Serve(std::stop_token stop, const LineHandler& handler) {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(output) != FILE_TYPE_PIPE) {
        return;
    }

    bool discardingOversized = false;
    std::string line;
    char buffer[4096];
    DWORD bytes = 0;
    while (!stop.stop_requested() && ReadFile(input, buffer, sizeof(buffer), &bytes, nullptr) && bytes != 0) {
        std::string_view chunk(buffer, bytes);
        while (!chunk.empty() && !stop.stop_requested()) {
            const auto end = chunk.find('\n');
            if (discardingOversized) {
                if (end == std::string_view::npos) {
                    break;
                }
                discardingOversized = false;
                line.clear();
                chunk.remove_prefix(end + 1);
                continue;
            }

            const std::size_t partLen = (end == std::string_view::npos) ? chunk.size() : end;
            if (line.size() + partLen > MaxLineBytes) {
                line.clear();
                if (!WriteResponse(output, JsonRpcError(nullptr, -32600, "MCP request exceeds 64 KiB"))) {
                    return;
                }
                if (end == std::string_view::npos) {
                    discardingOversized = true;
                    break;
                }
                chunk.remove_prefix(end + 1);
                continue;
            }

            line.append(chunk.substr(0, partLen));
            if (end == std::string_view::npos) {
                break;
            }
            const auto response = handler(line, stop);
            if (stop.stop_requested() || (!response.is_null() && !WriteResponse(output, response))) {
                return;
            }
            line.clear();
            chunk.remove_prefix(end + 1);
        }
    }
}

void McpStdioTransport::CancelBlockingIo(void* nativeThreadHandle) noexcept {
    if (!nativeThreadHandle) {
        return;
    }
    const auto thread = static_cast<HANDLE>(nativeThreadHandle);
    do {
        CancelSynchronousIo(thread);
    } while (WaitForSingleObject(thread, 10) == WAIT_TIMEOUT);
}

} // namespace gck::detail_mcp
