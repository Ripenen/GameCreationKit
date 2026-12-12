#pragma once

#ifdef GCK_ENABLE_MCP

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace gck {
class GpuContext;
struct FramePixels;
}

namespace gck::detail_mcp {

struct CropRect {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct RawRgbaImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

// Captures rendered swapchain frames via GpuContext, encodes 24bpp PNG / Base64 via WIC,
// and stitches labeled debug contact sheets.
class McpFrameCapture final {
public:
    explicit McpFrameCapture(GpuContext& gpu) noexcept : gpu_(gpu) {}

    McpFrameCapture(const McpFrameCapture&) = delete;
    McpFrameCapture& operator=(const McpFrameCapture&) = delete;

    // Captures a frame as raw PNG bytes with optional crop & nearest integer scale (1..4).
    [[nodiscard]] std::vector<std::uint8_t> CapturePngBytes(std::stop_token stop, std::optional<CropRect> region,
        std::uint32_t scale, bool concurrentVideoRecording,
        std::uint32_t* outWidth = nullptr, std::uint32_t* outHeight = nullptr);

    // Captures a frame as Base64-encoded PNG (convenience wrapper over CapturePngBytes).
    [[nodiscard]] std::string CapturePngBase64(std::stop_token stop, std::optional<CropRect> region,
        std::uint32_t scale, bool concurrentVideoRecording);

    // Captures cropped & scaled RGBA8 pixels into CPU memory (used for grid contact sheets).
    [[nodiscard]] RawRgbaImage CaptureRawRgba(std::stop_token stop, std::optional<CropRect> region,
        std::uint32_t scale, bool concurrentVideoRecording);

    [[nodiscard]] static std::vector<std::uint8_t> EncodePngBytes(const FramePixels& pixels, std::uint32_t scale);
    [[nodiscard]] static std::string Base64Encode(std::span<const std::uint8_t> bytes);
    [[nodiscard]] static RawRgbaImage ComposeContactSheet(std::span<const RawRgbaImage> tiles,
        std::span<const std::string> labels, std::uint32_t columns = 0);

    [[nodiscard]] std::mutex& CaptureMutex() noexcept { return captureMutex_; }

private:
    GpuContext& gpu_;
    std::mutex captureMutex_;
    std::vector<std::uint8_t> scratchRows_;
};

} // namespace gck::detail_mcp

#endif // GCK_ENABLE_MCP
