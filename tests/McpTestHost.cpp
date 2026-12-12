#include "GameApi.hpp"
#include "core/Random.hpp"
#include "mid/HdrRenderPass3D.hpp"
#include "mid/Physics.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/Shadow.hpp"
#include "mid/mcp/McpProfiler.hpp"
#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpToolRegistry.hpp"
#endif

#include <NRIAgilitySDK.h>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

class DummyVolumetricPass final : public gck::IHdrRenderPass3D {
public:
    const char* DebugName() const noexcept override { return "Volumetric lighting"; }
    void OnMsaaChanged(std::uint8_t) override {}
    void PrepareFrame(const gck::HdrPassContext&) override {}
    void DrawHdr(nri::CommandBuffer&, const gck::HdrPassContext&) override {}
};

class TestGame final : public gck::IGame {
    std::unique_ptr<gck::SceneRenderer3D> renderer;
    std::unique_ptr<DummyVolumetricPass> volumetricPass;
    std::unique_ptr<gck::Physics> physics;
    std::unique_ptr<gck::PhysicsCharacter> character;
    std::vector<gck::Object3D> objects;
    gck::Camera3D camera{};
    gck::LocalLight lamp{};

    std::uint64_t updateCount = 0;
    double simTime = 0.0;
    std::string currentLevel = "Start";
    float moverX = 0.0f;
    std::uint32_t wHeldFrames = 0;
    std::uint32_t wPressedCount = 0;
    std::uint32_t wReleasedCount = 0;
    std::uint32_t ePressedCount = 0;
    std::uint64_t lastSeed = 0;
    std::uint64_t rolledValue = 0;

    void ResetScenarioState() {
        moverX = 0.0f;
        wHeldFrames = 0;
        wPressedCount = 0;
        wReleasedCount = 0;
        ePressedCount = 0;
    }

    void Initialize(gck::EngineContextView engine) override {
        renderer = gck::SceneRenderer3D::Create(engine.gpu);
        renderer->SetShadowQuality(gck::ShadowQuality::Off);
        renderer->SetMsaaMode(gck::MsaaMode::Off);
        volumetricPass = std::make_unique<DummyVolumetricPass>();
        renderer->AddHdrPass(volumetricPass.get());
        camera.position = {0, 0, 5};
        camera.pitchRadians = 0;
        lamp.position = {1, 2, 2};
        lamp.range = 10;
        lamp.intensity = 4;

        const gck::Mesh3DData cube = gck::BuildCubeMesh();
        const gck::MeshLodLevel lod1{.indices = cube.indices, .minScreenSize = 0.0f};
        const gck::MeshHandle mesh = renderer->RegisterMeshWithLods(cube, std::span<const gck::MeshLodLevel>(&lod1, 1), 0.5f);

        auto mat = gck::Material::Create("Test stone", {0.72f, 0.36f, 0.24f});
        mat->AddExtension<gck::Illumination>(gck::Illumination{.metallic = 0.0f, .roughness = 0.65f});
        mat->AddExtension<gck::Shadow>(gck::Shadow{.cast = true, .receive = true});
        objects.emplace_back(mesh, gck::Transform3D{}, mat);
#ifdef GCK_ENABLE_MCP
        objects.front().mcpSource = std::make_shared<gck::McpObjectSource>("Block", "models/block.gmdl");
#endif
        objects.push_back(objects.front());
        objects.back().transform.position.x = 2;

        physics = gck::Physics::Create();
        physics->AddBox(objects[0], gck::BoxColliderDesc{
            .halfExtents = {0.5f, 0.5f, 0.5f},
            .motionType = gck::MotionType::Static,
        });
        physics->AddSphere(objects[1].transform, gck::SphereColliderDesc{
            .radius = 0.5f,
            .motionType = gck::MotionType::Dynamic,
        });
        character = physics->CreateCharacter(gck::CharacterPhysicsDesc{
            .position = {0.0f, -0.9f, 0.0f},
        });
    }

    void Update(gck::EngineContextView engine, float dt) override {
        ++updateCount;
        simTime += static_cast<double>(dt);
        if (physics) {
            physics->Step(dt);
        }
        {
            const gck::ScopedCpuProfileScope aiScope("TestAI");
            const auto& input = engine.window.Input();
            if (input.WasPressed(gck::Key::R) && objects.size() == 2) {
                objects.erase(objects.begin());
            }
            if (input.WasPressed(gck::Key::W)) {
                ++wPressedCount;
            }
            if (input.IsDown(gck::Key::W)) {
                ++wHeldFrames;
                moverX += dt * 2.0f + gck::GlobalRandom().NextFloat01() * 0.01f;
            }
            if (input.WasReleased(gck::Key::W)) {
                ++wReleasedCount;
            }
            if (input.WasPressed(gck::Key::E)) {
                ++ePressedCount;
            }
        }
    }

    void ApplyMcpRandomSeed(gck::EngineContextView, std::uint64_t seed) override {
        lastSeed = seed;
        rolledValue = gck::GlobalRandom().NextU64();
        ResetScenarioState();
    }

#ifdef GCK_ENABLE_MCP
    void RegisterMcpTools(gck::McpToolRegistry& registry) override {
        registry.Register(
            gck::McpToolSpec{
                .name = "load_level",
                .description = "Switch test level and reset deterministic scenario counters",
                .inputSchema = {
                    {"type", "object"},
                    {"properties", {{"level", {{"type", "string"}, {"minLength", 1}}}}},
                    {"required", nlohmann::json::array({"level"})},
                    {"additionalProperties", false},
                },
                .readOnly = false,
                .defaultArgKey = "level",
            },
            [this](gck::EngineContextView, const nlohmann::json& args) {
                if (!args.contains("level") || !args["level"].is_string() ||
                    args["level"].get_ref<const std::string&>().empty()) {
                    throw gck::McpInvalidParamsError("load_level requires a non-empty string 'level'");
                }
                currentLevel = args["level"].get<std::string>();
                ResetScenarioState();
                return gck::McpToolResult::Json({
                    {"level", currentLevel},
                    {"moverX", moverX},
                });
            });

        registry.RegisterJson(
            "get_game_state",
            [this](gck::EngineContextView, const nlohmann::json&) {
                return nlohmann::json{
                    {"level", currentLevel},
                    {"updateCount", updateCount},
                    {"simTime", simTime},
                    {"moverX", moverX},
                    {"wHeldFrames", wHeldFrames},
                    {"wPressedCount", wPressedCount},
                    {"wReleasedCount", wReleasedCount},
                    {"ePressedCount", ePressedCount},
                    {"lastSeed", lastSeed},
                    {"rolledValue", rolledValue},
                };
            },
            "Inspect custom TestGame state for MCP verification",
            {{"type", "object"}, {"additionalProperties", false}},
            true);

        registry.Register(
            "fail_tool",
            [](gck::EngineContextView, const nlohmann::json&) -> gck::McpToolResult {
                throw std::runtime_error("Simulated game tool failure");
            },
            "Always fails with a runtime error for sequence error-handling tests",
            {{"type", "object"}, {"additionalProperties", false}});
    }
#endif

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

    void Shutdown() noexcept override {
        if (renderer && volumetricPass) {
            renderer->RemoveHdrPass(volumetricPass.get());
        }
        volumetricPass.reset();
        character.reset();
        physics.reset();
        renderer.reset();
    }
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
