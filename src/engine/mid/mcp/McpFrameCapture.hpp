#pragma once

#ifdef GCK_ENABLE_MCP

#include <cstdint>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace gck {
class GpuContext;
}

namespace gck::detail_mcp {

struct CropRect {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// Captures the rendered swapchain frame via GpuContext and encodes it as Base64 24bpp PNG via WIC.
class McpFrameCapture final {
public:
    explicit McpFrameCapture(GpuContext& gpu) noexcept : gpu_(gpu) {}

    McpFrameCapture(const McpFrameCapture&) = delete;
    McpFrameCapture& operator=(const McpFrameCapture&) = delete;

    // Captures a frame with optional crop & nearest integer scale (1..4).
    // When concurrentVideoRecording is true, copies the cropped pixels and releases captureMutex before WIC encoding.
    [[nodiscard]] std::string CapturePngBase64(std::stop_token stop, std::optional<CropRect> region,
        std::uint32_t scale, bool concurrentVideoRecording);

    [[nodiscard]] std::mutex& CaptureMutex() noexcept { return captureMutex_; }

private:
    GpuContext& gpu_;
    std::mutex captureMutex_;
    std::vector<std::uint8_t> scratchRows_;
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
