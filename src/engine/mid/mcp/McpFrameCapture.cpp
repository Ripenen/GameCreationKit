#include "mid/mcp/McpFrameCapture.hpp"

#include "low/GpuContext.hpp"

#include <windows.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>

namespace gck::detail_mcp {
namespace {

using Microsoft::WRL::ComPtr;

void CheckHr(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

struct ComApartment {
    bool initialized = false;

    ComApartment() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            initialized = true;
        } else if (hr != RPC_E_CHANGED_MODE) {
            CheckHr(hr, "Could not initialize COM");
        }
    }
    ~ComApartment() {
        if (initialized) {
            CoUninitialize();
        }
    }
};

std::string EncodePngBase64(const FramePixels& pixels, std::uint32_t scale) {
    const std::uint32_t outW = pixels.width * scale;
    const std::uint32_t outH = pixels.height * scale;

    const ComApartment apartment;
    ComPtr<IWICImagingFactory> factory;
    CheckHr(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
        "Could not create the WIC factory");
    ComPtr<IStream> stream;
    CheckHr(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "Could not allocate the PNG stream");
    ComPtr<IWICBitmapEncoder> encoder;
    CheckHr(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Could not create the PNG encoder");
    CheckHr(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Could not initialize the PNG encoder");
    ComPtr<IWICBitmapFrameEncode> frame;
    CheckHr(encoder->CreateNewFrame(&frame, nullptr), "Could not create the PNG frame");
    CheckHr(frame->Initialize(nullptr), "Could not initialize the PNG frame");
    CheckHr(frame->SetSize(outW, outH), "Could not set the PNG dimensions");

    GUID format = GUID_WICPixelFormat24bppBGR;
    CheckHr(frame->SetPixelFormat(&format), "Could not set the PNG pixel format");
    if (format != GUID_WICPixelFormat24bppBGR) {
        throw std::runtime_error("The PNG encoder did not accept BGR pixels");
    }

    constexpr std::uint32_t RowsPerBatch = 16;
    const std::uint32_t stride = outW * 3u;
    std::vector<BYTE> rows(static_cast<std::size_t>(stride) * std::min(RowsPerBatch, outH));
    for (std::uint32_t top = 0; top < outH; top += RowsPerBatch) {
        const std::uint32_t count = std::min(RowsPerBatch, outH - top);
        for (std::uint32_t row = 0; row < count; ++row) {
            const std::uint32_t sy = (top + row) / scale;
            const auto* rgbaRow = pixels.rgba + static_cast<std::size_t>(sy) * pixels.rowPitch;
            auto* bgr = rows.data() + static_cast<std::size_t>(row) * stride;
            if (scale == 1u) {
                const auto* rgba = rgbaRow;
                for (std::uint32_t x = 0; x < outW; ++x, rgba += 4, bgr += 3) {
                    bgr[0] = rgba[2];
                    bgr[1] = rgba[1];
                    bgr[2] = rgba[0];
                }
            } else {
                for (std::uint32_t x = 0; x < outW; ++x, bgr += 3) {
                    const std::uint32_t sx = x / scale;
                    const auto* rgba = rgbaRow + static_cast<std::size_t>(sx) * 4u;
                    bgr[0] = rgba[2];
                    bgr[1] = rgba[1];
                    bgr[2] = rgba[0];
                }
            }
        }
        CheckHr(frame->WritePixels(count, stride, count * stride, rows.data()), "Could not encode PNG pixels");
    }
    CheckHr(frame->Commit(), "Could not commit the PNG frame");
    CheckHr(encoder->Commit(), "Could not finalize the PNG");

    STATSTG stats{};
    CheckHr(stream->Stat(&stats, STATFLAG_NONAME), "Could not get the PNG size");
    if (stats.cbSize.QuadPart > std::numeric_limits<DWORD>::max()) {
        throw std::runtime_error("Encoded PNG is too large");
    }
    HGLOBAL memory = nullptr;
    CheckHr(GetHGlobalFromStream(stream.Get(), &memory), "Could not access the PNG stream");
    const auto unlock = [memory](const BYTE*) { GlobalUnlock(memory); };
    const std::unique_ptr<const BYTE, decltype(unlock)> png(static_cast<const BYTE*>(GlobalLock(memory)), unlock);
    if (!png) {
        throw std::runtime_error("Could not read the PNG stream");
    }

    const auto pngSize = static_cast<DWORD>(stats.cbSize.QuadPart);
    constexpr DWORD Flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD size = 0;
    if (!CryptBinaryToStringA(png.get(), pngSize, Flags, nullptr, &size)) {
        throw std::runtime_error("Could not calculate base64 size");
    }
    std::string base64(size, '\0');
    if (!CryptBinaryToStringA(png.get(), pngSize, Flags, base64.data(), &size)) {
        throw std::runtime_error("Could not encode the PNG as base64");
    }
    base64.resize(size);
    return base64;
}

} // namespace

std::string McpFrameCapture::CapturePngBase64(std::stop_token stop, std::optional<CropRect> region,
    std::uint32_t scale, bool concurrentVideoRecording) {
    std::string image;
    FramePixels snapshot{};
    {
        std::unique_lock<std::mutex> lock(captureMutex_, std::defer_lock);
        if (concurrentVideoRecording) {
            lock.lock();
        }
        gpu_.CaptureFrame(stop, [&](const FramePixels& pixels) {
            if (!pixels.width || !pixels.height) {
                throw std::runtime_error("Captured frame has zero dimensions");
            }
            snapshot = pixels;
            if (region) {
                const auto x = std::min(region->x, pixels.width - 1u);
                const auto y = std::min(region->y, pixels.height - 1u);
                snapshot.rgba += static_cast<std::size_t>(y) * pixels.rowPitch + x * 4u;
                snapshot.width = std::min(region->width, pixels.width - x);
                snapshot.height = std::min(region->height, pixels.height - y);
            }
            if (!concurrentVideoRecording) {
                image = EncodePngBase64(snapshot, scale);
                return;
            }
            const auto stride = snapshot.width * 4u;
            scratchRows_.resize(static_cast<std::size_t>(stride) * snapshot.height);
            for (std::size_t row = 0; row < snapshot.height; ++row) {
                std::memcpy(scratchRows_.data() + row * stride, snapshot.rgba + row * snapshot.rowPitch, stride);
            }
            snapshot.rgba = scratchRows_.data();
            snapshot.rowPitch = stride;
        });
    }
    if (concurrentVideoRecording) {
        image = EncodePngBase64(snapshot, scale);
    }
    return image;
}

} // namespace gck::detail_mcp
