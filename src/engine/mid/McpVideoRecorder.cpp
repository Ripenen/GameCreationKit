#include "mid/McpVideoRecorder.hpp"

#include "low/GpuContext.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace gck {
namespace {

using Microsoft::WRL::ComPtr;

void CheckHr(HRESULT hr, const char* op) {
    if (FAILED(hr)) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", op, static_cast<unsigned long>(hr));
        throw std::runtime_error(buf);
    }
}

struct ScopedMf {
    bool comInit = false;
    bool mfInit = false;

    ScopedMf() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(comHr)) {
            comInit = true;
        } else if (comHr != RPC_E_CHANGED_MODE) {
            CheckHr(comHr, "CoInitializeEx failed");
        }
        CheckHr(MFStartup(MF_VERSION), "MFStartup failed");
        mfInit = true;
    }

    ~ScopedMf() {
        if (mfInit) {
            MFShutdown();
        }
        if (comInit) {
            CoUninitialize();
        }
    }
};

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) {
        throw std::runtime_error("Invalid UTF-8 output path");
    }
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

void DownscaleRgbaToTopDownBgrx(const FramePixels& src, std::uint32_t scale,
    std::uint32_t dstW, std::uint32_t dstH, std::vector<std::uint8_t>& dst) {
    dst.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u);
    const std::uint32_t s = std::max(1u, scale);
    const std::uint32_t area = s * s;

    for (std::uint32_t y = 0; y < dstH; ++y) {
        std::uint8_t* dstRow = dst.data() + static_cast<std::size_t>(y) * dstW * 4u;
        const std::uint32_t sy0 = y * s;
        if (s == 1u) {
            const std::uint8_t* srcRow = src.rgba + static_cast<std::size_t>(sy0) * src.rowPitch;
            for (std::uint32_t x = 0; x < dstW; ++x) {
                const std::size_t o = static_cast<std::size_t>(x) * 4u;
                dstRow[o + 0] = srcRow[o + 2];
                dstRow[o + 1] = srcRow[o + 1];
                dstRow[o + 2] = srcRow[o + 0];
                dstRow[o + 3] = 255u;
            }
        } else {
            for (std::uint32_t x = 0; x < dstW; ++x) {
                std::uint32_t r = 0u, g = 0u, b = 0u;
                const std::uint32_t sx0 = x * s;
                for (std::uint32_t dy = 0; dy < s; ++dy) {
                    const std::uint8_t* srcRow = src.rgba + static_cast<std::size_t>(sy0 + dy) * src.rowPitch;
                    for (std::uint32_t dx = 0; dx < s; ++dx) {
                        const std::size_t so = static_cast<std::size_t>(sx0 + dx) * 4u;
                        r += srcRow[so + 0];
                        g += srcRow[so + 1];
                        b += srcRow[so + 2];
                    }
                }
                const std::size_t o = static_cast<std::size_t>(x) * 4u;
                dstRow[o + 0] = static_cast<std::uint8_t>(b / area);
                dstRow[o + 1] = static_cast<std::uint8_t>(g / area);
                dstRow[o + 2] = static_cast<std::uint8_t>(r / area);
                dstRow[o + 3] = 255u;
            }
        }
    }
}

void InitSinkWriter(const std::wstring& pathW, std::uint32_t width, std::uint32_t height, std::uint32_t fps,
    ComPtr<IMFSinkWriter>& outWriter, DWORD& outStreamIdx) {
    ComPtr<IMFAttributes> attrs;
    CheckHr(MFCreateAttributes(&attrs, 2), "MFCreateAttributes failed");
    CheckHr(attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE), "Set hardware transforms failed");

    CheckHr(MFCreateSinkWriterFromURL(pathW.c_str(), nullptr, attrs.Get(), &outWriter),
        "MFCreateSinkWriterFromURL failed");

    ComPtr<IMFMediaType> outType;
    CheckHr(MFCreateMediaType(&outType), "MFCreateMediaType(out) failed");
    CheckHr(outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set out major type failed");
    CheckHr(outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264), "Set H264 subtype failed");
    const UINT32 bitrate = std::clamp<UINT32>(width * height * fps / 2u, 1'500'000u, 12'000'000u);
    CheckHr(outType->SetUINT32(MF_MT_AVG_BITRATE, bitrate), "Set bitrate failed");
    CheckHr(outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Set progressive failed");
    CheckHr(MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, width, height), "Set out frame size failed");
    CheckHr(MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps, 1u), "Set out frame rate failed");
    CheckHr(MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u), "Set out aspect failed");
    CheckHr(outWriter->AddStream(outType.Get(), &outStreamIdx), "SinkWriter AddStream failed");

    ComPtr<IMFMediaType> inType;
    CheckHr(MFCreateMediaType(&inType), "MFCreateMediaType(in) failed");
    CheckHr(inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set in major type failed");
    CheckHr(inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32), "Set RGB32 subtype failed");
    CheckHr(inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Set in progressive failed");
    CheckHr(inType->SetUINT32(MF_MT_DEFAULT_STRIDE, width * 4u), "Set top-down stride failed");
    CheckHr(MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width, height), "Set in frame size failed");
    CheckHr(MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps, 1u), "Set in frame rate failed");
    CheckHr(MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u), "Set in aspect failed");
    CheckHr(outWriter->SetInputMediaType(outStreamIdx, inType.Get(), nullptr), "SetInputMediaType failed");

    CheckHr(outWriter->BeginWriting(), "SinkWriter BeginWriting failed");
}

void WriteVideoFrame(IMFSinkWriter* writer, DWORD streamIdx, const std::vector<std::uint8_t>& bgrx,
    LONGLONG sampleTime100ns, LONGLONG duration100ns) {
    const DWORD byteCount = static_cast<DWORD>(bgrx.size());
    ComPtr<IMFMediaBuffer> buffer;
    CheckHr(MFCreateMemoryBuffer(byteCount, &buffer), "MFCreateMemoryBuffer failed");

    BYTE* dst = nullptr;
    CheckHr(buffer->Lock(&dst, nullptr, nullptr), "IMFMediaBuffer::Lock failed");
    std::memcpy(dst, bgrx.data(), byteCount);
    CheckHr(buffer->Unlock(), "IMFMediaBuffer::Unlock failed");
    CheckHr(buffer->SetCurrentLength(byteCount), "IMFMediaBuffer::SetCurrentLength failed");

    ComPtr<IMFSample> sample;
    CheckHr(MFCreateSample(&sample), "MFCreateSample failed");
    CheckHr(sample->AddBuffer(buffer.Get()), "IMFSample::AddBuffer failed");
    CheckHr(sample->SetSampleTime(sampleTime100ns), "IMFSample::SetSampleTime failed");
    CheckHr(sample->SetSampleDuration(duration100ns), "IMFSample::SetSampleDuration failed");
    CheckHr(writer->WriteSample(streamIdx, sample.Get()), "IMFSinkWriter::WriteSample failed");
}

} // namespace

McpVideoRecorder::~McpVideoRecorder() {
    try {
        Stop();
    } catch (...) {
    }
}

void McpVideoRecorder::Start(GpuContext& gpu, std::mutex& captureMutex, const VideoRecordOptions& options) {
    if (worker_.joinable()) {
        const auto st = Status();
        if (st.recording) {
            throw std::runtime_error("Video recording is already in progress");
        }
        worker_.join();
    }
    if (options.outputPath.empty()) {
        throw std::runtime_error("record_video requires a non-empty 'output_path'");
    }

    const std::filesystem::path outPath(Utf8ToWide(options.outputPath));
    if (outPath.has_parent_path()) {
        std::filesystem::create_directories(outPath.parent_path());
    }

    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        stats_ = {};
        stats_.recording = true;
        stats_.outputPath = options.outputPath;
        stats_.fps = std::clamp(options.fps, 5u, 60u);
    }

    worker_ = std::jthread([this, &gpu, &captureMutex, opts = options](std::stop_token stop) {
        RecordLoop(stop, gpu, captureMutex, opts);
    });
}

VideoRecordStats McpVideoRecorder::Stop() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    return Status();
}

VideoRecordStats McpVideoRecorder::Status() const {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return stats_;
}

void McpVideoRecorder::RecordLoop(std::stop_token stop, GpuContext& gpu, std::mutex& captureMutex,
    VideoRecordOptions options) {
    const std::uint32_t fps = std::clamp(options.fps, 5u, 60u);
    const std::uint32_t scale = std::clamp(options.scale, 1u, 4u);
    const double maxSeconds = std::clamp<double>(options.maxSeconds, 1.0, 120.0);
    const LONGLONG frameDuration100ns = 10'000'000LL / static_cast<LONGLONG>(fps);
    const auto framePeriod = std::chrono::microseconds(1'000'000LL / static_cast<long long>(fps));

    ComPtr<IMFSinkWriter> writer;
    DWORD streamIdx = 0;
    std::uint32_t outW = 0;
    std::uint32_t outH = 0;
    std::uint64_t framesWritten = 0;
    std::vector<std::uint8_t> bgrx;
    std::string errorMsg;

    const auto startClock = std::chrono::steady_clock::now();
    auto nextTick = startClock;

    try {
        ScopedMf mf;
        const std::wstring pathW = Utf8ToWide(options.outputPath);

        while (!stop.stop_requested()) {
            const auto now = std::chrono::steady_clock::now();
            const double elapsedSec = std::chrono::duration<double>(now - startClock).count();
            if (elapsedSec >= maxSeconds) {
                break;
            }

            {
                const std::lock_guard<std::mutex> capLock(captureMutex);
                gpu.CaptureFrame(stop, [&](const FramePixels& pixels) {
                    if (!writer) {
                        outW = std::max(2u, (pixels.width / scale) & ~1u);
                        outH = std::max(2u, (pixels.height / scale) & ~1u);
                        InitSinkWriter(pathW, outW, outH, fps, writer, streamIdx);
                        const std::lock_guard<std::mutex> lock(stateMutex_);
                        stats_.width = outW;
                        stats_.height = outH;
                    }
                    if (pixels.width / scale >= outW && pixels.height / scale >= outH) {
                        DownscaleRgbaToTopDownBgrx(pixels, scale, outW, outH, bgrx);
                    }
                });
            }

            if (stop.stop_requested()) {
                break;
            }
            if (writer && !bgrx.empty()) {
                const LONGLONG pts100ns = static_cast<LONGLONG>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - startClock).count() / 100LL);
                WriteVideoFrame(writer.Get(), streamIdx, bgrx, pts100ns, frameDuration100ns);
                ++framesWritten;
                const std::lock_guard<std::mutex> lock(stateMutex_);
                stats_.frames = framesWritten;
                stats_.durationSeconds = static_cast<double>(pts100ns + frameDuration100ns) / 1e7;
            }

            nextTick += framePeriod;
            const auto after = std::chrono::steady_clock::now();
            if (nextTick < after) {
                nextTick = after;
            }
            while (!stop.stop_requested() && std::chrono::steady_clock::now() < nextTick) {
                const auto remain = std::chrono::duration_cast<std::chrono::milliseconds>(
                    nextTick - std::chrono::steady_clock::now());
                const auto slice = std::min(remain, std::chrono::milliseconds(10));
                if (slice.count() > 0) {
                    std::this_thread::sleep_for(slice);
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }

        if (writer && framesWritten > 0) {
            CheckHr(writer->Finalize(), "IMFSinkWriter::Finalize failed");
        }
    } catch (const std::exception& ex) {
        errorMsg = ex.what();
    }

    writer.Reset();

    std::uint64_t bytes = 0;
    std::error_code ec;
    const std::filesystem::path p(Utf8ToWide(options.outputPath));
    if (std::filesystem::exists(p, ec)) {
        bytes = std::filesystem::file_size(p, ec);
    }

    const std::lock_guard<std::mutex> lock(stateMutex_);
    stats_.recording = false;
    stats_.frames = framesWritten;
    stats_.fileBytes = bytes;
    if (!errorMsg.empty()) {
        stats_.lastError = std::move(errorMsg);
    }
}

} // namespace gck
