#include "mid/SceneRenderer3D.hpp"
#include "mid/Animation.hpp"
#include <NRIAgilitySDK.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <stdexcept>

using namespace gck;

namespace {
struct Headless final : Window {
    InputState input{};
    bool PollEvents() override { return true; }
    void WaitForEvents() override {}
    void RequestClose() override {}
    WindowSize ClientSize() const override { return {}; }
    bool IsInactive() const override { return false; }
    void* NativeHandle() const override { return nullptr; }
    const InputState& Input() const override { return input; }
    void SetCursorLocked(bool) override {}
    bool IsCursorLocked() const override { return false; }
};

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Capture final : IPresentPass3D {
    static constexpr WindowSize size{640, 360};
    static constexpr unsigned bytes = size.width * size.height * 4;
    const nri::CoreInterface& core;
    NriBuffer buffer;

    explicit Capture(GpuContext& gpu) : core(gpu.Core()) {
        CheckNri(core.CreateCommittedBuffer(gpu.Device(), nri::MemoryLocation::HOST_READBACK, 0, {.size = bytes},
                                            buffer.Out(core)),
                 "Create readback");
    }
    void DrawPresent(nri::CommandBuffer& cmd, const PresentPassContext& ctx) override {
        nri::TextureBarrierDesc b{
            .texture = ctx.ldrTexture,
            .before = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .after = {nri::AccessBits::COPY_SOURCE, nri::Layout::COPY_SOURCE, nri::StageBits::COPY},
            .mipNum = 1,
            .layerNum = 1,
            .planes = nri::PlaneBits::COLOR};
        core.CmdBarrier(cmd, {.textures = &b, .textureNum = 1});
        core.CmdReadbackTextureToBuffer(
            cmd, *buffer, {0, size.width * 4, bytes}, *ctx.ldrTexture,
            {.width = size.width, .height = size.height, .depth = 1, .planes = nri::PlaneBits::COLOR});
        std::swap(b.before, b.after);
        core.CmdBarrier(cmd, {.textures = &b, .textureNum = 1});
    }
    std::vector<unsigned char> Pixels() {
        auto* p = static_cast<unsigned char*>(core.MapBuffer(*buffer, 0, bytes));
        Require(p != nullptr, "Readback failed");
        std::vector<unsigned char> pixels(p, p + bytes);
        core.UnmapBuffer(*buffer);
        return pixels;
    }
};
} // namespace

int main(int argc, char**) try {
    Headless window;
    auto gpu = GpuContext::Create(window);
    auto renderer = SceneRenderer3D::Create(*gpu);
    Require(renderer->GetRenderMode() == RenderMode3D::Raster, "Default mode changed");
    if (!renderer->SupportsRayTracing()) {
        Require(!renderer->SetRenderMode(RenderMode3D::PathTracing), "DXR must reject unsupported hardware");
        std::puts("SKIP: DXR 1.1 unavailable");
        return 77;
    }
    Capture capture(*gpu);
    renderer->SetPresentPass(&capture);
    renderer->Warmup(Capture::size, nri::Format::RGBA8_UNORM);
    auto sphere = renderer->RegisterMesh(BuildSphereMesh(.75f, 64, 32));
    Object3D floor(renderer->RegisterMesh(BuildPlaneMesh(12, 12)));
    renderer->SetStaticObjects({&floor, 1});
    auto red = Material::Create("red", {.96f, .12f, .09f});
    auto mirror = Material::Create("metal");
    auto& pbr = mirror->AddExtension<Illumination>();
    pbr.metallic = 1;
    pbr.roughness = .085f;
    std::vector<Object3D> objects;
    objects.emplace_back(sphere, Transform3D{.position = {-.85f, .75f, 0}}, red);
    objects.emplace_back(sphere, Transform3D{.position = {.85f, .75f, 0}}, mirror);
    Camera3D camera{.position = {0, 1.9f, 4.2f}};
    camera.LookAt({0, .74f, 0});
    GlobalLight light{.direction = {.65f, -1, -.28f}};
    std::vector<LocalLight> lamps;
    auto draw = [&](unsigned expected, const char* output = nullptr) {
        gpu->ExecuteImmediate([&](nri::CommandBuffer& cmd) {
            renderer->RenderOffscreenPasses(cmd, camera, Capture::size, light, objects, lamps);
            if (output) renderer->Draw(cmd, nri::Format::RGBA8_UNORM);
        });
        Require(renderer->LastFrameStats().accumulatedSamples == expected, "Unexpected history count");
        if (!output) return std::vector<unsigned char>{};
        auto pixels = capture.Pixels();
        if (argc > 1) {
            std::ofstream file(output, std::ios::binary);
            file.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
            Require(file.good(), "Write failed");
        }
        unsigned redPixels = 0;
        for (size_t i = 0; i < pixels.size(); i += 4)
            redPixels += pixels[i] > 80 && pixels[i] > 2 * pixels[i + 1];
        std::printf("%s: %u red pixels\n", output, redPixels);
        Require(redPixels > 1500, "Red sphere missing");
        return pixels;
    };
    auto raster = draw(0, "raster.rgba");
    Require(renderer->SetRenderMode(RenderMode3D::RayTracing), "RT unavailable");
    auto rt = draw(1, "rt.rgba");
    Require(rt != raster, "RT matched raster exactly");
    const unsigned char solidRed[]{255, 0, 0, 255};
    red->baseColor = {1, 1, 1};
    auto& surface = red->AddExtension<Illumination>();
    surface.albedoMap = renderer->CreateTexture(1, 1, solidRed);
    draw(1, "textured.rgba");
    Require(renderer->UnloadTexture(surface.albedoMap), "Unload albedo failed");
    surface.albedoMap = {};
    red->baseColor = {.96f, .12f, .09f};
    renderer->SetRenderMode(RenderMode3D::PathTracing);
    draw(1, "pt-msaa.rgba");
    renderer->SetRenderMode(RenderMode3D::RayTracing);
    renderer->SetMsaaMode(MsaaMode::Off);
    renderer->Warmup(Capture::size, nri::Format::RGBA8_UNORM);
    Require(renderer->SetRenderMode(RenderMode3D::PathTracing), "PT unavailable");
    renderer->SetPathTracingDenoising(false);
    auto raw = draw(1, "raw.rgba");
    auto raw2 = draw(2, "raw2.rgba");
    renderer->SetPathTracingDenoising(true);
    renderer->SetRenderMode(RenderMode3D::RayTracing);
    renderer->SetRenderMode(RenderMode3D::PathTracing);
    auto first = draw(1, "first.rgba");
    renderer->SetPathTracingDenoising(false);
    Require(draw(2, "after-filter.rgba") == raw2, "Filter changed the sample history");
    renderer->SetPathTracingDenoising(true);
    for (unsigned i = 3; i < 32; ++i)
        draw(i);
    auto pt = draw(32, "pt.rgba");
    Require(pt != first && pt != rt, "PT accumulation missing");
    auto noise = [](const auto& pixels) {
        std::uint64_t total = 0;
        for (unsigned y = 155; y < 195; ++y) {
            for (unsigned x = 224; x < 274; ++x) {
                const auto i = 4 * (y * Capture::size.width + x);
                total += std::abs(int(pixels[i]) - int(pixels[i + 4]));
            }
        }
        return total;
    };
    std::printf("Spatial variation: raw %llu, filtered %llu, 32 spp %llu\n", noise(raw), noise(first), noise(pt));
    Require(noise(first) < noise(raw), "Denoising did not reduce spatial noise");
    Require(noise(pt) < noise(first), "Accumulation did not reduce spatial noise");
    if (argc > 1) {
        for (unsigned i = 33; i < 256; ++i)
            draw(i);
        draw(256, "pt256.rgba");
    }
    camera.position.x += .1f;
    draw(1);
    draw(2);
    objects.front().transform.position.x -= .2f;
    draw(1);
    red->baseColor.g = .5f;
    draw(1);
    light.intensity += 1;
    draw(1);
    draw(2);
    lamps.emplace_back(LocalLight{.position = {0, 3, 1}, .intensity = 12, .range = 8, .castShadows = true});
    draw(1);
    draw(2);
    lamps.front().type = LightType::Spot;
    draw(1);
    lamps.clear();
    draw(1);
    red->baseColor.g = .12f;
    pbr.metallic = 0;
    pbr.opacity = .08f;
    auto materialFrame = [&](const char* name) {
        for (unsigned i = 1; i < 32; ++i) draw(i);
        return draw(32, name);
    };
    auto straight = materialFrame("transparent.rgba");
    pbr.indexOfRefraction = 1.5f;
    auto glass = materialFrame("glass.rgba");
    Require(glass != straight, "Glass did not refract PT rays");
    renderer->SetRenderMode(RenderMode3D::RayTracing);
    auto rtGlass = draw(1, "rt-glass.rgba");
    pbr.indexOfRefraction = 1.333f;
    Require(draw(1, "rt-water.rgba") != rtGlass, "RT ignored water IOR");

    auto mesh = BuildSphereMesh(.75f, 32, 16);
    std::vector<SkinVertexWeights> weights(mesh.vertices.size());
    for (size_t i = 0; i < weights.size(); ++i) {
        const auto blend = static_cast<std::uint8_t>(255 * std::clamp(mesh.vertices[i].position.y + .5f, 0.f, 1.f));
        weights[i].joints[1] = 1;
        weights[i].weights[0] = 255 - blend;
        weights[i].weights[1] = blend;
    }
    auto skinned = renderer->RegisterSkinnedMesh(mesh, weights);
    Mat4 bones[2][2]{{Mat4Identity(), Mat4Identity()}, {Mat4Identity(), Mat4Identity()}};
    for (unsigned i = 0; i < 2; ++i) {
        objects[i].SetMesh(skinned);
        auto& pose = objects[i].AddExtension<SkinnedPose>();
        pose.skinMatrices = bones[i];
        pose.jointCount = 2;
    }
    auto bind = draw(1, "bind.rgba");
    Require(renderer->LastFrameStats().skinnedDispatches == 2 &&
            renderer->LastFrameStats().skinnedVertices == 2 * mesh.vertices.size(), "Missing DXR skinning");
    bones[0][1] = Mat4Translation({-.35f,.48f,0});
    auto moved = draw(1, "skinned.rgba");
    Require(moved != bind, "Skinning did not move geometry");
    bones[0][1] = Mat4Identity();
    Require(draw(1, "restored.rgba") == bind, "Restoring pose left stale geometry");
    renderer->SetRenderMode(RenderMode3D::PathTracing);
    draw(1);
    draw(2);
    bones[1][1] = Mat4Translation({.4f,0,0});
    draw(1, "skinned-glass.rgba");
    draw(2);
    renderer->SetRenderMode(RenderMode3D::Raster);
    draw(0);
    renderer->SetRenderMode(RenderMode3D::PathTracing);
    draw(1);
    for (auto& obj : objects) {
        obj.RemoveExtension<SkinnedPose>();
        obj.SetMesh(sphere);
    }
    pbr.opacity = 1;
    Require(renderer->UnregisterMesh(skinned), "Could not retire skinned mesh");
    draw(1);
    Require(renderer->UnregisterMesh(sphere), "Could not retire shared mesh");
    auto replacement = renderer->RegisterMesh(BuildCubeMesh(1.3f));
    for (auto& obj : objects)
        obj.SetMesh(replacement);
    draw(1);
    draw(2);
    objects.resize(20, objects.front());
    draw(1);
    draw(2);
    Require(renderer->SetRenderMode(RenderMode3D::Raster), "Raster unavailable");
    draw(0);
    std::puts("PASS");
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
