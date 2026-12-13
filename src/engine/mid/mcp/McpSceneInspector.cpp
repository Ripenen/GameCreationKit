#include "mid/mcp/McpSceneInspector.hpp"

#include "GameApi.hpp"
#include "mid/mcp/McpToolRegistry.hpp"
#include "mid/renderer3d/ObjectGeometry.hpp"
#include "mid/renderer3d/StaticSceneBvh3D.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <stdexcept>

namespace gck {
namespace {

using Json = nlohmann::json;
using Tool = McpSceneRequest::Tool;

struct ToolSpec {
    Tool tool;
    const char* name;
    const char* description;
    bool readOnly = true;
};

constexpr ToolSpec tools[] = {
    {Tool::List, "list_objects", "Page through world objects. Filter by query or inspector visibility."},
    {Tool::Find, "find_object", "Search part names, cooked asset paths and material names by substring."},
    {Tool::Get, "get_object", "Inspect a world instance by ID, including its world bounding sphere."},
    {Tool::Transform, "set_transform", "Override world transform for rendering only. Rotation is XYZ radians applied YXZ. Use reset to follow the game again.", false},
    {Tool::Visibility, "set_visibility", "Show or hide a world instance in rendering and shadows only.", false},
    {Tool::Highlight, "highlight_object", "Toggle a bright orange highlight for a world instance.", false},
    {Tool::Pick, "pick_object", "Approximate ray pick against world spheres. Use full unscaled screenshot pixels from top left. Set preserveAspect=false for stretched output."},
    {Tool::Lights, "list_lights", "Read the global light and a page of submitted local lights."},
};

Json MakeSchema(Tool tool) {
    Json props = Json::object(), required = Json::array();
    const auto add = [&](const char* key, Json property, bool mandatory = false) {
        props[key] = std::move(property);
        if (mandatory) required.push_back(key);
    };
    const Json pixel = {{"type", "integer"}, {"minimum", 0}, {"maximum", UINT32_MAX}};
    const Json boolean = {{"type", "boolean"}};
    if (tool == Tool::List || tool == Tool::Find || tool == Tool::Lights) {
        add("offset", pixel);
        add("limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 128}, {"default", 32}});
        if (tool != Tool::Lights) {
            add("query", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}, tool == Tool::Find);
            add("visible", boolean);
        }
    } else if (tool == Tool::Pick) {
        add("x", pixel, true);
        add("y", pixel, true);
        add("preserveAspect", boolean);
    } else {
        add("id", {{"type", "integer"}, {"minimum", 1}, {"maximum", INT64_MAX}}, true);
        if (tool == Tool::Transform) {
            const Json vec = {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}};
            for (auto key : {"position", "rotation", "scale"}) add(key, vec);
            add("reset", boolean);
        }
        if (tool == Tool::Visibility) add("visible", boolean, true);
        if (tool == Tool::Highlight) add("enabled", boolean, true);
    }
    return {{"type", "object"}, {"properties", std::move(props)}, {"required", std::move(required)},
        {"additionalProperties", false}};
}

const Json& Schema(Tool tool) {
    static const auto schemas = [] {
        std::array<Json, std::size(tools)> result;
        for (const auto& spec : tools) result[static_cast<std::size_t>(spec.tool)] = MakeSchema(spec.tool);
        return result;
    }();
    return schemas[static_cast<std::size_t>(tool)];
}

bool Contains(std::string_view text, std::string_view query) noexcept {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : int(c); };
    return std::search(text.begin(), text.end(), query.begin(), query.end(),
        [&](char a, char b) { return lower(a) == lower(b); }) != text.end();
}

Json Vector(Vec3 v) { return Json::array({v.x, v.y, v.z}); }
Json Color(Color3f c) { return Json::array({c.r, c.g, c.b}); }

Json ObjectJson(const McpSceneRequest::Item& item, bool detail) {
    Json result = {{"id", item.id}, {"name", item.source ? item.source->name : item.material},
        {"assetPath", item.source ? item.source->assetPath : ""}, {"material", item.material},
        {"visible", item.visible}, {"highlighted", item.highlighted}, {"position", Vector(item.transform.position)}};
    if (detail) {
        const auto& q = item.transform.rotation;
        result["rotationQuaternion"] = Json::array({q.x, q.y, q.z, q.w});
        result["scale"] = Vector(item.transform.scale);
        result["mesh"] = {{"index", item.mesh.index}, {"generation", item.mesh.generation}};
        result["bounds"] = {{"center", Vector(item.center)}, {"radius", item.radius}};
        result["baseColor"] = Color(item.baseColor);
        result["colorTint"] = Color(item.tint);
    }
    return result;
}

} // namespace

std::optional<Vec3> ParseMcpVec3(const nlohmann::json& arr) {
    if (!arr.is_array() || arr.size() != 3 ||
        !arr[0].is_number() || !arr[1].is_number() || !arr[2].is_number()) {
        return std::nullopt;
    }
    const Vec3 v{arr[0].get<float>(), arr[1].get<float>(), arr[2].get<float>()};
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
        return std::nullopt;
    }
    return v;
}

McpObjectId::McpObjectId() noexcept {
    static std::atomic<std::uint64_t> next{1};
    value = next.fetch_add(1, std::memory_order_relaxed);
}

void McpSceneRequest::AppendTools(Json& list) {
    for (const auto& spec : tools) {
        list.push_back({{"name", spec.name}, {"description", spec.description},
            {"inputSchema", Schema(spec.tool)}, {"annotations", {{"readOnlyHint", spec.readOnly}}}});
    }
}

std::shared_ptr<McpSceneRequest> McpSceneRequest::Parse(std::string_view name, const Json& args) {
    const auto spec = std::find_if(std::begin(tools), std::end(tools), [&](auto& t) { return name == t.name; });
    if (spec == std::end(tools)) throw McpInvalidParamsError("Unknown tool");
    auto request = std::make_shared<McpSceneRequest>();
    auto& r = *request;
    r.tool = spec->tool;
    const auto& schema = Schema(r.tool);
    const auto& props = schema["properties"];
    for (const auto& key : schema["required"]) {
        if (!args.contains(key.get_ref<const std::string&>())) throw McpInvalidParamsError("Missing required scene argument");
    }
    for (const auto& [key, val] : args.items()) {
        if (!props.contains(key)) throw McpInvalidParamsError("Unknown scene argument");
        const auto& rule = props[key];
        if (rule["type"] == "integer") {
            if (!val.is_number_integer() || val.get<std::int64_t>() < rule["minimum"].get<std::int64_t>() ||
                val.get<std::int64_t>() > rule["maximum"].get<std::int64_t>()) {
                throw McpInvalidParamsError("Scene integer out of range");
            }
            if (key == "id") r.id = val.get<std::uint64_t>();
            else if (key == "x") r.x = val.get<std::uint32_t>();
            else if (key == "y") r.y = val.get<std::uint32_t>();
            else if (key == "offset") r.offset = val.get<std::uint32_t>();
            else r.limit = val.get<std::uint32_t>();
        } else if (rule["type"] == "boolean") {
            if (!val.is_boolean()) throw McpInvalidParamsError("Expected a boolean");
            if (key == "visible") r.visible = val.get<bool>();
            else if (key == "enabled") r.enabled = val.get<bool>();
            else if (key == "preserveAspect") r.preserveAspect = val.get<bool>();
            else r.reset = val.get<bool>();
        } else if (key == "query") {
            if (!val.is_string() || val.get_ref<const std::string&>().empty() ||
                val.get_ref<const std::string&>().size() > 256) throw McpInvalidParamsError("Expected query of 1..256 bytes");
            r.query = val.get<std::string>();
        } else {
            const auto v = ParseMcpVec3(val);
            if (!v) throw McpInvalidParamsError("Expected finite [x,y,z]");
            if (key == "position") r.position = v;
            else if (key == "rotation") r.rotation = v;
            else r.scale = v;
        }
    }
    const bool hasTransform = r.position || r.rotation || r.scale;
    if (r.tool == Tool::Transform && r.reset == hasTransform) {
        throw McpInvalidParamsError("Supply transform fields or reset=true, exclusively");
    }
    if (r.tool != Tool::Lights) r.items.reserve(r.tool == Tool::List || r.tool == Tool::Find ? r.limit : 1);
    else r.lights.reserve(r.limit);
    return request;
}

Json McpSceneRequest::Result() const {
    if (error) std::rethrow_exception(error);
    if (!executed) throw std::runtime_error("No 3D scene rendered in this frame");
    if (tool != Tool::List && tool != Tool::Find && tool != Tool::Lights) {
        if (!items.empty()) return ObjectJson(items.front(), true);
        if (tool == Tool::Pick) return {{"id", nullptr}};
        throw std::runtime_error("Object ID not present in this scene");
    }
    Json result = {{"offset", offset}, {"total", total}};
    Json page = Json::array();
    if (tool == Tool::Lights) {
        result["global"] = {{"direction", Vector(sun.direction)}, {"color", Color(sun.color)}, {"intensity", sun.intensity}};
        for (const auto& l : lights) {
            page.push_back({{"type", l.type == LightType::Spot ? "spot" : "point"},
                {"position", Vector(l.position)}, {"direction", Vector(l.direction)}, {"color", Color(l.color)},
                {"intensity", l.intensity}, {"range", l.range}, {"castShadows", l.castShadows}});
        }
        result["lights"] = std::move(page);
    } else {
        for (const auto& item : items) page.push_back(ObjectJson(item, false));
        result["objects"] = std::move(page);
    }
    return result;
}

thread_local McpSceneInspector* McpSceneInspector::current = nullptr;

bool McpSceneInspector::Begin(SceneRenderer3D& renderer, const detail3d::ResourceStore3D& resources,
    const Camera3D& inputCamera, const GlobalLight& inputLight, WindowSize viewport,
    std::span<const Object3D> objects, std::span<const LocalLight> lights,
    std::span<const detail3d::StaticSceneItem> staticItems) {
    if (rendered_ || !viewport.width || !viewport.height) return false;
    rendered_ = true;
    if (renderer_ && renderer_ != &renderer) Detach(*renderer_);
    renderer_ = &renderer;
    viewport_ = viewport;
    if (!freeCamera_) camera = inputCamera;
    light = inputLight;
    if (angle_) {
        const float horizontal = std::hypot(light.direction.x, light.direction.z);
        light.direction.x = std::cos(*angle_) * horizontal;
        light.direction.z = std::sin(*angle_) * horizontal;
    }
    if (pending) {
        auto request = std::move(pending);
        try {
            Inspect(*request, resources, objects, lights, staticItems);
            request->executed = true;
        } catch (...) {
            request->error = std::current_exception();
        }
    }
    return true;
}

void McpSceneInspector::EndFrame(float gpuMs, float simDt) noexcept {
    pending.reset();
    if (!rendered_ && renderer_) Detach(*renderer_);
    rendered_ = false;
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (!std::exchange(it->second.seen, false)) it = edits_.erase(it);
        else ++it;
    }
    const auto now = std::chrono::steady_clock::now();
    const float wallDt = std::chrono::duration<float>(now - lastFrame_).count();
    lastFrame_ = now;
    perf_.Update(wallDt, gpuMs);
    if (orbit_ && angle_ && simDt > 0.0f) *angle_ = std::remainder(*angle_ + simDt * 0.1f, 6.2831853f);
}

void McpSceneInspector::Detach(SceneRenderer3D& renderer) noexcept {
    if (renderer_ != &renderer) return;
    renderer_ = nullptr;
    freeCamera_ = orbit_ = false;
    angle_.reset();
    edits_.clear();
}

void McpSceneInspector::Inspect(McpSceneRequest& r, const detail3d::ResourceStore3D& resources,
    std::span<const Object3D> objects, std::span<const LocalLight> lights,
    std::span<const detail3d::StaticSceneItem> staticItems) {
    if (r.tool == Tool::Lights) {
        r.sun = light;
        r.total = lights.size();
        if (r.offset < lights.size()) {
            const auto page = lights.subspan(r.offset, std::min(r.limit, lights.size() - r.offset));
            r.lights.assign(page.begin(), page.end());
        }
        return;
    }

    Vec3 ray{};
    float nearest = camera.farPlane;
    float nearLimit = camera.nearPlane;
    if (r.tool == Tool::Pick) {
        if (r.x >= r.window.width || r.y >= r.window.height) throw std::runtime_error("Pixel outside window");
        const float aspect = float(viewport_.width) / float(viewport_.height);
        const float w = float(r.window.width), h = float(r.window.height);
        const float nx = (2.0f * float(r.x) + 1.0f - w) / (r.preserveAspect ? std::min(w, h * aspect) : w);
        const float ny = (h - 2.0f * float(r.y) - 1.0f) / (r.preserveAspect ? std::min(h, w / aspect) : h);
        if (std::abs(nx) > 1 || std::abs(ny) > 1) return;
        const float tangent = std::tan(camera.fovYRadians * 0.5f);
        ray = Normalize(camera.Forward() + camera.Right() * (nx * aspect * tangent) +
            camera.Up() * (ny * tangent), camera.Forward());
        const float depth = Dot(ray, camera.Forward());
        nearest /= depth;
        nearLimit /= depth;
    }

    const bool page = r.tool == Tool::List || r.tool == Tool::Find;
    const auto inspectObject = [&](const Object3D& obj) -> bool {
        const auto id = obj.mcpId.value;
        if (!id || (r.id && r.id != id)) return false;
        const auto* edit = Find(id);
        const bool visible = !edit || edit->visible;
        if (page) {
            if (r.visible && visible != *r.visible) return false;
            const auto& src = obj.mcpSource;
            if (!r.query.empty() && !(src && (Contains(src->name, r.query) || Contains(src->assetPath, r.query))) &&
                !(obj.material && Contains(obj.material->name, r.query))) return false;
            if (r.total++ < r.offset || r.items.size() >= r.limit) return false;
        }
        if (r.tool == Tool::Pick && !visible) return false;
        if (r.tool == Tool::Transform || r.tool == Tool::Visibility || r.tool == Tool::Highlight) {
            auto& target = edits_[id];
            if (r.tool == Tool::Transform) {
                if (r.reset) target.transform.reset();
                else {
                    if (!target.transform) target.transform = obj.transform;
                    if (r.position) target.transform->position = *r.position;
                    if (r.rotation) target.transform->SetRotationEuler(*r.rotation);
                    if (r.scale) target.transform->scale = *r.scale;
                }
            } else if (r.tool == Tool::Visibility) target.visible = *r.visible;
            else target.highlight = r.enabled;
            if (!target.transform && target.visible && !target.highlight) edits_.erase(id);
            edit = Find(id);
        }
        const auto& transform = edit && edit->transform ? *edit->transform : obj.transform;
        detail3d::ObjectGeometry geometry{};
        bool valid = false;
        if (!page) {
            if (const auto* mesh = resources.FindMesh(obj.Mesh())) {
                valid = detail3d::BuildObjectGeometry(obj, *mesh, transform, geometry);
            }
        }
        if (r.tool == Tool::Pick) {
            if (!valid) return false;
            const Vec3 delta = geometry.center - camera.position;
            const float along = Dot(delta, ray);
            const float disc = geometry.radius * geometry.radius - LengthSq(delta - ray * along);
            if (disc < 0) return false;
            const float root = std::sqrt(disc);
            const float t = along - root >= nearLimit ? along - root : along + root;
            if (t < nearLimit || t >= nearest) return false;
            nearest = t;
            r.items.clear();
        }
        r.items.push_back({id, obj.mcpSource, obj.material ? obj.material->name : "", obj.Mesh(), transform,
            valid ? geometry.center : transform.position, valid ? geometry.radius : 0.0f,
            !edit || edit->visible, edit && edit->highlight,
            obj.material ? obj.material->baseColor : Color3f{}, obj.colorTint});
        return r.id != 0;
    };

    for (const auto& item : staticItems) {
        if (inspectObject(item.object)) return;
    }
    for (const auto& obj : objects) {
        if (inspectObject(obj)) return;
    }
}

std::optional<RenderStats3D> McpSceneInspector::LastRenderStats() const noexcept {
    if (!renderer_) {
        return std::nullopt;
    }
    return renderer_->LastFrameStats();
}

bool McpSceneInspector::ReadState(Window& window, McpGameState& state) const {
    if (!renderer_) return false;
    state.perf = perf_.Snapshot();
    // With at most 60 samples, the nearest-rank 99th percentile is the maximum.
    static_assert(PerfMonitor::HistoryCount < 100);
    for (const float ms : perf_.FrameTimeHistoryMs()) {
        if (ms <= 0.0f) continue;
        if (!state.minFrameTimeMs || ms < state.minFrameTimeMs) state.minFrameTimeMs = ms;
        state.maxFrameTimeMs = std::max(state.maxFrameTimeMs, ms);
    }
    state.p99FrameTimeMs = state.maxFrameTimeMs;
    state.render = renderer_->LastFrameStats();
    state.windowSize = window.ClientSize();
    state.renderSize = viewport_;
    state.cursorLocked = window.IsCursorLocked();
    state.rendererLodBias = renderer_->LodBias();
    state.settings.msaa = renderer_->GetMsaaMode();
    state.settings.shadows = renderer_->GetShadowQuality();
    state.settings.ssaoEnabled = renderer_->Ssao().enabled;
    state.settings.bloomEnabled = renderer_->PostProcess().bloomIntensity > 0;
    state.settings.postAa = renderer_->PostProcess().aaMode;
    state.wireframe = renderer_->DebugWireframe();
    state.debugView = renderer_->DebugView();
    state.cameraPos = camera.position;
    state.cameraYaw = camera.yawRadians;
    state.cameraPitch = camera.pitchRadians;
    state.cameraFovY = camera.fovYRadians;
    state.freeCamera = freeCamera_;
    state.sunDir = light.direction;
    state.sunAngle = std::atan2(light.direction.z, light.direction.x);
    state.sunOrbitEnabled = orbit_;
    return true;
}

void McpSceneInspector::SetCamera(const McpCameraCommand& cmd) {
    if (cmd.mode == McpCameraCommand::Mode::Vehicle) throw std::runtime_error("Vehicle mode requires game support");
    if (cmd.mode == McpCameraCommand::Mode::Player) {
        if (cmd.position || cmd.lookAt || cmd.yawRadians || cmd.pitchRadians || cmd.fovYRadians) {
            throw std::runtime_error("Player mode restores the game camera and cannot override its pose");
        }
        freeCamera_ = false;
        return;
    }
    freeCamera_ = true;
    if (cmd.position) camera.position = *cmd.position;
    if (cmd.yawRadians) camera.yawRadians = *cmd.yawRadians;
    if (cmd.pitchRadians) camera.pitchRadians = std::clamp(*cmd.pitchRadians, -1.56f, 1.56f);
    if (cmd.lookAt) camera.LookAt(*cmd.lookAt);
    if (cmd.fovYRadians) camera.fovYRadians = *cmd.fovYRadians;
}

void McpSceneInspector::SetSettings(const McpSettingsCommand& cmd) {
    if (cmd.saveToDisk || cmd.renderScale || cmd.preset || cmd.showPerfWindow || cmd.cursorLocked) {
        throw std::runtime_error("Presets, render scale, persistence, HUD and cursor require game support");
    }
    if (!cmd.msaa && !cmd.shadows && !cmd.lodQuality && !cmd.wireframe && !cmd.debugView &&
        !cmd.ssaoEnabled && !cmd.bloomEnabled && !cmd.postAa) {
        throw std::runtime_error("Expected a renderer setting");
    }
    auto& renderer = *renderer_;
    if (cmd.msaa && MsaaSampleCount(*cmd.msaa) > MsaaSampleCount(renderer.MaxSupportedMsaaMode())) {
        throw std::runtime_error("Unsupported MSAA sample count");
    }
    if ((cmd.msaa && *cmd.msaa != renderer.GetMsaaMode()) ||
        (cmd.shadows && *cmd.shadows != renderer.GetShadowQuality())) {
        renderer.Gpu().WaitIdle();
        if (cmd.msaa) renderer.SetMsaaMode(*cmd.msaa);
        if (cmd.shadows) renderer.SetShadowQuality(*cmd.shadows);
    }
    if (cmd.lodQuality) renderer.SetLodBias(LodQualityBias(*cmd.lodQuality));
    if (cmd.wireframe) renderer.SetDebugWireframe(*cmd.wireframe);
    if (cmd.debugView) renderer.SetDebugView(*cmd.debugView);
    if (cmd.ssaoEnabled) {
        auto ssao = renderer.Ssao();
        ssao.enabled = *cmd.ssaoEnabled;
        renderer.SetSsao(ssao);
    }
    if (cmd.bloomEnabled || cmd.postAa) {
        auto post = renderer.PostProcess();
        if (cmd.bloomEnabled) post.bloomIntensity = *cmd.bloomEnabled ? PostProcessSettings{}.bloomIntensity : 0.0f;
        if (cmd.postAa) post.aaMode = *cmd.postAa;
        renderer.SetPostProcess(post);
    }
}

void McpSceneInspector::SetSun(const McpSunCommand& cmd) {
    if (std::hypot(light.direction.x, light.direction.z) < 1e-6f) {
        throw std::runtime_error("Vertical light has no azimuth");
    }
    if (cmd.angleRadians) angle_ = *cmd.angleRadians;
    if (cmd.orbitEnabled) {
        orbit_ = *cmd.orbitEnabled;
        if (!angle_ && orbit_) angle_ = std::atan2(light.direction.z, light.direction.x);
    }
}

McpSceneInspector& McpSceneInspector::Active() {
    if (!current || !current->renderer_) throw std::runtime_error("No active 3D scene");
    return *current;
}

void IGame::ApplyMcpCamera(EngineContextView, const McpCameraCommand& cmd) { McpSceneInspector::Active().SetCamera(cmd); }
void IGame::ApplyMcpSettings(EngineContextView, const McpSettingsCommand& cmd) { McpSceneInspector::Active().SetSettings(cmd); }
void IGame::ApplyMcpSun(const McpSunCommand& cmd) { McpSceneInspector::Active().SetSun(cmd); }

} // namespace gck
