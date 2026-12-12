#include "mid/mcp/McpFrameCapture.hpp"

#include "low/GpuContext.hpp"

#include <windows.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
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

// Compact 5x7 uppercase bitmap font (A-Z, 0-9, '_') for legible debug contact-sheet tile labels.
std::array<std::uint8_t, 7> LookupGlyph5x7(char ch) noexcept {
    if (ch >= 'a' && ch <= 'z') {
        ch = static_cast<char>(ch - 'a' + 'A');
    }
    switch (ch) {
    case 'A': return {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    case 'B': return {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
    case 'C': return {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    case 'D': return {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C};
    case 'E': return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
    case 'F': return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
    case 'G': return {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F};
    case 'H': return {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    case 'I': return {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
    case 'J': return {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C};
    case 'K': return {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11};
    case 'L': return {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
    case 'M': return {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11};
    case 'N': return {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
    case 'O': return {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    case 'P': return {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
    case 'Q': return {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D};
    case 'R': return {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
    case 'S': return {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
    case 'T': return {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
    case 'U': return {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    case 'V': return {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04};
    case 'W': return {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11};
    case 'X': return {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11};
    case 'Y': return {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
    case 'Z': return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F};
    case '0': return {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
    case '1': return {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
    case '2': return {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F};
    case '3': return {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E};
    case '4': return {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
    case '5': return {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E};
    case '6': return {0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E};
    case '7': return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
    case '8': return {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E};
    case '9': return {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E};
    case '_': return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
    case '-': return {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    default:  return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    }
}

void DrawTileLabel(RawRgbaImage& img, std::uint32_t originX, std::uint32_t originY,
    std::uint32_t tileW, std::uint32_t tileH, std::string_view label) noexcept {
    if (label.empty() || tileW < 12u || tileH < 12u) {
        return;
    }
    const std::uint32_t glyphScale = (tileW >= 320u && tileH >= 180u) ? 2u : 1u;
    const std::uint32_t charAdvance = 6u * glyphScale;
    const std::uint32_t pad = 3u * glyphScale;
    const std::uint32_t textW = static_cast<std::uint32_t>(label.size()) * charAdvance;
    const std::uint32_t boxW = std::min(tileW, textW + pad * 2u);
    const std::uint32_t boxH = std::min(tileH, 7u * glyphScale + pad * 2u);

    // Semi-transparent dark backdrop for high label legibility over bright debug views.
    for (std::uint32_t dy = 0; dy < boxH; ++dy) {
        const std::uint32_t py = originY + dy;
        auto* row = img.rgba.data() + static_cast<std::size_t>(py) * img.width * 4u;
        for (std::uint32_t dx = 0; dx < boxW; ++dx) {
            auto* px = row + static_cast<std::size_t>(originX + dx) * 4u;
            px[0] = static_cast<std::uint8_t>((px[0] * 70u) / 255u);
            px[1] = static_cast<std::uint8_t>((px[1] * 70u) / 255u);
            px[2] = static_cast<std::uint8_t>((px[2] * 70u) / 255u);
            px[3] = 255u;
        }
    }

    for (std::size_t ci = 0; ci < label.size(); ++ci) {
        const std::uint32_t baseX = originX + pad + static_cast<std::uint32_t>(ci) * charAdvance;
        if (baseX + 5u * glyphScale > originX + boxW) {
            break;
        }
        const auto rows = LookupGlyph5x7(label[ci]);
        for (std::uint32_t gy = 0; gy < 7u; ++gy) {
            for (std::uint32_t gx = 0; gx < 5u; ++gx) {
                if ((rows[gy] & (1u << (4u - gx))) == 0u) {
                    continue;
                }
                for (std::uint32_t sy = 0; sy < glyphScale; ++sy) {
                    const std::uint32_t py = originY + pad + gy * glyphScale + sy;
                    if (py >= originY + boxH) continue;
                    auto* row = img.rgba.data() + static_cast<std::size_t>(py) * img.width * 4u;
                    for (std::uint32_t sx = 0; sx < glyphScale; ++sx) {
                        const std::uint32_t pxIdx = baseX + gx * glyphScale + sx;
                        if (pxIdx >= originX + boxW) continue;
                        auto* px = row + static_cast<std::size_t>(pxIdx) * 4u;
                        px[0] = 248u;
                        px[1] = 248u;
                        px[2] = 248u;
                        px[3] = 255u;
                    }
                }
            }
        }
    }
}

FramePixels ApplyCrop(const FramePixels& pixels, std::optional<CropRect> region) {
    if (!pixels.width || !pixels.height) {
        throw std::runtime_error("Captured frame has zero dimensions");
    }
    FramePixels snapshot = pixels;
    if (region) {
        const auto x = std::min(region->x, pixels.width - 1u);
        const auto y = std::min(region->y, pixels.height - 1u);
        snapshot.rgba += static_cast<std::size_t>(y) * pixels.rowPitch + x * 4u;
        snapshot.width = std::min(region->width, pixels.width - x);
        snapshot.height = std::min(region->height, pixels.height - y);
    }
    return snapshot;
}

} // namespace

std::vector<std::uint8_t> McpFrameCapture::EncodePngBytes(const FramePixels& pixels, std::uint32_t scale) {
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

    const auto pngSize = static_cast<std::size_t>(stats.cbSize.QuadPart);
    std::vector<std::uint8_t> out(pngSize);
    std::memcpy(out.data(), png.get(), pngSize);
    return out;
}

std::string McpFrameCapture::Base64Encode(std::span<const std::uint8_t> bytes) {
    if (bytes.empty()) {
        return {};
    }
    if (bytes.size() > std::numeric_limits<DWORD>::max()) {
        throw std::runtime_error("Payload too large for Base64");
    }
    const auto rawSize = static_cast<DWORD>(bytes.size());
    constexpr DWORD Flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD outSize = 0;
    if (!CryptBinaryToStringA(bytes.data(), rawSize, Flags, nullptr, &outSize)) {
        throw std::runtime_error("Could not calculate base64 size");
    }
    std::string base64(outSize, '\0');
    if (!CryptBinaryToStringA(bytes.data(), rawSize, Flags, base64.data(), &outSize)) {
        throw std::runtime_error("Could not encode bytes as base64");
    }
    base64.resize(outSize);
    return base64;
}

std::vector<std::uint8_t> McpFrameCapture::CapturePngBytes(std::stop_token stop, std::optional<CropRect> region,
    std::uint32_t scale, bool concurrentVideoRecording, std::uint32_t* outWidth, std::uint32_t* outHeight) {
    std::vector<std::uint8_t> png;
    FramePixels snapshot{};
    {
        std::unique_lock<std::mutex> lock(captureMutex_, std::defer_lock);
        if (concurrentVideoRecording) {
            lock.lock();
        }
        gpu_.CaptureFrame(stop, [&](const FramePixels& pixels) {
            snapshot = ApplyCrop(pixels, region);
            if (!concurrentVideoRecording) {
                png = EncodePngBytes(snapshot, scale);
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
        png = EncodePngBytes(snapshot, scale);
    }
    if (outWidth) *outWidth = snapshot.width * scale;
    if (outHeight) *outHeight = snapshot.height * scale;
    return png;
}

std::string McpFrameCapture::CapturePngBase64(std::stop_token stop, std::optional<CropRect> region,
    std::uint32_t scale, bool concurrentVideoRecording) {
    const auto png = CapturePngBytes(stop, region, scale, concurrentVideoRecording);
    return Base64Encode(png);
}

RawRgbaImage McpFrameCapture::CaptureRawRgba(std::stop_token stop, std::optional<CropRect> region,
    std::uint32_t scale, bool concurrentVideoRecording) {
    RawRgbaImage out{};
    std::unique_lock<std::mutex> lock(captureMutex_, std::defer_lock);
    if (concurrentVideoRecording) {
        lock.lock();
    }
    gpu_.CaptureFrame(stop, [&](const FramePixels& pixels) {
        const FramePixels snapshot = ApplyCrop(pixels, region);
        out.width = snapshot.width * scale;
        out.height = snapshot.height * scale;
        const std::size_t outStride = static_cast<std::size_t>(out.width) * 4u;
        out.rgba.resize(outStride * out.height);
        for (std::uint32_t y = 0; y < out.height; ++y) {
            const std::uint32_t sy = y / scale;
            const auto* srcRow = snapshot.rgba + static_cast<std::size_t>(sy) * snapshot.rowPitch;
            auto* dstRow = out.rgba.data() + static_cast<std::size_t>(y) * outStride;
            if (scale == 1u) {
                std::memcpy(dstRow, srcRow, outStride);
            } else {
                for (std::uint32_t x = 0; x < out.width; ++x) {
                    const std::uint32_t sx = x / scale;
                    std::memcpy(dstRow + static_cast<std::size_t>(x) * 4u,
                        srcRow + static_cast<std::size_t>(sx) * 4u, 4u);
                }
            }
        }
    });
    return out;
}

RawRgbaImage McpFrameCapture::ComposeContactSheet(std::span<const RawRgbaImage> tiles,
    std::span<const std::string> labels, std::uint32_t columns) {
    if (tiles.empty()) {
        throw std::runtime_error("Cannot compose contact sheet from empty tile set");
    }
    const std::uint32_t tileW = tiles[0].width;
    const std::uint32_t tileH = tiles[0].height;
    if (tileW == 0u || tileH == 0u) {
        throw std::runtime_error("Contact sheet tiles have zero dimensions");
    }

    const auto count = static_cast<std::uint32_t>(tiles.size());
    const std::uint32_t cols = (columns > 0u)
        ? std::min(columns, count)
        : std::max(1u, static_cast<std::uint32_t>(std::ceil(std::sqrt(static_cast<double>(count)))));
    const std::uint32_t rows = (count + cols - 1u) / cols;
    constexpr std::uint32_t kGap = 2u;

    RawRgbaImage sheet{};
    sheet.width = cols * tileW + (cols > 1u ? (cols - 1u) * kGap : 0u);
    sheet.height = rows * tileH + (rows > 1u ? (rows - 1u) * kGap : 0u);
    sheet.rgba.assign(static_cast<std::size_t>(sheet.width) * sheet.height * 4u, 20u);
    for (std::size_t i = 3; i < sheet.rgba.size(); i += 4) {
        sheet.rgba[i] = 255u;
    }

    const std::size_t sheetStride = static_cast<std::size_t>(sheet.width) * 4u;
    for (std::uint32_t idx = 0; idx < count; ++idx) {
        const RawRgbaImage& tile = tiles[idx];
        const std::uint32_t col = idx % cols;
        const std::uint32_t row = idx / cols;
        const std::uint32_t ox = col * (tileW + kGap);
        const std::uint32_t oy = row * (tileH + kGap);
        const std::uint32_t copyW = std::min(tileW, tile.width);
        const std::uint32_t copyH = std::min(tileH, tile.height);
        const std::size_t srcStride = static_cast<std::size_t>(tile.width) * 4u;
        const std::size_t copyBytes = static_cast<std::size_t>(copyW) * 4u;

        for (std::uint32_t y = 0; y < copyH; ++y) {
            std::memcpy(
                sheet.rgba.data() + static_cast<std::size_t>(oy + y) * sheetStride + static_cast<std::size_t>(ox) * 4u,
                tile.rgba.data() + static_cast<std::size_t>(y) * srcStride,
                copyBytes);
        }
        if (idx < labels.size()) {
            DrawTileLabel(sheet, ox, oy, copyW, copyH, labels[idx]);
        }
    }
    return sheet;
}

} // namespace gck::detail_mcp
