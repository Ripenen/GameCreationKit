#pragma once

#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"
#include "mid/Material.hpp"

#include <cstdint>

namespace gck {

// Extension for Material configuring Metallic-Roughness PBR illumination (URP Lit model)
// and optional PBR texture maps (registered in SceneRenderer3D).
struct Illumination {
    bool enabled = true;
    float metallic = 0.0f;         // [0..1] 0 = dielectric, 1 = metal.
    float roughness = 0.5f;        // [0..1] 0.04 = mirror-smooth, 1 = rough matte.
    float ao = 1.0f;               // [0..1] ambient occlusion multiplier.
    float normalStrength = 1.0f;   // Tangent-space normal map strength.
    float emissive = 0.0f;         // Linear HDR emissive radiance multiplier.
    float uvScale = 1.0f;          // UV tiling factor.
    float opacity = 1.0f;          // [0..1] < 0.995 routes object to back-to-front alpha-blended translucent pass.

    // Optional PBR texture handles (invalid handle = use neutral default texture):
    TextureHandle albedoMap{};            // sRGB RGBA8 albedo texture.
    TextureHandle normalMap{};            // Linear tangent-space normal map.
    TextureHandle metallicRoughnessMap{}; // Linear packed ORM texture (R=AO, G=Roughness, B=Metallic).

    // Optional 2-layer slope blending (e.g., sand dunes on flat ground, rock on steep slopes):
    bool slopeBlendEnabled = false;
    float slopeUvScale = 1.0f;            // UV tiling factor for slope layer.
    float slopeNormalStrength = 1.0f;     // Tangent-space normal map strength for slope layer.
    float slopeStartCos = 0.965f;         // N.y where slope layer starts blending in (~15 deg).
    float slopeEndCos = 0.86f;            // N.y where slope layer reaches 100% (~31 deg).
    TextureHandle slopeAlbedoMap{};       // sRGB RGBA8 albedo texture for steep slopes.
    TextureHandle slopeNormalMap{};       // Linear tangent-space normal map for steep slopes.
    float indexOfRefraction = 1.0f;       // DXR translucent surfaces: 1 = straight through, water 1.333, glass 1.5.
};

// Scene-level directional (global) light, CSM range, and IBL intensity parameters.
struct GlobalLight {
    Vec3 direction{0.5f, -1.0f, 0.3f}; // Ray travel direction (from light toward the scene).
    Color3f color{1.0f, 0.96f, 0.88f};
    float intensity = 2.8f;
    float iblIntensity = 1.05f;
    float shadowMaxDistance = 42.0f;   // Far distance covered by Cascaded Shadow Maps.
    float cascadeSplitLambda = 0.65f;  // Practical split blend [0=linear, 1=logarithmic].
};

enum class LightType : std::uint8_t {
    Point = 0,
    Spot = 1,
};

// Local Point or Spot light evaluated in the forward PBR pass.
struct LocalLight {
    LightType type = LightType::Point;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, -1.0f, 0.0f}; // Used when type == LightType::Spot.
    Color3f color{1.0f, 0.85f, 0.65f};
    float intensity = 0.0f;            // Default off so `LocalLight{}` is cleanly disabled.
    float range = 0.0f;                // Default 0 so `LocalLight{}` is culled immediately.
    float innerConeRadians = 0.35f;    // Used when type == LightType::Spot.
    float outerConeRadians = 0.55f;    // Used when type == LightType::Spot.
    bool castShadows = false;          // Renders Spot (1 slice) or Point (6 cube faces) depth shadow maps.
    float shadowBias = 0.0012f;        // Depth comparison bias for local light shadow maps.
    float priority = 0.0f;             // Importance bias (>0 boosts light & shadow priority, <0 lowers it; 2^priority).
};

// Procedural skybox and atmospheric depth fog parameters (also drives IBL baking).
struct AtmosphereSettings {
    Color3f skyZenithColor{0.10f, 0.26f, 0.58f};
    Color3f skyHorizonColor{0.62f, 0.76f, 0.92f};
    Color3f groundHorizonColor{0.22f, 0.24f, 0.28f};
    float sunDiscRadius = 0.032f;  // Angular radius in radians.
    float sunDiscIntensity = 6.5f; // Linear HDR radiance for sun disc (triggers bloom).
    float fogStart = 11.0f;        // Distance where atmospheric fog begins.
    float fogDensity = 0.022f;     // Exponential-squared fog density.
    float cloudCoverage = 0.0f;    // [0..1] 0 disables procedural cel clouds.
    float cloudScale = 1.0f;       // Spatial frequency multiplier for sky clouds.
    Color3f cloudColor{1.0f, 0.96f, 0.88f};
    Color3f cloudShadowColor{0.62f, 0.68f, 0.78f};

    // Sandy / visibility-limiting fog & ground-hugging height haze parameters:
    Color3f fogColor{0.86f, 0.75f, 0.56f}; // sRGB fog tint when fogColorWeight > 0.
    float fogColorWeight = 0.0f;           // [0..1] 0 = sky gradient only, 1 = dedicated sandy fog + sun scatter.
    float fogEnd = 0.0f;                   // > fogStart caps visibility cleanly to fogMaxOpacity; 0 = unbounded exp2.
    float fogMaxOpacity = 1.0f;            // [0..1] Maximum fog opacity at/beyond fogEnd.
    float fogHeightBase = 0.0f;            // World Y baseline for ground-hugging dust haze.
    float fogHeightFalloff = 0.0f;         // Exponential vertical decay rate (1/m); 0 disables height haze.
    float fogHeightDensity = 0.0f;         // Density of ground-hugging dust haze layer.
    float fogSunScatter = 0.35f;           // Forward sun-scattering glow in sandy fog.
    float fogHorizonHeight = 0.22f;        // Skybox elevation band blended into sandy haze.

    bool operator==(const AtmosphereSettings&) const noexcept = default;
};

// Screen-Space Ambient Occlusion parameters (half-res hemisphere AO + bilateral blur).
struct SsaoSettings {
    bool enabled = true;
    float radius = 0.65f;     // World-space occlusion sampling radius.
    float bias = 0.035f;      // View-space depth bias to prevent self-occlusion.
    float intensity = 1.35f;  // Occlusion strength exponent/multiplier.
};

enum class ToneMappingMode : std::uint8_t {
    AcesFilmic = 0,
    Neutral = 1,
};

enum class PostAaMode : std::uint8_t {
    Off = 0,
    Fxaa = 1,
    FxaaHigh = 2,
    Smaa = 3,
};

// HDR tone mapping, bloom, color grading, film effects, and anti-aliasing post-processing parameters.
struct PostProcessSettings {
    float exposure = 1.05f;
    float postExposure = 0.0f;         // EV stops (-2.0 .. +2.0) applied before tone mapping.
    float bloomThreshold = 1.05f;
    float bloomSoftKnee = 0.55f;
    float bloomIntensity = 0.28f;
    float vignetteIntensity = 0.14f;
    ToneMappingMode toneMapping = ToneMappingMode::AcesFilmic;
    PostAaMode aaMode = PostAaMode::Smaa;

    // Color adjustments & white balance
    float gamma = 1.0f;                // Midtone gamma curve (0.6 .. 1.6; <1 darker shadows, >1 brighter midtones).
    float contrast = 0.0f;             // Perceptual contrast adjustment (-1.0 .. +1.0).
    float saturation = 0.0f;           // Color saturation adjustment (-1.0 .. +1.0).
    float temperature = 0.0f;          // White balance temperature (-1.0 cool .. +1.0 warm).
    float tint = 0.0f;                 // White balance tint (-1.0 green .. +1.0 magenta).

    // Split toning (soft-light shadow & highlight tinting)
    Color3f splitShadows{0.50f, 0.50f, 0.50f};
    Color3f splitHighlights{0.50f, 0.50f, 0.50f};
    float splitBalance = 0.0f;         // Shadow/highlight pivot shift (-1.0 .. +1.0).
    float splitStrength = 0.0f;        // Split toning blend factor (0.0 .. 1.0).

    // Lens & film effects
    float chromaticAberration = 0.0f;  // Radial R/B edge fringe (0.0 .. 1.0).
    float filmGrainIntensity = 0.0f;   // Animated luminance-weighted film grain (0.0 .. 0.25).
    float filmGrainResponse = 0.65f;   // Dampens grain on bright highlights (0.0 .. 1.0).
};

} // namespace gck
