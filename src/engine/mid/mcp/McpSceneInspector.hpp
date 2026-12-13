#pragma once

#include "mid/McpDebug.hpp"

#include <nlohmann/json_fwd.hpp>

#include <chrono>
#include <exception>
#include <unordered_map>

namespace gck {

namespace detail3d {
class ResourceStore3D;
struct StaticSceneItem;
}

std::optional<Vec3> ParseMcpVec3(const nlohmann::json& arr);

// Worker-owned request. Only copied values cross the frame boundary.
struct McpSceneRequest {
    enum class Tool { List, Find, Get, Transform, Visibility, Highlight, Pick, Lights };
    struct Item {
        std::uint64_t id;
        std::shared_ptr<const McpObjectSource> source;
        std::string material;
        MeshHandle mesh;
        Transform3D transform;
        Vec3 center;
        float radius;
        bool visible;
        bool highlighted;
        Color3f baseColor;
        Color3f tint;
    };

    static void AppendTools(nlohmann::json& tools);
    static std::shared_ptr<McpSceneRequest> Parse(std::string_view name, const nlohmann::json& args);
    nlohmann::json Result() const;

    Tool tool{};
    std::uint64_t id = 0;
    std::size_t offset = 0, limit = 32, total = 0;
    std::string query;
    std::optional<bool> visible;
    bool enabled = false, reset = false;
    std::optional<Vec3> position, rotation, scale;
    std::uint32_t x = 0, y = 0;
    WindowSize window{};
    bool preserveAspect = true;
    std::vector<Item> items;
    std::vector<LocalLight> lights;
    GlobalLight sun{};
    std::exception_ptr error;
    bool executed = false;
};

class McpSceneInspector {
public:
    struct Edit {
        std::optional<Transform3D> transform;
        bool visible = true;
        bool highlight = false;
        bool seen = false;
    };

    // Bound only on the main thread while the stdio server is connected.
    static thread_local McpSceneInspector* current;
    std::shared_ptr<McpSceneRequest> pending;
    Camera3D camera{};
    GlobalLight light{};

    bool Begin(SceneRenderer3D& renderer, const detail3d::ResourceStore3D& resources,
        const Camera3D& inputCamera, const GlobalLight& inputLight, WindowSize viewport,
        std::span<const Object3D> objects, std::span<const LocalLight> lights,
        std::span<const detail3d::StaticSceneItem> staticItems = {});
    void EndFrame(float gpuMs, float simDt) noexcept;
    void Detach(SceneRenderer3D& renderer) noexcept;
    static McpSceneInspector& Active();
    bool ReadState(Window& window, McpGameState& state) const;
    [[nodiscard]] std::optional<RenderStats3D> LastRenderStats() const noexcept;
    void SetCamera(const McpCameraCommand& cmd);
    void SetSettings(const McpSettingsCommand& cmd);
    void SetSun(const McpSunCommand& cmd);

    [[nodiscard]] bool HasEdits() const noexcept { return !edits_.empty(); }

    const Edit* Find(std::uint64_t id) noexcept {
        if (edits_.empty()) return nullptr;
        const auto it = edits_.find(id);
        if (it == edits_.end()) return nullptr;
        it->second.seen = true;
        return &it->second;
    }

private:
    void Inspect(McpSceneRequest& request, const detail3d::ResourceStore3D& resources,
        std::span<const Object3D> objects, std::span<const LocalLight> lights,
        std::span<const detail3d::StaticSceneItem> staticItems);

    SceneRenderer3D* renderer_ = nullptr;
    WindowSize viewport_{};
    bool rendered_ = false, freeCamera_ = false, orbit_ = false;
    std::optional<float> angle_;
    std::unordered_map<std::uint64_t, Edit> edits_;
    PerfMonitor perf_;
    std::chrono::steady_clock::time_point lastFrame_ = std::chrono::steady_clock::now();
};

} // namespace gck
