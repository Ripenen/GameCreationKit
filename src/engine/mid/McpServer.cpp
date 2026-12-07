#include "mid/McpServer.hpp"

#include "low/GpuContext.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace gck {

struct McpServer::Impl {
    Impl(GpuContext& gpuRef, HWND hwnd) : gpu(gpuRef), window(hwnd) {}

    void RunOnMainThread(std::stop_token stop, std::function<void(EngineContextView, IGame&)> fn) {
        std::unique_lock<std::mutex> lock(mutex);
        while ((hasPendingTask.load(std::memory_order_acquire) || pendingTask) &&
               !shuttingDown && !stop.stop_requested()) {
            doneCv.wait_for(lock, std::chrono::milliseconds(5));
        }
        if (shuttingDown || stop.stop_requested()) {
            throw std::runtime_error("MCP server is shutting down");
        }

        pendingTask = std::move(fn);
        pendingError = nullptr;
        taskComplete = false;
        hasPendingTask.store(true, std::memory_order_release);

        while (!taskComplete && !shuttingDown && !stop.stop_requested()) {
            doneCv.wait_for(lock, std::chrono::milliseconds(5));
        }
        if (shuttingDown || stop.stop_requested()) {
            hasPendingTask.store(false, std::memory_order_release);
            pendingTask = nullptr;
            throw std::runtime_error("MCP server stopped while waiting for main thread");
        }
        if (pendingError) {
            std::rethrow_exception(std::exchange(pendingError, nullptr));
        }
    }

    void WaitFrames(std::stop_token stop, std::uint32_t count) {
        if (count == 0) {
            return;
        }
        frameWaiters.fetch_add(1, std::memory_order_acq_rel);
        const struct WaiterGuard {
            std::atomic<std::uint32_t>& counter;
            ~WaiterGuard() { counter.fetch_sub(1, std::memory_order_acq_rel); }
        } guard{frameWaiters};

        std::unique_lock<std::mutex> lock(mutex);
        const std::uint64_t target = frameCount.load(std::memory_order_acquire) + count;
        while (frameCount.load(std::memory_order_acquire) < target && !shuttingDown && !stop.stop_requested()) {
            frameCv.wait_for(lock, std::chrono::milliseconds(10));
        }
        if (shuttingDown || stop.stop_requested()) {
            throw std::runtime_error("MCP server stopped while waiting for frames");
        }
    }

    nlohmann::json HandleRequest(std::string_view line, std::stop_token stop, bool& initialized);
    void Serve(HANDLE input, HANDLE output, std::stop_token stop);

    GpuContext& gpu;
    HWND window = nullptr;

    std::mutex mutex;
    std::condition_variable doneCv;
    std::condition_variable frameCv;
    std::atomic<bool> hasPendingTask{false};
    std::atomic<std::uint32_t> frameWaiters{0};
    std::atomic<std::uint64_t> frameCount{0};
    std::function<void(EngineContextView, IGame&)> pendingTask;
    std::exception_ptr pendingError;
    bool taskComplete = false;
    bool shuttingDown = false;

    std::jthread worker;
};

namespace {

using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;

constexpr char ModernVersion[] = "2026-07-28";
constexpr char LegacyVersion[] = "2025-11-25";
constexpr char ProtocolVersionKey[] = "io.modelcontextprotocol/protocolVersion";

constexpr char CaptureTool[] = "capture_frame";
constexpr char PressKeyTool[] = "press_key";
constexpr char MouseInputTool[] = "mouse_input";
constexpr char WaitFramesTool[] = "wait_frames";
constexpr char GetStatsTool[] = "get_stats";
constexpr char SetCameraTool[] = "set_camera";
constexpr char SetSettingsTool[] = "set_settings";
constexpr char SetSunTool[] = "set_sun";

struct CropRect {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

std::string ToLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch));
    }
    return out;
}

std::optional<UINT> ParseVirtualKey(std::string_view key) noexcept {
    if (key.empty() || key.size() > 16) {
        return std::nullopt;
    }
    if (key == " ") {
        return VK_SPACE;
    }

    std::array<char, 16> upper{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(key[i]);
        upper[i] = (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : static_cast<char>(ch);
    }
    const std::string_view name(upper.data(), key.size());

    if (name.size() == 1) {
        const char ch = name[0];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
            return static_cast<UINT>(ch);
        }
        return std::nullopt;
    }

    if (name[0] == 'F' && name.size() >= 2 && name.size() <= 3) {
        int num = 0;
        bool digits = true;
        for (std::size_t i = 1; i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') {
                digits = false;
                break;
            }
            num = num * 10 + (name[i] - '0');
        }
        if (digits && num >= 1 && num <= 12) {
            return static_cast<UINT>(VK_F1 + (num - 1));
        }
    }

    if (name == "ESCAPE" || name == "ESC") return VK_ESCAPE;
    if (name == "ENTER" || name == "RETURN") return VK_RETURN;
    if (name == "SPACE") return VK_SPACE;
    if (name == "TAB") return VK_TAB;
    if (name == "BACKSPACE") return VK_BACK;
    if (name == "DELETE" || name == "DEL") return VK_DELETE;
    if (name == "UP" || name == "ARROWUP") return VK_UP;
    if (name == "DOWN" || name == "ARROWDOWN") return VK_DOWN;
    if (name == "LEFT" || name == "ARROWLEFT") return VK_LEFT;
    if (name == "RIGHT" || name == "ARROWRIGHT") return VK_RIGHT;
    if (name == "SHIFT") return VK_SHIFT;
    if (name == "CTRL" || name == "CONTROL") return VK_CONTROL;
    if (name == "ALT") return VK_MENU;
    if (name == "HOME") return VK_HOME;
    if (name == "END") return VK_END;
    if (name == "PAGEUP") return VK_PRIOR;
    if (name == "PAGEDOWN") return VK_NEXT;
    return std::nullopt;
}

void PostKeyEvent(HWND window, UINT vk, std::string_view action) {
    const UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    const LPARAM downParam = 1 | (static_cast<LPARAM>(scanCode) << 16);
    const LPARAM upParam = downParam | (1LL << 30) | (1LL << 31);
    if (action == "press" || action == "down") {
        if (!PostMessageW(window, WM_KEYDOWN, static_cast<WPARAM>(vk), downParam)) {
            throw std::runtime_error("Could not post WM_KEYDOWN to the game window");
        }
    }
    if (action == "press" || action == "up") {
        if (!PostMessageW(window, WM_KEYUP, static_cast<WPARAM>(vk), upParam)) {
            throw std::runtime_error("Could not post WM_KEYUP to the game window");
        }
    }
}

void Check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

struct ComApartment {
    ComApartment() { Check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Could not initialize COM"); }
    ~ComApartment() { CoUninitialize(); }
};

std::string EncodePng(const FramePixels& pixels, std::optional<CropRect> region, std::uint32_t scale) {
    if (pixels.width == 0 || pixels.height == 0) {
        throw std::runtime_error("Captured frame has zero dimensions");
    }
    std::uint32_t srcX = 0;
    std::uint32_t srcY = 0;
    std::uint32_t srcW = pixels.width;
    std::uint32_t srcH = pixels.height;
    if (region) {
        srcX = std::min(region->x, pixels.width - 1u);
        srcY = std::min(region->y, pixels.height - 1u);
        srcW = std::clamp(region->width, 1u, pixels.width - srcX);
        srcH = std::clamp(region->height, 1u, pixels.height - srcY);
    }

    const std::uint32_t clampedScale = std::clamp(scale, 1u, 4u);
    const std::uint32_t outW = srcW * clampedScale;
    const std::uint32_t outH = srcH * clampedScale;

    const ComApartment apartment;
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
        "Could not create the WIC factory");
    ComPtr<IStream> stream;
    Check(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "Could not allocate the PNG stream");
    ComPtr<IWICBitmapEncoder> encoder;
    Check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Could not create the PNG encoder");
    Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Could not initialize the PNG encoder");
    ComPtr<IWICBitmapFrameEncode> frame;
    Check(encoder->CreateNewFrame(&frame, nullptr), "Could not create the PNG frame");
    Check(frame->Initialize(nullptr), "Could not initialize the PNG frame");
    Check(frame->SetSize(outW, outH), "Could not set the PNG dimensions");

    GUID format = GUID_WICPixelFormat24bppBGR;
    Check(frame->SetPixelFormat(&format), "Could not set the PNG pixel format");
    if (format != GUID_WICPixelFormat24bppBGR) {
        throw std::runtime_error("The PNG encoder did not accept BGR pixels");
    }

    // Stream scaled/cropped rows in small batches directly from mapped readback memory.
    constexpr std::uint32_t RowsPerBatch = 16;
    const std::uint32_t stride = outW * 3u;
    std::vector<BYTE> rows(static_cast<std::size_t>(stride) * std::min(RowsPerBatch, outH));
    for (std::uint32_t top = 0; top < outH; top += RowsPerBatch) {
        const std::uint32_t count = std::min(RowsPerBatch, outH - top);
        for (std::uint32_t row = 0; row < count; ++row) {
            const std::uint32_t sy = srcY + (top + row) / clampedScale;
            const auto* rgbaRow = pixels.rgba + static_cast<std::size_t>(sy) * pixels.rowPitch;
            auto* bgr = rows.data() + static_cast<std::size_t>(row) * stride;
            if (clampedScale == 1u) {
                const auto* rgba = rgbaRow + static_cast<std::size_t>(srcX) * 4u;
                for (std::uint32_t x = 0; x < outW; ++x, rgba += 4, bgr += 3) {
                    bgr[0] = rgba[2];
                    bgr[1] = rgba[1];
                    bgr[2] = rgba[0];
                }
            } else {
                for (std::uint32_t x = 0; x < outW; ++x, bgr += 3) {
                    const std::uint32_t sx = srcX + x / clampedScale;
                    const auto* rgba = rgbaRow + static_cast<std::size_t>(sx) * 4u;
                    bgr[0] = rgba[2];
                    bgr[1] = rgba[1];
                    bgr[2] = rgba[0];
                }
            }
        }
        Check(frame->WritePixels(count, stride, count * stride, rows.data()), "Could not encode PNG pixels");
    }
    Check(frame->Commit(), "Could not commit the PNG frame");
    Check(encoder->Commit(), "Could not finalize the PNG");

    STATSTG stats{};
    Check(stream->Stat(&stats, STATFLAG_NONAME), "Could not get the PNG size");
    if (stats.cbSize.QuadPart > std::numeric_limits<DWORD>::max()) {
        throw std::runtime_error("Encoded PNG is too large");
    }
    HGLOBAL memory = nullptr;
    Check(GetHGlobalFromStream(stream.Get(), &memory), "Could not access the PNG stream");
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

const char* PresetToStr(GraphicsPreset p) noexcept {
    switch (p) {
    case GraphicsPreset::Low: return "low";
    case GraphicsPreset::Medium: return "medium";
    case GraphicsPreset::High: return "high";
    case GraphicsPreset::Ultra: return "ultra";
    case GraphicsPreset::Custom:
    default: return "custom";
    }
}

const char* MsaaToStr(MsaaMode m) noexcept {
    switch (m) {
    case MsaaMode::Off: return "1x";
    case MsaaMode::X2: return "2x";
    case MsaaMode::X8: return "8x";
    case MsaaMode::X4:
    default: return "4x";
    }
}

const char* PostAaToStr(PostAaMode m) noexcept {
    switch (m) {
    case PostAaMode::Off: return "off";
    case PostAaMode::Fxaa: return "fxaa";
    case PostAaMode::FxaaHigh: return "fxaa_high";
    case PostAaMode::Smaa:
    default: return "smaa";
    }
}

const char* ShadowsToStr(ShadowQuality s) noexcept {
    switch (s) {
    case ShadowQuality::Off: return "off";
    case ShadowQuality::Low: return "low";
    case ShadowQuality::Medium: return "medium";
    case ShadowQuality::High:
    default: return "high";
    }
}

const char* LodToStr(LodQuality l) noexcept {
    switch (l) {
    case LodQuality::Low: return "low";
    case LodQuality::Medium: return "medium";
    case LodQuality::Ultra: return "ultra";
    case LodQuality::High:
    default: return "high";
    }
}

const char* DebugViewToStr(DebugViewMode d) noexcept {
    switch (d) {
    case DebugViewMode::ShadowMask: return "shadow_mask";
    case DebugViewMode::Ssao: return "ssao";
    case DebugViewMode::Normals: return "normals";
    case DebugViewMode::Depth: return "depth";
    case DebugViewMode::Final:
    default: return "final";
    }
}

std::optional<GraphicsPreset> ParsePreset(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "low") return GraphicsPreset::Low;
    if (l == "medium") return GraphicsPreset::Medium;
    if (l == "high") return GraphicsPreset::High;
    if (l == "ultra") return GraphicsPreset::Ultra;
    return std::nullopt;
}

std::optional<MsaaMode> ParseMsaa(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "off" || l == "1" || l == "1x") return MsaaMode::Off;
    if (l == "2" || l == "2x") return MsaaMode::X2;
    if (l == "4" || l == "4x") return MsaaMode::X4;
    if (l == "8" || l == "8x") return MsaaMode::X8;
    return std::nullopt;
}

std::optional<PostAaMode> ParsePostAa(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "off") return PostAaMode::Off;
    if (l == "fxaa") return PostAaMode::Fxaa;
    if (l == "fxaa_high" || l == "fxaa+") return PostAaMode::FxaaHigh;
    if (l == "smaa") return PostAaMode::Smaa;
    return std::nullopt;
}

std::optional<ShadowQuality> ParseShadowQuality(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "off") return ShadowQuality::Off;
    if (l == "low") return ShadowQuality::Low;
    if (l == "medium") return ShadowQuality::Medium;
    if (l == "high") return ShadowQuality::High;
    return std::nullopt;
}

std::optional<LodQuality> ParseLodQuality(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "low") return LodQuality::Low;
    if (l == "medium") return LodQuality::Medium;
    if (l == "high") return LodQuality::High;
    if (l == "ultra") return LodQuality::Ultra;
    return std::nullopt;
}

std::optional<DebugViewMode> ParseDebugView(std::string_view s) {
    const std::string l = ToLowerAscii(s);
    if (l == "final") return DebugViewMode::Final;
    if (l == "shadow_mask" || l == "shadow") return DebugViewMode::ShadowMask;
    if (l == "ssao") return DebugViewMode::Ssao;
    if (l == "normals" || l == "normal") return DebugViewMode::Normals;
    if (l == "depth") return DebugViewMode::Depth;
    return std::nullopt;
}

std::optional<Vec3> ParseVec3(const Json& arr) {
    if (!arr.is_array() || arr.size() != 3 ||
        !arr[0].is_number() || !arr[1].is_number() || !arr[2].is_number()) {
        return std::nullopt;
    }
    return Vec3{arr[0].get<float>(), arr[1].get<float>(), arr[2].get<float>()};
}

Json StateToJson(const McpGameState& s) {
    return {
        {"perf", {
            {"fps", s.perf.fps},
            {"frameTimeMs", s.perf.frameTimeMs},
            {"minFrameTimeMs", s.minFrameTimeMs},
            {"maxFrameTimeMs", s.maxFrameTimeMs},
            {"p99FrameTimeMs", s.p99FrameTimeMs},
            {"gpuFrameMs", s.perf.gpuFrameMs},
            {"gpuUsagePercent", s.perf.gpuUsagePercent},
            {"cpuProcessPercent", s.perf.cpuProcessPercent},
            {"cpuSystemPercent", s.perf.cpuSystemPercent},
        }},
        {"render", {
            {"windowWidth", s.windowSize.width},
            {"windowHeight", s.windowSize.height},
            {"renderWidth", s.renderSize.width},
            {"renderHeight", s.renderSize.height},
            {"totalObjects", s.render.totalObjects},
            {"visibleObjects", s.render.visibleObjects},
            {"instancedDrawCalls", s.render.instancedDrawCalls},
            {"shadowDrawCalls", s.render.shadowDrawCalls},
            {"renderedTriangles", s.render.renderedTriangles},
            {"shadowTriangles", s.render.shadowTriangles},
            {"localLightCount", s.render.localLightCount},
            {"particleCount", s.render.particleCount},
        }},
        {"settings", {
            {"preset", PresetToStr(s.settings.preset)},
            {"msaa", MsaaToStr(s.settings.msaa)},
            {"postAa", PostAaToStr(s.settings.postAa)},
            {"shadows", ShadowsToStr(s.settings.shadows)},
            {"lodQuality", LodToStr(s.settings.lodQuality)},
            {"renderScale", s.settings.renderScale},
            {"ssao", s.settings.ssaoEnabled},
            {"bloom", s.settings.bloomEnabled},
            {"cel", s.settings.celEnabled},
            {"outline", s.settings.outlineEnabled},
            {"hatching", s.settings.hatchingEnabled},
            {"wireframe", s.wireframe},
            {"debugView", DebugViewToStr(s.debugView)},
            {"showPerfWindow", s.showPerfWindow},
            {"cursorLocked", s.cursorLocked},
        }},
        {"camera", {
            {"position", Json::array({s.cameraPos.x, s.cameraPos.y, s.cameraPos.z})},
            {"yawRadians", s.cameraYaw},
            {"pitchRadians", s.cameraPitch},
            {"fovYRadians", s.cameraFovY},
            {"freeCamera", s.freeCamera},
        }},
        {"player", {
            {"inVehicle", s.inVehicle},
            {"position", Json::array({s.playerPos.x, s.playerPos.y, s.playerPos.z})},
        }},
        {"vehicle", {
            {"position", Json::array({s.vehiclePos.x, s.vehiclePos.y, s.vehiclePos.z})},
            {"speedMps", s.vehicleSpeedMps},
        }},
        {"sun", {
            {"angleRadians", s.sunAngle},
            {"direction", Json::array({s.sunDir.x, s.sunDir.y, s.sunDir.z})},
            {"orbitEnabled", s.sunOrbitEnabled},
        }},
    };
}

Json Error(const Json& id, int code, const char* message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

Json BuildToolList() {
    const Json captureTool = {
        {"name", CaptureTool},
        {"description", "Capture a game frame as PNG with optional crop region, nearest scale, and debug view override"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"region", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "integer"}, {"minimum", 0}}},
                        {"y", {{"type", "integer"}, {"minimum", 0}}},
                        {"width", {{"type", "integer"}, {"minimum", 1}}},
                        {"height", {{"type", "integer"}, {"minimum", 1}}},
                    }},
                    {"required", Json::array({"x", "y", "width", "height"})},
                    {"additionalProperties", false},
                }},
                {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}, {"default", 1}}},
                {"debug_view", {
                    {"type", "string"},
                    {"enum", Json::array({"final", "wireframe", "shadow_mask", "ssao", "normals", "depth"})},
                }},
            }},
            {"additionalProperties", false},
        }},
        {"annotations", {{"readOnlyHint", true}}},
    };

    const Json pressKeyTool = {
        {"name", PressKeyTool},
        {"description", "Send a keyboard key event to the game window"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"key", {{"type", "string"},
                    {"description", "Key name (F1-F12, Escape, Enter, Space, Tab, Backspace, Delete, Up/Down/Left/Right, A-Z, 0-9, Shift, Ctrl, Alt)"}}},
                {"action", {{"type", "string"}, {"enum", Json::array({"press", "down", "up"})},
                    {"default", "press"}}},
            }},
            {"required", Json::array({"key"})},
            {"additionalProperties", false},
        }},
    };

    const Json mouseInputTool = {
        {"name", MouseInputTool},
        {"description", "Inject mouse delta, cursor position, button click/up/down, or scroll wheel"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"dx", {{"type", "number"}}},
                {"dy", {{"type", "number"}}},
                {"x", {{"type", "number"}}},
                {"y", {{"type", "number"}}},
                {"button", {{"type", "string"}, {"enum", Json::array({"left", "right", "middle"})}}},
                {"action", {{"type", "string"}, {"enum", Json::array({"click", "down", "up"})}, {"default", "click"}}},
                {"wheel", {{"type", "number"}}},
            }},
            {"additionalProperties", false},
        }},
    };

    const Json waitFramesTool = {
        {"name", WaitFramesTool},
        {"description", "Wait deterministically for N rendered frames to finish"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 600}, {"default", 1}}},
            }},
            {"additionalProperties", false},
        }},
    };

    const Json getStatsTool = {
        {"name", GetStatsTool},
        {"description", "Query current FPS/GPU/CPU telemetry (including p99/max spikes), RenderStats3D, settings, camera, vehicle, and sun state"},
        {"inputSchema", {{"type", "object"}, {"additionalProperties", false}}},
        {"annotations", {{"readOnlyHint", true}}},
    };

    const Json setCameraTool = {
        {"name", SetCameraTool},
        {"description", "Switch camera mode (free/player/vehicle) or position/orient camera and player cleanly"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"mode", {{"type", "string"}, {"enum", Json::array({"free", "player", "vehicle"})}}},
                {"position", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"lookAt", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"yaw", {{"type", "number"}}},
                {"pitch", {{"type", "number"}}},
                {"fovYRadians", {{"type", "number"}}},
            }},
            {"additionalProperties", false},
        }},
    };

    const Json setSettingsTool = {
        {"name", SetSettingsTool},
        {"description", "Modify runtime graphics, post-process, stylized, wireframe, debugView, or HUD flags"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"preset", {{"type", "string"}, {"enum", Json::array({"low", "medium", "high", "ultra"})}}},
                {"msaa", {{"type", "string"}, {"enum", Json::array({"1x", "2x", "4x", "8x"})}}},
                {"postAa", {{"type", "string"}, {"enum", Json::array({"off", "fxaa", "fxaa_high", "smaa"})}}},
                {"shadows", {{"type", "string"}, {"enum", Json::array({"off", "low", "medium", "high"})}}},
                {"lodQuality", {{"type", "string"}, {"enum", Json::array({"low", "medium", "high", "ultra"})}}},
                {"renderScale", {{"type", "number"}}},
                {"ssao", {{"type", "boolean"}}},
                {"bloom", {{"type", "boolean"}}},
                {"cel", {{"type", "boolean"}}},
                {"outline", {{"type", "boolean"}}},
                {"hatching", {{"type", "boolean"}}},
                {"wireframe", {{"type", "boolean"}}},
                {"debugView", {{"type", "string"}, {"enum", Json::array({"final", "shadow_mask", "ssao", "normals", "depth"})}}},
                {"showPerfWindow", {{"type", "boolean"}}},
                {"cursorLocked", {{"type", "boolean"}}},
                {"saveToDisk", {{"type", "boolean"}, {"default", false}}},
            }},
            {"additionalProperties", false},
        }},
    };

    const Json setSunTool = {
        {"name", SetSunTool},
        {"description", "Set directional sun orbit angle (radians) and/or enable/disable sun orbit"},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"angle", {{"type", "number"}}},
                {"orbitEnabled", {{"type", "boolean"}}},
            }},
            {"additionalProperties", false},
        }},
    };

    return Json::array({
        captureTool,
        pressKeyTool,
        mouseInputTool,
        waitFramesTool,
        getStatsTool,
        setCameraTool,
        setSettingsTool,
        setSunTool,
    });
}

} // namespace

// Defined as McpServer::Impl members so Impl remains cleanly private on McpServer.
Json McpServer::Impl::HandleRequest(std::string_view line, std::stop_token stop, bool& initialized) {
    McpServer::Impl& impl = *this;
    const auto request = Json::parse(line, nullptr, false);
    if (request.is_discarded()) {
        return Error(nullptr, -32700, "Parse error");
    }
    if (!request.is_object() || !request.contains("jsonrpc") || request["jsonrpc"] != "2.0" ||
        !request.contains("method") || !request["method"].is_string()) {
        return Error(nullptr, -32600, "Invalid request");
    }
    if (!request.contains("id")) {
        return nullptr;
    }
    const auto& id = request["id"];
    if (!id.is_string() && !id.is_number_integer()) {
        return Error(nullptr, -32600, "Invalid request ID");
    }

    const auto& method = request["method"].get_ref<const std::string&>();
    const auto params = request.value("params", Json::object());
    if (!params.is_object()) {
        return Error(id, -32602, "Expected an object for params");
    }

    const auto meta = params.value("_meta", Json::object());
    const bool modern = meta.is_object() && meta.contains(ProtocolVersionKey);
    const Json capabilities = {{"tools", Json::object()}};
    const Json info = {{"name", "GameCreationKit"}, {"version", "0.2.0"}};
    Json result = Json::object();
    if (modern) {
        if (meta[ProtocolVersionKey] != ModernVersion) {
            auto response = Error(id, -32022, "Unsupported protocol version");
            response["error"]["data"] = {{"supported", Json::array({ModernVersion, LegacyVersion})},
                {"requested", meta[ProtocolVersionKey]}};
            return response;
        }
        result["resultType"] = "complete";
    }

    if (method == "server/discover" && modern) {
        result["supportedVersions"] = Json::array({ModernVersion, LegacyVersion});
        result["capabilities"] = capabilities;
        result["_meta"] = {{"io.modelcontextprotocol/serverInfo", info}};
        result["ttlMs"] = 0;
        result["cacheScope"] = "private";
    } else if (method == "initialize" && !modern) {
        if (!params.contains("protocolVersion") || !params["protocolVersion"].is_string()) {
            return Error(id, -32602, "Expected protocolVersion");
        }
        initialized = true;
        result = {{"protocolVersion", LegacyVersion}, {"capabilities", capabilities}, {"serverInfo", info}};
    } else if (method == "ping") {
        // Ping returns an empty object.
    } else if (!modern && !initialized) {
        return Error(id, -32601, "Use MCP discovery or initialize first");
    } else if (method == "tools/list") {
        result["tools"] = BuildToolList();
        if (modern) {
            result["ttlMs"] = 0;
            result["cacheScope"] = "private";
        }
    } else if (method == "tools/call") {
        if (!params.contains("name") || !params["name"].is_string()) {
            return Error(id, -32602, "Unknown tool");
        }
        const auto& toolName = params["name"].get_ref<const std::string&>();
        const auto args = params.value("arguments", Json::object());
        if (!args.is_object()) {
            return Error(id, -32602, "Expected an object for arguments");
        }

        if (toolName == CaptureTool) {
            std::optional<CropRect> region;
            std::uint32_t scale = 1u;
            std::optional<std::string> debugViewName;
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "region") {
                    if (!argVal.is_object() || !argVal.contains("x") || !argVal.contains("y") ||
                        !argVal.contains("width") || !argVal.contains("height") ||
                        !argVal["x"].is_number_integer() || !argVal["y"].is_number_integer() ||
                        !argVal["width"].is_number_integer() || !argVal["height"].is_number_integer()) {
                        return Error(id, -32602, "Invalid 'region' for capture_frame");
                    }
                    const auto rx = argVal["x"].get<std::int64_t>();
                    const auto ry = argVal["y"].get<std::int64_t>();
                    const auto rw = argVal["width"].get<std::int64_t>();
                    const auto rh = argVal["height"].get<std::int64_t>();
                    if (rx < 0 || ry < 0 || rw < 1 || rh < 1) {
                        return Error(id, -32602, "capture_frame 'region' bounds must be non-negative with positive size");
                    }
                    region = CropRect{
                        static_cast<std::uint32_t>(rx),
                        static_cast<std::uint32_t>(ry),
                        static_cast<std::uint32_t>(rw),
                        static_cast<std::uint32_t>(rh),
                    };
                } else if (argKey == "scale") {
                    if (!argVal.is_number_integer()) {
                        return Error(id, -32602, "capture_frame 'scale' must be an integer");
                    }
                    const auto sVal = argVal.get<std::int64_t>();
                    if (sVal < 1 || sVal > 4) {
                        return Error(id, -32602, "capture_frame 'scale' must be in 1..4");
                    }
                    scale = static_cast<std::uint32_t>(sVal);
                } else if (argKey == "debug_view") {
                    if (!argVal.is_string()) {
                        return Error(id, -32602, "capture_frame 'debug_view' must be a string");
                    }
                    debugViewName = ToLowerAscii(argVal.get_ref<const std::string&>());
                    if (*debugViewName != "final" && *debugViewName != "wireframe" &&
                        !ParseDebugView(*debugViewName).has_value()) {
                        return Error(id, -32602, "Unsupported 'debug_view' mode");
                    }
                } else {
                    return Error(id, -32602, "Unexpected argument for capture_frame");
                }
            }

            try {
                struct DebugOverrideGuard {
                    McpServer::Impl& impl;
                    std::stop_token stop;
                    bool active = false;
                    bool prevWireframe = false;
                    DebugViewMode prevView = DebugViewMode::Final;

                    ~DebugOverrideGuard() {
                        if (!active) {
                            return;
                        }
                        try {
                            McpSettingsCommand restore{};
                            restore.wireframe = prevWireframe;
                            restore.debugView = prevView;
                            impl.RunOnMainThread(stop, [&restore](EngineContextView engine, IGame& game) {
                                game.ApplyMcpSettings(engine, restore);
                            });
                        } catch (...) {
                            // Ignore errors during shutdown restore.
                        }
                    }
                } guard{impl, stop};

                if (debugViewName) {
                    impl.RunOnMainThread(stop, [&guard, &debugViewName](EngineContextView engine, IGame& game) {
                        McpGameState current{};
                        if (game.QueryMcpState(engine, current)) {
                            guard.prevWireframe = current.wireframe;
                            guard.prevView = current.debugView;
                            guard.active = true;
                        }
                        McpSettingsCommand overrideCmd{};
                        if (*debugViewName == "wireframe") {
                            overrideCmd.wireframe = true;
                            overrideCmd.debugView = DebugViewMode::Final;
                        } else {
                            overrideCmd.wireframe = false;
                            overrideCmd.debugView = ParseDebugView(*debugViewName);
                        }
                        game.ApplyMcpSettings(engine, overrideCmd);
                    });
                    impl.WaitFrames(stop, 2u);
                }

                std::string image;
                impl.gpu.CaptureFrame(stop, [&image, region, scale](const FramePixels& pixels) {
                    image = EncodePng(pixels, region, scale);
                });
                result["content"] = Json::array();
                result["content"].push_back({{"type", "image"}, {"mimeType", "image/png"}, {"data", std::move(image)}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == PressKeyTool) {
            for (const auto& [argKey, _] : args.items()) {
                if (argKey != "key" && argKey != "action") {
                    return Error(id, -32602, "Unexpected argument for press_key");
                }
            }
            if (!args.contains("key") || !args["key"].is_string()) {
                return Error(id, -32602, "press_key requires a string 'key'");
            }
            const auto& keyName = args["key"].get_ref<const std::string&>();
            const auto vk = ParseVirtualKey(keyName);
            if (!vk) {
                return Error(id, -32602, "Unsupported key name");
            }
            std::string action = "press";
            if (args.contains("action")) {
                if (!args["action"].is_string()) {
                    return Error(id, -32602, "press_key 'action' must be a string");
                }
                action = args["action"].get<std::string>();
                if (action != "press" && action != "down" && action != "up") {
                    return Error(id, -32602, "press_key 'action' must be 'press', 'down', or 'up'");
                }
            }
            try {
                PostKeyEvent(impl.window, *vk, action);
                result["content"] = Json::array({{{"type", "text"},
                    {"text", "Sent key " + keyName + " (" + action + ")"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == MouseInputTool) {
            SyntheticMouseEvent ev{};
            std::string action = "click";
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "dx") {
                    if (!argVal.is_number()) return Error(id, -32602, "'dx' must be a number");
                    ev.hasDelta = true;
                    ev.dx = argVal.get<float>();
                } else if (argKey == "dy") {
                    if (!argVal.is_number()) return Error(id, -32602, "'dy' must be a number");
                    ev.hasDelta = true;
                    ev.dy = argVal.get<float>();
                } else if (argKey == "x") {
                    if (!argVal.is_number()) return Error(id, -32602, "'x' must be a number");
                    ev.hasPosition = true;
                    ev.x = argVal.get<float>();
                } else if (argKey == "y") {
                    if (!argVal.is_number()) return Error(id, -32602, "'y' must be a number");
                    ev.hasPosition = true;
                    ev.y = argVal.get<float>();
                } else if (argKey == "wheel") {
                    if (!argVal.is_number()) return Error(id, -32602, "'wheel' must be a number");
                    ev.wheel = argVal.get<float>();
                } else if (argKey == "button") {
                    if (!argVal.is_string()) return Error(id, -32602, "'button' must be a string");
                    const std::string b = ToLowerAscii(argVal.get_ref<const std::string&>());
                    ev.hasButton = true;
                    if (b == "left") ev.button = MouseButton::Left;
                    else if (b == "right") ev.button = MouseButton::Right;
                    else if (b == "middle") ev.button = MouseButton::Middle;
                    else return Error(id, -32602, "Unsupported mouse button");
                } else if (argKey == "action") {
                    if (!argVal.is_string()) return Error(id, -32602, "'action' must be a string");
                    action = ToLowerAscii(argVal.get_ref<const std::string&>());
                    if (action != "click" && action != "down" && action != "up") {
                        return Error(id, -32602, "mouse_input 'action' must be 'click', 'down', or 'up'");
                    }
                } else {
                    return Error(id, -32602, "Unexpected argument for mouse_input");
                }
            }

            try {
                if (ev.hasButton && action == "click") {
                    SyntheticMouseEvent downEv = ev;
                    downEv.buttonDown = true;
                    impl.RunOnMainThread(stop, [downEv](EngineContextView engine, IGame&) {
                        engine.window.InjectMouseInput(downEv);
                    });
                    impl.WaitFrames(stop, 1u);

                    SyntheticMouseEvent upEv{};
                    upEv.hasButton = true;
                    upEv.button = ev.button;
                    upEv.buttonDown = false;
                    impl.RunOnMainThread(stop, [upEv](EngineContextView engine, IGame&) {
                        engine.window.InjectMouseInput(upEv);
                    });
                } else {
                    ev.buttonDown = (action == "down");
                    impl.RunOnMainThread(stop, [ev](EngineContextView engine, IGame&) {
                        engine.window.InjectMouseInput(ev);
                    });
                }
                result["content"] = Json::array({{{"type", "text"}, {"text", "Injected mouse input"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == WaitFramesTool) {
            std::uint32_t count = 1u;
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "count") {
                    if (!argVal.is_number_integer()) return Error(id, -32602, "'count' must be an integer");
                    const auto v = argVal.get<std::int64_t>();
                    if (v < 1 || v > 600) return Error(id, -32602, "'count' must be in 1..600");
                    count = static_cast<std::uint32_t>(v);
                } else {
                    return Error(id, -32602, "Unexpected argument for wait_frames");
                }
            }
            try {
                impl.WaitFrames(stop, count);
                result["content"] = Json::array({{{"type", "text"},
                    {"text", "Waited " + std::to_string(count) + " frame(s)"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == GetStatsTool) {
            if (!args.empty()) {
                return Error(id, -32602, "get_stats accepts an empty arguments object");
            }
            try {
                McpGameState state{};
                bool ok = false;
                impl.RunOnMainThread(stop, [&state, &ok](EngineContextView engine, IGame& game) {
                    ok = game.QueryMcpState(engine, state);
                });
                if (!ok) {
                    result["isError"] = true;
                    result["content"] = Json::array({{{"type", "text"}, {"text", "Game state unavailable"}}});
                } else {
                    result["content"] = Json::array({{{"type", "text"}, {"text", StateToJson(state).dump()}}});
                }
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == SetCameraTool) {
            McpCameraCommand cmd{};
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "mode") {
                    if (!argVal.is_string()) return Error(id, -32602, "'mode' must be a string");
                    const std::string m = ToLowerAscii(argVal.get_ref<const std::string&>());
                    if (m == "free") cmd.mode = McpCameraCommand::Mode::Free;
                    else if (m == "player") cmd.mode = McpCameraCommand::Mode::Player;
                    else if (m == "vehicle") cmd.mode = McpCameraCommand::Mode::Vehicle;
                    else return Error(id, -32602, "Unsupported camera mode");
                } else if (argKey == "position") {
                    cmd.position = ParseVec3(argVal);
                    if (!cmd.position) return Error(id, -32602, "'position' must be [x, y, z]");
                } else if (argKey == "lookAt") {
                    cmd.lookAt = ParseVec3(argVal);
                    if (!cmd.lookAt) return Error(id, -32602, "'lookAt' must be [x, y, z]");
                } else if (argKey == "yaw") {
                    if (!argVal.is_number()) return Error(id, -32602, "'yaw' must be a number");
                    cmd.yawRadians = argVal.get<float>();
                } else if (argKey == "pitch") {
                    if (!argVal.is_number()) return Error(id, -32602, "'pitch' must be a number");
                    cmd.pitchRadians = argVal.get<float>();
                } else if (argKey == "fovYRadians") {
                    if (!argVal.is_number()) return Error(id, -32602, "'fovYRadians' must be a number");
                    cmd.fovYRadians = argVal.get<float>();
                } else {
                    return Error(id, -32602, "Unexpected argument for set_camera");
                }
            }
            try {
                impl.RunOnMainThread(stop, [&cmd](EngineContextView engine, IGame& game) {
                    game.ApplyMcpCamera(engine, cmd);
                });
                result["content"] = Json::array({{{"type", "text"}, {"text", "Updated camera"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == SetSettingsTool) {
            McpSettingsCommand cmd{};
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "preset") {
                    if (!argVal.is_string()) return Error(id, -32602, "'preset' must be a string");
                    cmd.preset = ParsePreset(argVal.get_ref<const std::string&>());
                    if (!cmd.preset) return Error(id, -32602, "Unsupported preset");
                } else if (argKey == "msaa") {
                    if (!argVal.is_string()) return Error(id, -32602, "'msaa' must be a string");
                    cmd.msaa = ParseMsaa(argVal.get_ref<const std::string&>());
                    if (!cmd.msaa) return Error(id, -32602, "Unsupported MSAA mode");
                } else if (argKey == "postAa") {
                    if (!argVal.is_string()) return Error(id, -32602, "'postAa' must be a string");
                    cmd.postAa = ParsePostAa(argVal.get_ref<const std::string&>());
                    if (!cmd.postAa) return Error(id, -32602, "Unsupported postAa mode");
                } else if (argKey == "shadows") {
                    if (!argVal.is_string()) return Error(id, -32602, "'shadows' must be a string");
                    cmd.shadows = ParseShadowQuality(argVal.get_ref<const std::string&>());
                    if (!cmd.shadows) return Error(id, -32602, "Unsupported shadows quality");
                } else if (argKey == "lodQuality") {
                    if (!argVal.is_string()) return Error(id, -32602, "'lodQuality' must be a string");
                    cmd.lodQuality = ParseLodQuality(argVal.get_ref<const std::string&>());
                    if (!cmd.lodQuality) return Error(id, -32602, "Unsupported lodQuality");
                } else if (argKey == "renderScale") {
                    if (!argVal.is_number()) return Error(id, -32602, "'renderScale' must be a number");
                    cmd.renderScale = argVal.get<float>();
                } else if (argKey == "ssao") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'ssao' must be a boolean");
                    cmd.ssaoEnabled = argVal.get<bool>();
                } else if (argKey == "bloom") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'bloom' must be a boolean");
                    cmd.bloomEnabled = argVal.get<bool>();
                } else if (argKey == "cel") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'cel' must be a boolean");
                    cmd.celEnabled = argVal.get<bool>();
                } else if (argKey == "outline") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'outline' must be a boolean");
                    cmd.outlineEnabled = argVal.get<bool>();
                } else if (argKey == "hatching") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'hatching' must be a boolean");
                    cmd.hatchingEnabled = argVal.get<bool>();
                } else if (argKey == "wireframe") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'wireframe' must be a boolean");
                    cmd.wireframe = argVal.get<bool>();
                } else if (argKey == "debugView") {
                    if (!argVal.is_string()) return Error(id, -32602, "'debugView' must be a string");
                    cmd.debugView = ParseDebugView(argVal.get_ref<const std::string&>());
                    if (!cmd.debugView) return Error(id, -32602, "Unsupported debugView");
                } else if (argKey == "showPerfWindow") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'showPerfWindow' must be a boolean");
                    cmd.showPerfWindow = argVal.get<bool>();
                } else if (argKey == "cursorLocked") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'cursorLocked' must be a boolean");
                    cmd.cursorLocked = argVal.get<bool>();
                } else if (argKey == "saveToDisk") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'saveToDisk' must be a boolean");
                    cmd.saveToDisk = argVal.get<bool>();
                } else {
                    return Error(id, -32602, "Unexpected argument for set_settings");
                }
            }
            try {
                impl.RunOnMainThread(stop, [&cmd](EngineContextView engine, IGame& game) {
                    game.ApplyMcpSettings(engine, cmd);
                });
                result["content"] = Json::array({{{"type", "text"}, {"text", "Applied settings"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else if (toolName == SetSunTool) {
            McpSunCommand cmd{};
            for (const auto& [argKey, argVal] : args.items()) {
                if (argKey == "angle") {
                    if (!argVal.is_number()) return Error(id, -32602, "'angle' must be a number");
                    cmd.angleRadians = argVal.get<float>();
                } else if (argKey == "orbitEnabled") {
                    if (!argVal.is_boolean()) return Error(id, -32602, "'orbitEnabled' must be a boolean");
                    cmd.orbitEnabled = argVal.get<bool>();
                } else {
                    return Error(id, -32602, "Unexpected argument for set_sun");
                }
            }
            try {
                impl.RunOnMainThread(stop, [&cmd](EngineContextView, IGame& game) {
                    game.ApplyMcpSun(cmd);
                });
                result["content"] = Json::array({{{"type", "text"}, {"text", "Updated sun"}}});
            } catch (const std::exception& error) {
                result["isError"] = true;
                result["content"] = Json::array({{{"type", "text"}, {"text", error.what()}}});
            }
        } else {
            return Error(id, -32602, "Unknown tool");
        }
    } else {
        return Error(id, -32601, "Method not found");
    }
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

bool WriteResponse(HANDLE output, const Json& response) {
    auto message = response.dump();
    message.push_back('\n');
    std::string_view remaining = message;
    while (!remaining.empty()) {
        const auto bytes = static_cast<DWORD>(std::min<std::size_t>(remaining.size(), 64 * 1024));
        DWORD written = 0;
        if (!WriteFile(output, remaining.data(), bytes, &written, nullptr) || written == 0) {
            return false;
        }
        remaining.remove_prefix(written);
    }
    return true;
}

void McpServer::Impl::Serve(HANDLE input, HANDLE output, std::stop_token stop) {
    bool initialized = false;
    std::string line;
    char buffer[4096];
    DWORD bytes = 0;
    while (!stop.stop_requested() && ReadFile(input, buffer, sizeof(buffer), &bytes, nullptr) && bytes != 0) {
        std::string_view chunk(buffer, bytes);
        while (!chunk.empty() && !stop.stop_requested()) {
            const auto end = chunk.find('\n');
            line.append(chunk.substr(0, end));
            if (line.size() > 64 * 1024) {
                throw std::runtime_error("MCP request exceeds 64 KiB");
            }
            if (end == std::string_view::npos) {
                break;
            }
            const auto response = HandleRequest(line, stop, initialized);
            if (stop.stop_requested() || (!response.is_null() && !WriteResponse(output, response))) {
                return;
            }
            line.clear();
            chunk.remove_prefix(end + 1);
        }
    }
}

McpServer::McpServer(GpuContext& gpu, void* windowHandle)
    : impl_(std::make_unique<Impl>(gpu, static_cast<HWND>(windowHandle))) {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(output) != FILE_TYPE_PIPE) {
        return;
    }

    impl_->worker = std::jthread([input, output, implPtr = impl_.get()](std::stop_token stop) {
        try {
            implPtr->Serve(input, output, stop);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "MCP: %s\n", error.what());
        }
        if (!stop.stop_requested()) {
            PostMessageW(implPtr->window, WM_CLOSE, 0, 0);
        }
    });
}

McpServer::~McpServer() {
    if (!impl_) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->shuttingDown = true;
    }
    impl_->doneCv.notify_all();
    impl_->frameCv.notify_all();

    if (impl_->worker.joinable()) {
        impl_->worker.request_stop();
        const auto thread = impl_->worker.native_handle();
        // Retry cancellation if shutdown raced with the worker entering a pipe operation.
        do {
            CancelSynchronousIo(thread);
        } while (WaitForSingleObject(thread, 10) == WAIT_TIMEOUT);
        impl_->worker.join();
    }
}

void McpServer::ProcessMainThread(EngineContextView engine, IGame& game) {
    if (!impl_ || !impl_->hasPendingTask.load(std::memory_order_acquire)) {
        return;
    }

    std::function<void(EngineContextView, IGame&)> task;
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        task = std::exchange(impl_->pendingTask, nullptr);
    }
    if (!task) {
        return;
    }

    std::exception_ptr error;
    try {
        task(engine, game);
    } catch (...) {
        error = std::current_exception();
    }

    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->pendingError = error;
        impl_->taskComplete = true;
        impl_->hasPendingTask.store(false, std::memory_order_release);
    }
    impl_->doneCv.notify_all();
}

void McpServer::OnFramePresented() noexcept {
    if (!impl_) {
        return;
    }
    impl_->frameCount.fetch_add(1, std::memory_order_release);
    if (impl_->frameWaiters.load(std::memory_order_acquire) == 0u) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
    }
    impl_->frameCv.notify_all();
}

} // namespace gck
