// Shared 3D scene structures, resources, D16_UNORM CSM (PCSS near + soft Tent PCF mid/far) +
// cached Far Shadow Map sampling, procedural sky/clouds, and surface evaluation.

static const float PI = 3.14159265359;
static const uint CASCADE_COUNT = 3u;
static const uint FAR_SHADOW_SLOT = 3u;

cbuffer SceneConstants : register(b0, space0) {
    float4x4 view;
    float4x4 viewProj;
    float4x4 invViewProj;
    float4x4 cascadeViewProj[4];     // [0..2] = CSM cascades, [3] = cached Far Shadow Map
    float4 cascadeSplits;            // x = split0, y = split1, z = split2 (maxDistance), w = bypassTemporalShadow (1.0 for viewmodel)
    float4 cameraPos;                // xyz = camera world position, w = localLightCount (as float)
    float4 lightDir;                 // xyz = normalized vector from surface toward light, w = light intensity
    float4 lightColor;               // rgb = sRGB directional light color, w = sunDiscIntensity
    float4 iblParams;                // x = iblIntensity, y = prefilterMaxMip, z = sunDiscRadius, w = fogStart
    float4 skyZenithColor;           // rgb = sRGB sky zenith, w = fogDensity
    float4 skyHorizonColor;          // rgb = sRGB sky horizon, w = invViewportWidth
    float4 groundHorizonColor;       // rgb = sRGB lower sky / ground reflection, w = invViewportHeight
    float4 featureFlags;             // x = ssaoEnabled, y = celEnabled, z = cloudCoverage, w = cloudScale
    float4 cascadeTexelSizes;        // xyz = world-space texel size for cascades 0..2, w = reserved
    float4 cascadeInvSizes;          // xyz = 1/size for cascades 0..2, w = cascade0ZSpan (world meters for PCSS)
    float4 farShadowParams;          // x = farTexelWorld, y = 1/farSize, z = farMaxDistance, w = farEnabled
    float4 celBands;                 // x = shadowThreshold, y = midThreshold, z = bandSoftness, w = shadowTintStrength
    float4 celShadowTintAndSpec;     // rgb = shadowTint, w = specularThreshold
    float4 celSpecRimHatch;          // x = specularIntensity, y = rimIntensity, z = rimPower, w = hatchingIntensity
    float4 celRimColorAndHatchScale; // rgb = rimColor, w = hatchingScale
    float4 cloudColorAndPad;         // rgb = cloudColor, w = debugViewMode (0=Final, 1=Shadow, 2=SSAO, 3=Normals, 4=Depth)
    float4 cloudShadowColorAndPad;   // rgb = cloudShadowColor, w = 0
    float4 fogColorAndWeight;        // rgb = sRGB fogColor, w = fogColorWeight
    float4 fogRangeAndHeight;        // x = fogEnd, y = fogMaxOpacity, z = fogHeightBase, w = fogHeightFalloff
    float4 fogExtraParams;           // x = fogHeightDensity, y = fogSunScatter, z = fogHorizonHeight, w = 0
};

struct ObjectData {
    float4x4 world;
    float4x4 normalMatrix;
    float4 baseColorAndLit;    // rgb = sRGB base color * tint, a = illumination enabled (1.0 or 0.0)
    float4 pbrParams;          // x = metallic, y = roughness, z = ao, w = normalStrength
    float4 shadowParams;       // x = receiveShadow (1.0 or 0.0), y = depthBias, z = normalBias, w = strength
    float4 materialExtra;      // x = emissive, y = uvScale, z = slopeNormalStrength, w = reserved
    uint4 textureIndices;      // x = albedoIdx, y = normalIdx, z = ormIdx, w = reserved
    float4 slopeBlendParams;   // x = enabled (0/1), y = slopeUvScale, z = slopeStartCos, w = slopeEndCos
    uint4 slopeTextureIndices; // x = slopeAlbedoIdx, y = slopeNormalIdx, zw = reserved
};

struct GpuLocalLight {
    float4 positionAndRange; // xyz = world position, w = range
    float4 colorAndPower;    // rgb = sRGB color, w = intensity
    float4 dirAndType;       // xyz = normalized spot direction, w = type (0 = Point, 1 = Spot)
    float4 coneParams;       // x = cosInner, y = cosOuter, zw = reserved
};

StructuredBuffer<ObjectData> objects : register(t0, space0);
Texture2D<float> shadowMap0 : register(t1, space0);
TextureCube<float4> irradianceMap : register(t2, space0);
TextureCube<float4> prefilteredEnvMap : register(t3, space0);
Texture2D<float2> brdfLut : register(t4, space0);
Texture2D<float> ssaoMap : register(t5, space0);
StructuredBuffer<GpuLocalLight> localLights : register(t6, space0);
StructuredBuffer<uint> instanceIndices : register(t7, space0);
Texture2D<float> shadowMap1 : register(t8, space0);
Texture2D<float> shadowMap2 : register(t9, space0);
Texture2D<float> farShadowMap : register(t10, space0);
Texture2D<float2> temporalShadowMap : register(t11, space0);

Texture2D<float4> materialTextures[256] : register(t0, space2);

cbuffer DrawConstants : register(b0, space1) {
    uint baseInstance;
    uint cascadeIndex;
};

SamplerComparisonState shadowSampler : register(s0, space1);
SamplerState materialSampler : register(s1, space1);
SamplerState iblSampler : register(s2, space1);

struct VertexInput {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
    uint instanceId : SV_InstanceID;
};

struct VertexOutput {
    precise float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float4 worldTangent : TEXCOORD2;
    float2 uv : TEXCOORD3;
    nointerpolation uint objectIdx : TEXCOORD4;
    float3 hatchPos : TEXCOORD5;
    float3 localNormal : TEXCOORD6;
};

struct DepthNormalVertexOutput {
    precise float4 position : SV_Position;
    float3 viewNormal : TEXCOORD0;
    float viewDist : TEXCOORD1;
    nointerpolation float outlineMask : TEXCOORD2;
};

struct SkyboxVertexOutput {
    float4 position : SV_Position;
    float2 ndc : TEXCOORD0;
};

float3 SrgbToLinear(float3 srgb) {
    float3 c = max(srgb, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(hi, lo, step(c, 0.04045));
}

float3 Mod289_3(float3 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
float2 Mod289_2(float2 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
float3 Permute3(float3 x) { return Mod289_3(((x * 34.0) + 1.0) * x); }

float SimplexNoise2D(float2 v) {
    const float4 C = float4(0.211324865405187, 0.366025403784439, -0.577350269189626, 0.024390243902439);
    float2 i = floor(v + dot(v, C.yy));
    float2 x0 = v - i + dot(i, C.xx);
    float2 i1 = (x0.x > x0.y) ? float2(1.0, 0.0) : float2(0.0, 1.0);
    float4 x12 = x0.xyxy + C.xxzz;
    x12.xy -= i1;
    i = Mod289_2(i);
    float3 p = Permute3(Permute3(i.y + float3(0.0, i1.y, 1.0)) + i.x + float3(0.0, i1.x, 1.0));
    float3 m = max(0.5 - float3(dot(x0, x0), dot(x12.xy, x12.xy), dot(x12.zw, x12.zw)), 0.0);
    m = m * m;
    m = m * m;
    float3 x = 2.0 * frac(p * C.www) - 1.0;
    float3 h = abs(x) - 0.5;
    float3 ox = floor(x + 0.5);
    float3 a0 = x - ox;
    m *= 1.79284291400159 - 0.85373472095314 * (a0 * a0 + h * h);
    float3 g;
    g.x = a0.x * x0.x + h.x * x0.y;
    g.yz = a0.yz * x12.xz + h.yz * x12.yw;
    return 130.0 * dot(m, g) * 0.5 + 0.5;
}

float CloudFbm2(float2 p) {
    static const float2x2 octaveRot = float2x2(0.80, -0.60, 0.60, 0.80);
    float v = 0.65 * SimplexNoise2D(p);
    p = mul(octaveRot, p) * 2.03 + float2(17.3, 9.1);
    v += 0.35 * SimplexNoise2D(p);
    return v;
}

float CloudFbm3(float2 p) {
    static const float2x2 octaveRot = float2x2(0.80, -0.60, 0.60, 0.80);
    float v = 0.57 * SimplexNoise2D(p);
    p = mul(octaveRot, p) * 2.03 + float2(17.3, 9.1);
    v += 0.29 * SimplexNoise2D(p);
    p = mul(octaveRot, p) * 2.03 + float2(17.3, 9.1);
    v += 0.14 * SimplexNoise2D(p);
    return v;
}

float3 EvaluateSandFogColor(float3 rayDir) {
    float3 dir = normalize(rayDir);
    float3 sandBase = SrgbToLinear(fogColorAndWeight.rgb);
    float3 sunColor = SrgbToLinear(lightColor.rgb);
    float3 sunDir = normalize(lightDir.xyz);
    float sunCos = saturate(dot(dir, sunDir));
    float sunScatter = (pow(sunCos, 5.0) * 0.45 + pow(sunCos, 24.0) * 0.35) * fogExtraParams.y;
    return sandBase + sunColor * sunScatter;
}

float3 EvaluateAtmosphere(float3 rayDir, bool includeSkyDetails) {
    float3 dir = normalize(rayDir);
    float3 zenith = SrgbToLinear(skyZenithColor.rgb);
    float3 horizon = SrgbToLinear(skyHorizonColor.rgb);
    float3 ground = SrgbToLinear(groundHorizonColor.rgb);
    float3 sunColor = SrgbToLinear(lightColor.rgb);
    float3 sunDir = normalize(lightDir.xyz);

    float up = dir.y;
    float3 sky;
    if (up >= 0.0) {
        float t = pow(saturate(up), 0.55);
        sky = lerp(horizon, zenith, t);
    } else {
        float t = pow(saturate(-up), 0.45);
        sky = lerp(horizon * 0.85, ground, t);
    }

    float sunCos = dot(dir, sunDir);
    float sunGlow = pow(saturate(sunCos), 12.0) * 0.35 + pow(saturate(sunCos), 96.0) * 0.65;
    float horizonBoost = exp(-abs(up) * 5.0);
    sky += sunColor * (sunGlow * (0.65 + 0.55 * horizonBoost));

    float horizonBand = 0.0;
    if (fogColorAndWeight.w > 0.001 && fogExtraParams.z > 0.001) {
        horizonBand = (dir.y <= 0.0) ? 1.0 : pow(1.0 - smoothstep(0.0, fogExtraParams.z, dir.y), 1.6);
    }

    if (includeSkyDetails) {
        float sunRadius = max(iblParams.z, 0.004);
        float outerScale = featureFlags.y > 0.5 ? 1.08 : 1.45;
        float cosOuter = cos(sunRadius * outerScale);
        float cosInner = cos(sunRadius);
        float disc = smoothstep(cosOuter, cosInner, sunCos);
        sky += sunColor * (disc * lightColor.w);

        if (featureFlags.z > 0.001 && dir.y > 0.01) {
            float2 cloudUv = (dir.xz / (dir.y + 0.24)) * (1.85 * max(featureFlags.w, 0.1));
            float2 warp = float2(CloudFbm2(cloudUv * 0.45 + 3.1), CloudFbm2(cloudUv * 0.45 + 9.4)) - 0.5;
            float2 warpedUv = cloudUv + warp * 0.55;
            float density = CloudFbm3(warpedUv);
            float threshold = 1.0 - saturate(featureFlags.z);
            float cloudMask = smoothstep(threshold - 0.065, threshold + 0.065, density);
            float horizonFade = smoothstep(0.01, 0.22, dir.y);
            cloudMask *= horizonFade;
            cloudMask *= (1.0 - horizonBand * fogColorAndWeight.w * 0.75);

            if (cloudMask > 0.001) {
                float shadowSample = CloudFbm2(warpedUv + sunDir.xz * 0.14);
                float litStep = smoothstep(-0.05, 0.06, density - shadowSample + 0.025);
                float3 cloudLit = SrgbToLinear(cloudColorAndPad.rgb);
                float3 cloudShade = SrgbToLinear(cloudShadowColorAndPad.rgb);
                float3 cloudCol = lerp(cloudShade, cloudLit, litStep);
                sky = lerp(sky, cloudCol, cloudMask * 0.90);
            }
        }
    }

    if (horizonBand > 0.001) {
        float3 sandHaze = EvaluateSandFogColor(dir);
        sky = lerp(sky, sandHaze, saturate(horizonBand * fogColorAndWeight.w * fogRangeAndHeight.y));
    }

    return sky;
}

float3 FresnelSchlickRoughness(float cosTheta, float3 F0, float roughness) {
    return F0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0) - F0) *
        pow(saturate(1.0 - cosTheta), 5.0);
}

// Bit-exact invariant world & clip position shared across DepthOnly, DepthNormal, and Main VS
// so Early-Z LESS_EQUAL never rejects pixels due to 1-ULP FMA/reassociation differences.
precise float4 ComputeInvariantWorldPos(float4x4 world, float3 localPos) {
    precise float4 wp = mul(world, float4(localPos, 1.0));
    return wp;
}

precise float4 ComputeInvariantClipPos(precise float4 worldPos) {
    precise float4 cp = mul(viewProj, worldPos);
    return cp;
}

// Cascade 0 PCSS: 4x GatherRed (exact 16-texel 4x4 blocker search with full lit/shadowed early-outs)
// driving a variable-radius C2-smooth 4x4 Cubic/Tent hardware PCF — crisp at contact, soft further away.
float SampleCascade0Pcss(float2 shadowUv, float compareDepth) {
    float texel = cascadeInvSizes.x;

    float4 g0 = shadowMap0.GatherRed(iblSampler, shadowUv + float2(-texel, -texel));
    float4 g1 = shadowMap0.GatherRed(iblSampler, shadowUv + float2( texel, -texel));
    float4 g2 = shadowMap0.GatherRed(iblSampler, shadowUv + float2(-texel,  texel));
    float4 g3 = shadowMap0.GatherRed(iblSampler, shadowUv + float2( texel,  texel));

    float4 m0 = float4(g0 < compareDepth);
    float4 m1 = float4(g1 < compareDepth);
    float4 m2 = float4(g2 < compareDepth);
    float4 m3 = float4(g3 < compareDepth);

    float blockerCount = dot(m0 + m1 + m2 + m3, float4(1.0, 1.0, 1.0, 1.0));
    if (blockerCount < 0.5) {
        return 1.0;
    }
    if (blockerCount > 15.5) {
        return 0.0;
    }

    float blockerSum = dot(g0, m0) + dot(g1, m1) + dot(g2, m2) + dot(g3, m3);
    float avgBlockerDepth = blockerSum / blockerCount;
    float worldDist = max(compareDepth - avgBlockerDepth, 0.0) * cascadeInvSizes.w;
    float penumbraTexels = (worldDist * 0.032) / max(cascadeTexelSizes.x, 1e-4);
    // Keep 4x4 PCF footprint (1.5 * step <= 1.875 texels) strictly inside the 4x4 GatherRed window
    // (+/-2 texels) so early-outs never pop, and keep contact step >= 0.55 to prevent 1-texel jitter.
    float filterStep = clamp(penumbraTexels, 0.55, 1.25) * texel;

    static const float kOffsets4[4] = {-1.5, -0.5, 0.5, 1.5};
    static const float kWeights4[4] = {1.0, 3.0, 3.0, 1.0};
    float sum = 0.0;
    [unroll]
    for (uint py = 0u; py < 4u; ++py) {
        [unroll]
        for (uint px = 0u; px < 4u; ++px) {
            float w = kWeights4[px] * kWeights4[py];
            sum += shadowMap0.SampleCmpLevelZero(
                shadowSampler, shadowUv + float2(kOffsets4[px], kOffsets4[py]) * filterStep, compareDepth) * w;
        }
    }
    return sum * (1.0 / 64.0);
}

// Per-cascade hardware comparison shadow evaluation:
// - Cascade 0: variable-penumbra PCSS (crisp contact shadows, softer detached shadows)
// - Cascade 1: soft 3x3 Gaussian Tent PCF
// - Cascade 2: soft 2x2 Centered Tent PCF
float SampleCascadePcf(uint cascade, float3 worldPos, float3 geomNormal, float nDotL,
    float4 shadowParams) {
    float texelWorld = (cascade == 0u) ? cascadeTexelSizes.x
        : ((cascade == 1u) ? cascadeTexelSizes.y : cascadeTexelSizes.z);

    float sinTheta = sqrt(saturate(1.0 - nDotL * nDotL));
    float normalOffset = texelWorld * (0.40 + 0.95 * sinTheta) + shadowParams.z * 0.20;
    float3 biasedPos = worldPos + geomNormal * normalOffset;

    float4 lightClip = mul(cascadeViewProj[cascade], float4(biasedPos, 1.0));
    float3 lightNdc = lightClip.xyz / lightClip.w;

    float2 shadowUv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    if (shadowUv.x <= 0.0 || shadowUv.x >= 1.0 || shadowUv.y <= 0.0 || shadowUv.y >= 1.0 ||
        lightNdc.z <= 0.0 || lightNdc.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = saturate(lightNdc.z - shadowParams.y * 0.25);

    if (cascade == 0u) {
        return SampleCascade0Pcss(shadowUv, compareDepth);
    }

    if (cascade == 1u) {
        // Soft 9-tap 3x3 Gaussian Tent (1,2,1 / 2,4,2 / 1,2,1).
        static const float2 kOffsets[9] = {
            float2(-1.0, -1.0), float2( 0.0, -1.0), float2( 1.0, -1.0),
            float2(-1.0,  0.0), float2( 0.0,  0.0), float2( 1.0,  0.0),
            float2(-1.0,  1.0), float2( 0.0,  1.0), float2( 1.0,  1.0),
        };
        static const float kWeights[9] = {
            1.0, 2.0, 1.0,
            2.0, 4.0, 2.0,
            1.0, 2.0, 1.0,
        };
        float step = cascadeInvSizes.y * 1.25;
        float sum = 0.0;
        [unroll]
        for (uint i = 0u; i < 9u; ++i) {
            sum += shadowMap1.SampleCmpLevelZero(
                shadowSampler, shadowUv + kOffsets[i] * step, compareDepth) * kWeights[i];
        }
        return sum * (1.0 / 16.0);
    }

    // Cascade 2: soft 4-tap Centered 2x2 Tent.
    float step = cascadeInvSizes.z * 0.90;
    float sum = shadowMap2.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step, -step), compareDepth);
    sum += shadowMap2.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step, -step), compareDepth);
    sum += shadowMap2.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step,  step), compareDepth);
    sum += shadowMap2.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step,  step), compareDepth);
    return sum * 0.25;
}

// Cached horizon-range Far Shadow Map evaluation beyond CSM range.
float SampleFarShadow(float3 worldPos, float3 geomNormal, float nDotL, float4 shadowParams) {
    float sinTheta = sqrt(saturate(1.0 - nDotL * nDotL));
    float normalOffset = farShadowParams.x * (0.45 + 0.95 * sinTheta) + shadowParams.z * 0.25;
    float3 biasedPos = worldPos + geomNormal * normalOffset;

    float4 lightClip = mul(cascadeViewProj[FAR_SHADOW_SLOT], float4(biasedPos, 1.0));
    float3 lightNdc = lightClip.xyz / lightClip.w;

    float2 shadowUv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    if (shadowUv.x <= 0.0 || shadowUv.x >= 1.0 || shadowUv.y <= 0.0 || shadowUv.y >= 1.0 ||
        lightNdc.z <= 0.0 || lightNdc.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = saturate(lightNdc.z - shadowParams.y * 0.25);
    float step = farShadowParams.y * 0.90;
    float sum = farShadowMap.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step, -step), compareDepth);
    sum += farShadowMap.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step, -step), compareDepth);
    sum += farShadowMap.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step,  step), compareDepth);
    sum += farShadowMap.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step,  step), compareDepth);
    return sum * 0.25;
}

float SampleCascadedShadow(float3 worldPos, float3 geomNormal, float nDotL, float4 shadowParams) {
    if (shadowParams.x < 0.5) {
        return 1.0;
    }
    if (nDotL <= 0.0) {
        return 0.0;
    }

    float viewDepth = -mul(view, float4(worldPos, 1.0)).z;
    float maxDist = cascadeSplits.z;
    bool hasFarShadow = (farShadowParams.w > 0.5);

    if (viewDepth > maxDist) {
        if (hasFarShadow && viewDepth < farShadowParams.z) {
            float farVis = SampleFarShadow(worldPos, geomNormal, nDotL, shadowParams);
            float farFade = 1.0 - smoothstep(farShadowParams.z * 0.80, farShadowParams.z, viewDepth);
            float shadowed = lerp(1.0, farVis, saturate(shadowParams.w) * farFade);
            return shadowed * smoothstep(0.0, 0.04, nDotL);
        }
        return smoothstep(0.0, 0.04, nDotL);
    }

    uint cascade = 2u;
    float splitNear = cascadeSplits.y;
    float splitFar = cascadeSplits.z;
    if (viewDepth < cascadeSplits.x) {
        cascade = 0u;
        splitNear = 0.0;
        splitFar = cascadeSplits.x;
    } else if (viewDepth < cascadeSplits.y) {
        cascade = 1u;
        splitNear = cascadeSplits.x;
        splitFar = cascadeSplits.y;
    }

    float visibility = SampleCascadePcf(cascade, worldPos, geomNormal, nDotL, shadowParams);

    if (cascade + 1u < CASCADE_COUNT) {
        float blendZone = max((splitFar - splitNear) * 0.20, 0.40);
        float blendStart = splitFar - blendZone;
        if (viewDepth > blendStart) {
            float nextVis = SampleCascadePcf(cascade + 1u, worldPos, geomNormal, nDotL, shadowParams);
            float t = saturate((viewDepth - blendStart) / blendZone);
            visibility = lerp(visibility, nextVis, t);
        }
    } else if (hasFarShadow) {
        // Seamlessly blend Cascade 2 into the cached Far Shadow Map before CSM maxDist.
        float farBlendStart = maxDist * 0.82;
        if (viewDepth > farBlendStart) {
            float farVis = SampleFarShadow(worldPos, geomNormal, nDotL, shadowParams);
            float t = saturate((viewDepth - farBlendStart) / max(maxDist - farBlendStart, 1e-4));
            visibility = lerp(visibility, farVis, t);
        }
    }

    float fade = hasFarShadow ? 1.0 : (1.0 - smoothstep(maxDist * 0.88, maxDist, viewDepth));
    float shadowed = lerp(1.0, visibility, saturate(shadowParams.w) * fade);
    return shadowed * smoothstep(0.0, 0.04, nDotL);
}

struct SurfaceData {
    float3 albedo;
    float emissive;
    float3 Ngeom;
    float3 N;
    float roughness;
    float metallic;
    float combinedAo;
    float3 V;
    float3 L;
    float dist;
    float3 F0;
    float shadowVisibility;
    float3 directRadiance;
    float3 irradiance;
    float ssao;
    float slopeMask;
    uint lightCount;
};

float4 EvaluateUnlit(VertexOutput input, ObjectData obj) {
    float2 baseUv = input.uv * obj.materialExtra.y;
    float3 baseTint = SrgbToLinear(obj.baseColorAndLit.rgb);
    float3 texAlbedo = materialTextures[NonUniformResourceIndex(obj.textureIndices.x)].Sample(materialSampler, baseUv).rgb;
    float emissive = max(obj.materialExtra.x, 0.0);
    float scale = emissive > 0.0 ? emissive : 1.0;
    return float4(baseTint * texAlbedo * scale, 1.0);
}

float ComputeSlopeMask(float3 geomNormal, ObjectData obj) {
    float slopeStart = obj.slopeBlendParams.z;
    float slopeEnd = min(obj.slopeBlendParams.w, slopeStart - 1e-4);
    return 1.0 - smoothstep(slopeEnd, slopeStart, saturate(geomNormal.y));
}

// Decodes tangent-space normal from RG channels and reconstructs unit-length +Z.
// Works identically for BC5_RG_UNORM (which returns (r, g, 0, 1)) and RGBA8_UNORM (e.g. default flat (128, 128, 255)).
float3 DecodeTangentNormal(float2 encodedRg) {
    float2 xy = encodedRg * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return float3(xy, z);
}

float3 ComputePerturbedWorldNormal(float3 geomNormal, float4 worldTangent, float2 uv, ObjectData obj,
    float slopeMask, float dist, float2 uvWarp) {
    float3 T = normalize(worldTangent.xyz - geomNormal * dot(geomNormal, worldTangent.xyz));
    float3 B = cross(geomNormal, T) * worldTangent.w;

    float2 baseUv = uv * obj.materialExtra.y;
    float3 normalSample;
    if (obj.slopeBlendParams.x > 0.5) {
        float2 warpedBaseUv = baseUv + uvWarp;
        float baseDistFade = lerp(1.0, 0.20, smoothstep(18.0, 85.0, dist));
        normalSample = DecodeTangentNormal(
            materialTextures[NonUniformResourceIndex(obj.textureIndices.y)].Sample(materialSampler, warpedBaseUv).rg);
        normalSample.xy *= obj.pbrParams.w * baseDistFade;

        float2 slopeUv = uv * obj.slopeBlendParams.y + uvWarp * 0.6;
        float slopeDistFade = lerp(1.0, 0.42, smoothstep(30.0, 125.0, dist));
        float3 slopeNormalSample = DecodeTangentNormal(
            materialTextures[NonUniformResourceIndex(obj.slopeTextureIndices.y)].Sample(materialSampler, slopeUv).rg);
        slopeNormalSample.xy *= obj.materialExtra.z * slopeDistFade;
        normalSample = lerp(normalSample, slopeNormalSample, slopeMask);
    } else {
        normalSample = DecodeTangentNormal(
            materialTextures[NonUniformResourceIndex(obj.textureIndices.y)].Sample(materialSampler, baseUv).rg);
        normalSample.xy *= obj.pbrParams.w;
    }

    normalSample = normalize(normalSample);
    return normalize(T * normalSample.x + B * normalSample.y + geomNormal * normalSample.z);
}

SurfaceData EvaluateSurface(VertexOutput input, ObjectData obj) {
    SurfaceData s;
    float3 toCamera = cameraPos.xyz - input.worldPos;
    s.dist = length(toCamera);
    s.V = s.dist > 1e-5 ? (toCamera / s.dist) : float3(0.0, 0.0, 1.0);
    s.L = normalize(lightDir.xyz);

    float2 baseUv = input.uv * obj.materialExtra.y;
    float3 baseTint = SrgbToLinear(obj.baseColorAndLit.rgb);
    s.Ngeom = normalize(input.worldNormal);

    float3 texAlbedo;
    float2 uvWarp = float2(0.0, 0.0);
    s.slopeMask = 0.0;
    // 2-layer slope blending + dual-scale rotated breakup + distance contrast softening for terrain.
    if (obj.slopeBlendParams.x > 0.5) {
        s.slopeMask = ComputeSlopeMask(s.Ngeom, obj);
        uvWarp = float2(sin(input.worldPos.z * 0.055), cos(input.worldPos.x * 0.048)) * 0.14;
        float2 warpedBaseUv = baseUv + uvWarp;
        float2 macroUv = mul(float2x2(0.82, -0.57, 0.57, 0.82), baseUv) * 0.37;

        float3 detailAlbedo = materialTextures[NonUniformResourceIndex(obj.textureIndices.x)].Sample(materialSampler, warpedBaseUv).rgb;
        float3 macroAlbedo = materialTextures[NonUniformResourceIndex(obj.textureIndices.x)].Sample(materialSampler, macroUv).rgb;
        float3 avgAlbedo = materialTextures[NonUniformResourceIndex(obj.textureIndices.x)].SampleLevel(materialSampler, baseUv, 6.0).rgb;

        float distBlend = smoothstep(18.0, 90.0, s.dist);
        texAlbedo = lerp(detailAlbedo, macroAlbedo, lerp(0.32, 0.65, distBlend));
        texAlbedo = lerp(texAlbedo, avgAlbedo, lerp(0.24, 0.62, distBlend));

        float2 slopeUv = input.uv * obj.slopeBlendParams.y + uvWarp * 0.6;
        float3 slopeAlbedo = materialTextures[NonUniformResourceIndex(obj.slopeTextureIndices.x)].Sample(materialSampler, slopeUv).rgb;
        texAlbedo = lerp(texAlbedo, slopeAlbedo, s.slopeMask);

        // Low-frequency world-space tonal break-up so expansive dunes never look tiled.
        float macro = sin(input.worldPos.x * 0.045 + cos(input.worldPos.z * 0.037)) *
                      cos(input.worldPos.z * 0.052 - input.worldPos.x * 0.021);
        texAlbedo *= (1.0 + macro * 0.06);
    } else {
        texAlbedo = materialTextures[NonUniformResourceIndex(obj.textureIndices.x)].Sample(materialSampler, baseUv).rgb;
    }

    s.albedo = baseTint * texAlbedo;
    s.emissive = max(obj.materialExtra.x, 0.0);
    s.N = ComputePerturbedWorldNormal(s.Ngeom, input.worldTangent, input.uv, obj, s.slopeMask, s.dist, uvWarp);

    float3 orm = materialTextures[NonUniformResourceIndex(obj.textureIndices.z)].Sample(materialSampler, baseUv).rgb;
    float matAo = saturate(obj.pbrParams.z * orm.r);
    s.roughness = clamp(obj.pbrParams.y * orm.g, 0.045, 1.0);
    s.metallic = saturate(obj.pbrParams.x * orm.b);
    s.F0 = lerp(float3(0.04, 0.04, 0.04), s.albedo, s.metallic);

    float geomNdotL = max(dot(s.Ngeom, s.L), 0.0);
    if (obj.shadowParams.x < 0.5) {
        s.shadowVisibility = 1.0;
    } else if (geomNdotL <= 0.0) {
        s.shadowVisibility = 0.0;
    } else if (cascadeSplits.z <= 0.0) {
        s.shadowVisibility = smoothstep(0.0, 0.04, geomNdotL);
    } else {
        float viewDepth = -mul(view, float4(input.worldPos, 1.0)).z;
        float2 mask = temporalShadowMap.Load(int3(int2(input.position.xy), 0)).rg;
        float depthTol = max(0.05 * viewDepth, 0.12);
        if (cascadeSplits.w < 0.5 && mask.g > 0.0 && abs(mask.g - viewDepth) <= depthTol) {
            float farMax = (farShadowParams.w > 0.5) ? farShadowParams.z : cascadeSplits.z;
            float fadeStart = (farShadowParams.w > 0.5) ? (farMax * 0.80) : (farMax * 0.88);
            float fade = 1.0 - smoothstep(fadeStart, farMax, viewDepth);
            float shadowed = lerp(1.0, mask.r, saturate(obj.shadowParams.w) * fade);
            s.shadowVisibility = shadowed * smoothstep(0.0, 0.04, geomNdotL);
        } else {
            // Exact per-sample fallback for MSAA silhouette sub-samples whose depth differs from sample 0.
            s.shadowVisibility = SampleCascadedShadow(input.worldPos, s.Ngeom, geomNdotL, obj.shadowParams);
        }
    }
    s.directRadiance = SrgbToLinear(lightColor.rgb) * lightDir.w;

    float ssao = 1.0;
    if (featureFlags.x > 0.5) {
        float2 screenUv = input.position.xy * float2(skyHorizonColor.w, groundHorizonColor.w);
        ssao = ssaoMap.SampleLevel(iblSampler, screenUv, 0);
    }
    s.combinedAo = matAo * ssao;
    s.ssao = ssao;
    s.irradiance = irradianceMap.SampleLevel(iblSampler, s.N, 0).rgb;
    s.lightCount = (uint)cameraPos.w;
    return s;
}

float3 EvaluateDebugView(SurfaceData s) {
    uint mode = (uint)round(cloudColorAndPad.w);
    float3 vis = float3(1.0, 0.0, 1.0);
    if (mode == 1u) {
        vis = s.shadowVisibility.xxx;
    } else if (mode == 2u) {
        vis = s.ssao.xxx;
    } else if (mode == 3u) {
        vis = s.N * 0.5 + 0.5;
    } else if (mode == 4u) {
        vis = saturate(s.dist / 180.0).xxx;
    }
    return pow(saturate(vis), 2.2);
}

float3 ApplyAtmosphericFog(float3 linearColor, float3 worldPos, float3 V, float dist) {
    float fogStart = iblParams.w;
    float fogDensity = skyZenithColor.w;
    float fogEnd = fogRangeAndHeight.x;
    float fogMaxOpacity = saturate(fogRangeAndHeight.y);
    if (fogMaxOpacity <= 0.0001) {
        return linearColor;
    }

    float d = max(dist - fogStart, 0.0);
    float expFactor = (fogDensity > 0.0) ? (1.0 - exp(-(d * fogDensity) * (d * fogDensity))) : 0.0;
    float distFactor = expFactor;
    if (fogEnd > fogStart) {
        float rangeT = saturate(d / (fogEnd - fogStart));
        float rangeFactor = rangeT * rangeT * (3.0 - 2.0 * rangeT);
        distFactor = 1.0 - (1.0 - expFactor) * (1.0 - rangeFactor);
    }

    float groundFog = 0.0;
    float heightFalloff = fogRangeAndHeight.w;
    float heightDensity = fogExtraParams.x;
    if (heightDensity > 0.0 && heightFalloff > 0.0) {
        float h0 = max(cameraPos.y - fogRangeAndHeight.z, 0.0);
        float h1 = max(worldPos.y - fogRangeAndHeight.z, 0.0);
        float dh = h1 - h0;
        float heightInt;
        if (abs(dh) < 0.01) {
            heightInt = exp(-heightFalloff * 0.5 * (h0 + h1));
        } else {
            heightInt = (exp(-heightFalloff * h0) - exp(-heightFalloff * h1)) / (heightFalloff * dh);
        }
        float effectiveDist = max(dist - fogStart * 0.45, 0.0);
        groundFog = 1.0 - exp(-effectiveDist * heightDensity * max(heightInt, 0.0));
    }

    float fogFactor = saturate(1.0 - (1.0 - distFactor) * (1.0 - groundFog)) * fogMaxOpacity;
    if (fogFactor > 0.0001) {
        float3 atmoColor = EvaluateAtmosphere(-V, false);
        float3 fogColor = (fogColorAndWeight.w > 0.001)
            ? lerp(atmoColor, EvaluateSandFogColor(-V), saturate(fogColorAndWeight.w))
            : atmoColor;
        linearColor = lerp(linearColor, fogColor, fogFactor);
    }
    return linearColor;
}
