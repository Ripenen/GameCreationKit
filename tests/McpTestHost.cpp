#include "GameApi.hpp"
#include "mid/SceneRenderer3D.hpp"

#include <NRIAgilitySDK.h>

#include <cstdio>
#include <thread>

namespace {

class TestGame final : public gck::IGame {
    std::unique_ptr<gck::SceneRenderer3D> renderer;
    std::vector<gck::Object3D> objects;
    gck::Camera3D camera{};
    gck::LocalLight lamp{};

    void Initialize(gck::EngineContextView engine) override {
        renderer = gck::SceneRenderer3D::Create(engine.gpu);
        renderer->SetShadowQuality(gck::ShadowQuality::Off);
        renderer->SetMsaaMode(gck::MsaaMode::Off);
        camera.position = {0, 0, 5};
        camera.pitchRadians = 0;
        lamp.position = {1, 2, 2};
        lamp.range = 10;
        lamp.intensity = 4;
        objects.emplace_back(renderer->RegisterMesh(gck::BuildCubeMesh()), gck::Transform3D{},
            gck::Material::Create("Test stone"));
#ifdef GCK_ENABLE_MCP
        objects.front().mcpSource = std::make_shared<gck::McpObjectSource>("Block", "models/block.gmdl");
#endif
        objects.push_back(objects.front());
        objects.back().transform.position.x = 2;
    }
    void Update(gck::EngineContextView engine, float) override {
        if (engine.window.Input().WasPressed(gck::Key::R) && objects.size() == 2) {
            objects.erase(objects.begin());
        }
    }
    bool QueryMcpState(gck::EngineContextView engine, gck::McpGameState&) const override {
        // Exercise an already running task that outlives the queue timeout.
        if (engine.window.Input().IsDown(gck::Key::T)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5200));
        }
        return false;
    }
    void RenderOffscreen(nri::CommandBuffer& commands, gck::WindowSize) override {
        renderer->RenderOffscreenPasses(commands, camera, {640, 360}, {}, objects, {&lamp, 1});
    }
    void DrawOverlay(nri::CommandBuffer& commands, gck::WindowSize, nri::Format format) override {
        renderer->Draw(commands, format);
    }
    void Shutdown() noexcept override { renderer.reset(); }
};

} // namespace

int main() {
    try {
        TestGame game;
        return gck::RunEngine(game, L"MCP inspector test");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
