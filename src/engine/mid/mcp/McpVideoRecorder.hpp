#pragma once

#include <cstdint>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

namespace gck {

class GpuContext;

struct VideoRecordOptions {
    std::string outputPath;
    std::uint32_t fps = 20u;
    std::uint32_t scale = 2u;
    float maxSeconds = 30.0f;
};

struct VideoRecordStats {
    bool recording = false;
    std::string outputPath;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t fps = 0u;
    std::uint64_t frames = 0u;
    double durationSeconds = 0.0;
    std::uint64_t fileBytes = 0u;
    std::string lastError;
};

// Lightweight Windows Media Foundation H.264 MP4 recorder for live MCP gameplay verification.
class McpVideoRecorder final {
public:
    McpVideoRecorder() = default;
    ~McpVideoRecorder();

    McpVideoRecorder(const McpVideoRecorder&) = delete;
    McpVideoRecorder& operator=(const McpVideoRecorder&) = delete;

    void Start(GpuContext& gpu, std::mutex& captureMutex, const VideoRecordOptions& options);
    VideoRecordStats Stop();
    [[nodiscard]] VideoRecordStats Status() const;
    [[nodiscard]] bool IsRecording() const {
        const std::lock_guard lock(stateMutex_);
        return stats_.recording;
    }

private:
    void RecordLoop(std::stop_token stop, GpuContext& gpu, std::mutex& captureMutex, VideoRecordOptions options);

    mutable std::mutex stateMutex_;
    VideoRecordStats stats_{};
    std::jthread worker_;
};

} // namespace gck
