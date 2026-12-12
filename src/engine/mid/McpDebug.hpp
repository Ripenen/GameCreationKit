#pragma once

#ifdef GCK_ENABLE_MCP

#include "core/Math3D.hpp"
#include "core/PerfMonitor.hpp"
#include "mid/GraphicsSettings.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "platform/Window.hpp"

#include <cstdint>
#include <optional>

namespace gck {

struct McpCameraCommand {
    enum class Mode : std::uint8_t {
        Keep = 0,
        Free = 1,
        Player = 2,
        Vehicle = 3,
    };

    Mode mode = Mode::Keep;
    std::optional<Vec3> position;
    std::optional<float> yawRadians;
    std::optional<float> pitchRadians;
    std::optional<Vec3> lookAt;
    std::optional<float> fovYRadians;
};

struct McpSettingsCommand {
    std::optional<GraphicsPreset> preset;
    std::optional<MsaaMode> msaa;
    std::optional<PostAaMode> postAa;
    std::optional<ShadowQuality> shadows;
    std::optional<LodQuality> lodQuality;
    std::optional<float> renderScale;
    std::optional<bool> ssaoEnabled;
    std::optional<bool> bloomEnabled;
    std::optional<bool> wireframe;
    std::optional<DebugViewMode> debugView;
    std::optional<bool> showPerfWindow;
    std::optional<bool> cursorLocked;
    bool saveToDisk = false;
};

struct McpSunCommand {
    std::optional<float> angleRadians;
    std::optional<bool> orbitEnabled;
};

struct McpGameState {
    PerfSnapshot perf{};
    float minFrameTimeMs = 0.0f;
    float maxFrameTimeMs = 0.0f;
    float p99FrameTimeMs = 0.0f;
    RenderStats3D render{};

    WindowSize windowSize{};
    WindowSize renderSize{};
    GraphicsSettings settings{};
    // Present for automatic renderer snapshots, which have no game-owned settings or player state.
    std::optional<float> rendererLodBias;
    bool wireframe = false;
    DebugViewMode debugView = DebugViewMode::Final;
    bool showPerfWindow = true;
    bool cursorLocked = true;

    Vec3 cameraPos{};
    float cameraYaw = 0.0f;
    float cameraPitch = 0.0f;
    float cameraFovY = 1.12f;
    bool freeCamera = false;

    bool inVehicle = false;
    Vec3 playerPos{};
    Vec3 vehiclePos{};
    float vehicleSpeedMps = 0.0f;

    float sunAngle = 0.0f;
    Vec3 sunDir{};
    bool sunOrbitEnabled = false;
};

} // namespace gck

#endif // GCK_ENABLE_MCP
