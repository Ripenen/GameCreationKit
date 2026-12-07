#pragma once

#include "mid/Illumination.hpp"

namespace gck {

// Cel-shaded diffuse/specular/rim lighting parameters (evaluated by the dedicated StylizedCel pipeline).
struct StylizedCelSettings {
    bool enabled = true;
    float shadowThreshold = 0.20f;
    float midThreshold = 0.48f;
    float bandSoftness = 0.035f;
    Color3f shadowTint{0.28f, 0.36f, 0.56f};
    float shadowTintStrength = 0.52f;
    float specularThreshold = 0.55f;
    float specularIntensity = 0.85f;
    float rimIntensity = 0.0f;
    float rimPower = 3.2f;
    Color3f rimColor{1.0f, 0.95f, 0.82f};
};

// Object-locked triplanar cross-hatching in shadowed & occluded regions.
struct StylizedHatchingSettings {
    bool enabled = true;
    float intensity = 0.48f;
    float scale = 6.5f;
};

// Post-process 4x MSAA isotropic 3x3 Sobel + 1/Z Laplacian ink outlines.
struct StylizedOutlineSettings {
    bool enabled = true;
    float thickness = 1.45f;
    float depthThreshold = 0.028f;
    float normalThreshold = 0.40f;
    float fadeStart = 160.0f;
    float fadeEnd = 270.0f;
    Color3f color{0.06f, 0.05f, 0.07f};
};

// Self-contained stylized / cel-shading effect pack combining cel lighting, cross-hatching,
// comic ink outlines, and hue-preserving Neutral tone mapping.
struct StylizedPostEffects {
    bool enabled = false;
    StylizedCelSettings cel{};
    StylizedHatchingSettings hatching{};
    StylizedOutlineSettings outline{};
    bool useNeutralToneMapping = true;

    bool IsCelShadingActive() const noexcept { return enabled && cel.enabled; }
    bool IsHatchingActive() const noexcept { return enabled && cel.enabled && hatching.enabled && hatching.intensity > 0.001f; }
    bool IsOutlineActive() const noexcept { return enabled && outline.enabled; }
};

} // namespace gck
