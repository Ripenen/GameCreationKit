#pragma once

#include "core/Math3D.hpp"
#include "mid/Mesh3D.hpp"

#include <NRI.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace gck::detail3d {

inline constexpr std::uint32_t ShadowMapSize = 2048;
inline constexpr std::uint32_t CascadeCount = 3;
inline constexpr std::uint32_t FarShadowSlot = CascadeCount;
inline constexpr std::uint32_t ShadowMapCount = CascadeCount + 1;
inline constexpr std::array<std::uint32_t, ShadowMapCount> ShadowCascadeSizes{2048u, 1024u, 512u, 1024u};
inline constexpr std::uint8_t MsaaSamples = 4;
inline constexpr nri::Format HdrFormat = nri::Format::RGBA16_SFLOAT;
inline constexpr nri::Format LdrFormat = nri::Format::RGBA8_UNORM;
inline constexpr nri::Format NormalFormat = nri::Format::RGBA16_SFLOAT;
inline constexpr nri::Format ShadowFormat = nri::Format::D16_UNORM;
inline constexpr std::uint32_t BloomMipCount = 5;
inline constexpr std::uint32_t MaxMaterialTextures = 256;
inline constexpr std::uint32_t MaxLocalLights = 64;
inline constexpr std::uint32_t BrdfLutSize = 128;
inline constexpr std::uint32_t IrradianceCubeSize = 32;
inline constexpr std::uint32_t PrefilterCubeSize = 128;
inline constexpr std::uint32_t PrefilterMipCount = 5;

inline constexpr std::uint32_t DefaultAlbedoSlot = 0;
inline constexpr std::uint32_t DefaultNormalSlot = 1;
inline constexpr std::uint32_t DefaultOrmSlot = 2;

struct alignas(16) GpuSceneConstants {
    Mat4 view;
    Mat4 viewProj;
    Mat4 invViewProj;
    Mat4 cascadeViewProj[ShadowMapCount]; // [0..2] = CSM cascades, [3] = cached Far Shadow Map
    Vec4 cascadeSplits;                   // x=s0, y=s1, z=s2, w=reserved
    Vec4 cameraPosAndLightCount;          // xyz=cameraPos, w=localLightCount
    Vec4 lightDirAndPower;                // xyz=toLightDir, w=intensity
    Vec4 lightColorAndSunPower;           // rgb=lightColor, w=sunDiscIntensity
    Vec4 iblParams;                       // x=iblIntensity, y=prefilterMaxMip, z=sunDiscRadius, w=fogStart
    Vec4 skyZenithAndFogDensity;          // rgb=skyZenith, w=fogDensity
    Vec4 skyHorizonAndInvW;               // rgb=skyHorizon, w=1/viewportWidth
    Vec4 groundHorizonAndInvH;            // rgb=groundHorizon, w=1/viewportHeight
    Vec4 featureFlags;                    // x=ssaoEnabled (1 or 0), y=celEnabled (1 or 0), z=cloudCoverage, w=cloudScale
    Vec4 cascadeTexelSizes;               // xyz=world texel size for cascades 0..2, w=reserved
    Vec4 cascadeInvSizes;                 // xyz=1/size for cascades 0..2, w=cascade0ZSpan (world meters for PCSS)
    Vec4 farShadowParams;                 // x=farTexelWorld, y=1/farSize, z=farMaxDistance, w=farEnabled (1 or 0)
    Vec4 celBands;                        // x=shadowThreshold, y=midThreshold, z=bandSoftness, w=shadowTintStrength
    Vec4 celShadowTintAndSpec;   // rgb=shadowTint, w=specularThreshold
    Vec4 celSpecRimHatch;        // x=specularIntensity, y=rimIntensity, z=rimPower, w=hatchingIntensity
    Vec4 celRimColorAndHatchScale; // rgb=rimColor, w=hatchingScale
    Vec4 cloudColorAndPad;       // rgb=cloudColor, w=debugViewMode (0=Final, 1=Shadow, 2=SSAO, 3=Normals, 4=Depth)
    Vec4 cloudShadowColorAndPad; // rgb=cloudShadowColor, w=0
    Vec4 fogColorAndWeight;      // rgb=sRGB fogColor, w=fogColorWeight
    Vec4 fogRangeAndHeight;      // x=fogEnd, y=fogMaxOpacity, z=fogHeightBase, w=fogHeightFalloff
    Vec4 fogExtraParams;         // x=fogHeightDensity, y=fogSunScatter, z=fogHorizonHeight, w=0
};

struct alignas(16) GpuObjectData {
    Mat4 world;
    Mat4 normalMatrix;
    Vec4 baseColorAndLit;                 // rgb=sRGB base*tint, a=litEnabled
    Vec4 pbrParams;                       // x=metallic, y=roughness, z=ao, w=normalStrength
    Vec4 shadowParams;                    // x=receive, y=bias, z=normalBias, w=strength
    Vec4 materialExtra;                   // x=emissive, y=uvScale, z=slopeNormalStrength, w=reserved
    std::uint32_t textureIndices[4];      // x=albedo, y=normal, z=orm, w=reserved
    Vec4 slopeBlendParams;                // x=enabled (0/1), y=slopeUvScale, z=slopeStartCos, w=slopeEndCos
    std::uint32_t slopeTextureIndices[4]; // x=slopeAlbedo, y=slopeNormal, zw=reserved
};

struct alignas(16) GpuLocalLight {
    Vec4 positionAndRange; // xyz=worldPos, w=range
    Vec4 colorAndPower;    // rgb=sRGB color, w=intensity
    Vec4 dirAndType;       // xyz=spotDir, w=type (0=Point, 1=Spot)
    Vec4 coneParams;       // x=cosInner, y=cosOuter, zw=0
};

struct alignas(16) GpuSsaoConstants {
    Mat4 proj;
    Mat4 invProj;
    Vec4 screenParams; // fullW, fullH, halfW, halfH
    Vec4 ssaoParams;   // radius, bias, intensity, enabled
};

struct alignas(16) GpuPostCompositeConstants {
    Vec4 toneParams;    // x=exposure, y=bloomIntensity, z=vignetteIntensity, w=toneMappingMode
    Vec4 screenParams;  // x=offscreenW, y=offscreenH, z=1/offscreenW, w=1/offscreenH
    Vec4 projParams;    // x=1/proj00, y=1/proj11, z=proj22, w=proj23
    Vec4 outlineParams; // x=outlineEnabled, y=thicknessPx, z=depthThreshold, w=normalThreshold
    Vec4 outlineExtra;  // x=albedoEdgeIntensity, y=fadeStart, z=fadeEnd, w=celEnabled
    Vec4 outlineColor;  // rgb=outlineColor, w=0
    Vec4 fogParams;     // x=fogStart, y=fogEnd, z=fogDensity, w=fogMaxOpacity
};

static_assert(sizeof(GpuPostCompositeConstants) == 112,
    "GpuPostCompositeConstants layout must match HLSL CompositeConstants");

struct DrawRootConstants {
    std::uint32_t baseInstance = 0;
    std::uint32_t cascadeIndex = 0;
};

struct alignas(16) IblBakeConstants {
    Vec4 skyZenithAndSize;
    Vec4 skyHorizonAndRoughness;
    Vec4 groundHorizonColor;
};

static_assert(sizeof(GpuObjectData) == 240, "GpuObjectData layout must match HLSL ObjectData");
static_assert(sizeof(GpuLocalLight) == 64, "GpuLocalLight layout must match HLSL GpuLocalLight");

struct alignas(16) GpuParticleConstants {
    Mat4 viewProj;
    Vec4 cameraRightAndNear;   // xyz = camera right, w = nearPlane
    Vec4 cameraUpAndFar;       // xyz = camera up, w = farPlane
    Vec4 cameraPosAndFogStart; // xyz = camera world pos, w = fogStart
    Vec4 fogColorAndDensity;   // rgb = linear fog horizon color, w = fogDensity
    Vec4 fogRangeAndOpacity;   // x = fogEnd, y = fogMaxOpacity, z = fogHeightBase, w = fogHeightFalloff
    Vec4 fogHeightAndScatter;  // x = fogHeightDensity, y = fogSunScatter, z = fogColorWeight, w = 0
};

struct alignas(16) GpuParticleData {
    Vec4 posAndSize;              // xyz = worldPos, w = size
    Vec4 velAndRotation;          // xyz = worldVelocity, w = rotation (radians)
    Vec4 color;                   // rgb = linear HDR color, a = opacity
    Vec4 visualParams;            // x = velocityStretch, y = softness, z = flipbookProgress, w = shape
    std::uint32_t textureGrid[4]; // x = textureSlot (0xFFFFFFFF if procedural), y = cols, z = rows, w = blendMode
};

static_assert(sizeof(GpuParticleData) == 80, "GpuParticleData layout must match HLSL ParticleData");

inline constexpr std::array<nri::VertexAttributeDesc, 4> Vertex3DAttributes{{
    {.d3d = {"POSITION", 0}, .vk = {0}, .offset = static_cast<std::uint32_t>(offsetof(Vertex3D, position)),
        .format = nri::Format::RGB32_SFLOAT, .streamIndex = 0},
    {.d3d = {"NORMAL", 0}, .vk = {1}, .offset = static_cast<std::uint32_t>(offsetof(Vertex3D, normal)),
        .format = nri::Format::RGB32_SFLOAT, .streamIndex = 0},
    {.d3d = {"TANGENT", 0}, .vk = {2}, .offset = static_cast<std::uint32_t>(offsetof(Vertex3D, tangent)),
        .format = nri::Format::RGBA32_SFLOAT, .streamIndex = 0},
    {.d3d = {"TEXCOORD", 0}, .vk = {3}, .offset = static_cast<std::uint32_t>(offsetof(Vertex3D, u)),
        .format = nri::Format::RG32_SFLOAT, .streamIndex = 0},
}};

inline constexpr nri::VertexStreamDesc Vertex3DStream{
    .bindingSlot = 0,
    .stepRate = nri::VertexStreamStepRate::PER_VERTEX,
    .stride = sizeof(Vertex3D),
};

inline constexpr nri::VertexInputDesc Vertex3DInput{
    .attributes = Vertex3DAttributes.data(),
    .attributeNum = static_cast<std::uint8_t>(Vertex3DAttributes.size()),
    .streams = &Vertex3DStream,
    .streamNum = 1,
};

} // namespace gck::detail3d
