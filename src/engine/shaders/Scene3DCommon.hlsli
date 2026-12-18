// Shared 3D scene structures, resources, lightweight 4-tap CSM fallback PCF,
// cached Far Shadow Map sampling, procedural sky/clouds, and surface evaluation.

#include "CommonMath.hlsli"
#include "FogCommon.hlsli"

static const uint CASCADE_COUNT = 3u;
static const uint FAR_SHADOW_SLOT = 3u;
static const uint LIGHT_CULL_TILE_WORDS = 8u; // 256-bit tile light mask (matches MaxLocalLights = 256)

cbuffer SceneConstants : register(b0, space0) {
    float4x4 view;
    float4x4 viewProj;
    float4x4 invViewProj;
    float4x4 cascadeViewProj[4];     // [0..2] = CSM cascades, [3] = cached Far Shadow Map
    float4 cascadeSplits;            // x = split0, y = split1, z = split2 (maxDistance), w = bypassTemporalShadow (1.0 for viewmodel)
    float4 cameraPos;                // xyz = camera world position, w = localLightCount (as float)
    float4 lightDir;                 // xyz = normalized vector from surface toward light, w = light intensity
    float4 lightColor;               // rgb = linear directional light color, w = sunDiscIntensity
    float4 iblParams;                // x = iblIntensity, y = prefilterMaxMip, z = sunDiscCosOuter, w = fogStart
    float4 skyZenithColor;           // rgb = linear sky zenith, w = fogDensity
    float4 skyHorizonColor;          // rgb = linear sky horizon, w = invViewportWidth
    float4 groundHorizonColor;       // rgb = linear lower sky / ground reflection, w = invViewportHeight
    float4 featureFlags;             // x = ssaoEnabled, y = sunDiscCosInner, z = cloudCoverage, w = cloudScale
    float4 cascadeTexelSizes;        // xyz = world-space texel size for cascades 0..2, w = nearestTextureFilter (0/1)
    float4 cascadeInvSizes;          // xyz = 1/size for cascades 0..2, w = cascade0ZSpan (world meters for PCSS)
    float4 farShadowParams;          // x = farTexelWorld, y = 1/farSize, z = farMaxDistance, w = farEnabled
    float4 cloudColorAndPad;         // rgb = linear cloudColor, w = debugViewMode (0=Final, 1..14 debug views)
    float4 cloudShadowColorAndPad;   // rgb = linear cloudShadowColor, w = vertexSnapGridX (0 = disabled)
    float4 fogColorAndWeight;        // rgb = linear fogColor, w = fogColorWeight
    float4 fogRangeAndHeight;        // x = fogEnd, y = fogMaxOpacity, z = fogHeightBase, w = fogHeightFalloff
    float4 fogExtraParams;           // x = fogHeightDensity, y = fogSunScatter, z = fogHorizonHeight, w = vertexSnapGridY (0 = disabled)
    float4 forwardPlusParams;        // x = tileCountX (0 = bypass tiled culling), y = tileCountY, z = tileSize, w = reserved
};

struct ObjectData {
    float4x4 world;
    float4x4 normalMatrix;
    float4 baseColorAndLit;    // rgb = linear base color * tint, a = illumination enabled (1.0 or 0.0)
    float4 pbrParams;          // x = metallic, y = roughness, z = ao, w = normalStrength
    float4 shadowParams;       // x = receiveShadow (1.0 or 0.0), y = depthBias, z = normalBias, w = strength
    float4 materialExtra;      // x = emissive, y = uvScale, z = slopeNormalStrength, w = opacity
    uint4 textureIndices;      // x = albedoIdx, y = normalIdx, z = ormIdx, w = debugLodPacked (lodIdx | (lodCount << 8))
    float4 slopeBlendParams;   // x = enabled (0/1), y = slopeUvScale, z = slopeStartCos, w = slopeEndCos
    uint4 slopeTextureIndices; // x = slopeAlbedoIdx, y = slopeNormalIdx, z = debugObjectId, w = reserved
};

struct GpuLocalLight {
    float4 positionAndRange; // xyz = world position, w = range
    float4 colorAndPower;    // rgb = linear color, w = intensity
    float4 dirAndType;       // xyz = normalized spot direction, w = type (0 = Point, 1 = Spot)
    float4 coneParams;       // x = cosInner, y = cosOuter, z = shadowBaseSlice (< 0 disabled), w = shadowBias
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
Texture2DArray<float> localShadowMaps : register(t12, space0);
StructuredBuffer<float4x4> localShadowViewProj : register(t13, space0);
StructuredBuffer<uint> tileLightMasks : register(t14, space0);

Texture2D<float4> materialTextures[4096] : register(t0, space2);

cbuffer DrawConstants : register(b0, space1) {
    uint baseInstance;
    uint cascadeIndex;
};

SamplerComparisonState shadowSampler : register(s0, space1);
SamplerState materialSampler : register(s1, space1);
SamplerState iblSampler : register(s2, space1);
SamplerState materialPointSampler : register(s3, space1);

float4 SampleMaterialTex(uint texIdx, float2 uv) {
    if (cascadeTexelSizes.w > 0.5) {
        return materialTextures[NonUniformResourceIndex(texIdx)].Sample(materialPointSampler, uv);
    }
    return materialTextures[NonUniformResourceIndex(texIdx)].Sample(materialSampler, uv);
}

float4 SampleMaterialTexLevel(uint texIdx, float2 uv, float lod) {
    if (cascadeTexelSizes.w > 0.5) {
        return materialTextures[NonUniformResourceIndex(texIdx)].SampleLevel(materialPointSampler, uv, lod);
    }
    return materialTextures[NonUniformResourceIndex(texIdx)].SampleLevel(materialSampler, uv, lod);
}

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
};

struct SkyboxVertexOutput {
    float4 position : SV_Position;
    float2 ndc : TEXCOORD0;
};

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
    float3 dir = SafeNormalize(rayDir, float3(0.0, 1.0, 0.0));
    float3 sandBase = fogColorAndWeight.rgb;
    float3 sunColor = lightColor.rgb;
    float3 sunDir = SafeNormalize(lightDir.xyz, float3(0.0, 1.0, 0.0));
    float sunCos = saturate(dot(dir, sunDir));
    float sunScatter = (pow(sunCos, 5.0) * 0.45 + pow(sunCos, 24.0) * 0.35) * fogExtraParams.y;
    return sandBase + sunColor * sunScatter;
}

float3 EvaluateAtmosphere(float3 rayDir, bool includeSkyDetails) {
    float3 dir = SafeNormalize(rayDir, float3(0.0, 1.0, 0.0));
    float3 zenith = skyZenithColor.rgb;
    float3 horizon = skyHorizonColor.rgb;
    float3 ground = groundHorizonColor.rgb;
    float3 sunColor = lightColor.rgb;
    float3 sunDir = SafeNormalize(lightDir.xyz, float3(0.0, 1.0, 0.0));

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
        float cosOuter = iblParams.z;
        float cosInner = featureFlags.y;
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
                float3 cloudLit = cloudColorAndPad.rgb;
                float3 cloudShade = cloudShadowColorAndPad.rgb;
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
    float2 snap = float2(cloudShadowColorAndPad.w, fogExtraParams.w);
    if (snap.x > 0.0 && snap.y > 0.0 && cp.w > 1e-4) {
        precise float2 ndc = cp.xy / cp.w;
        ndc = floor(ndc * snap + 0.5) / snap;
        cp.xy = ndc * cp.w;
    }
    return cp;
}

// Lightweight 4-tap PCF helper used ONLY when TemporalShadow history misses (MSAA silhouettes).
// Full PCSS/Vogel filtering executes in Pass 3b (TemporalShadow.hlsl).
float SampleShadow4Tap(Texture2D<float> map, float2 shadowUv, float invSize, float compareDepth) {
    float step = invSize * 0.90;
    float sum = map.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step, -step), compareDepth);
    sum += map.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step, -step), compareDepth);
    sum += map.SampleCmpLevelZero(shadowSampler, shadowUv + float2(-step,  step), compareDepth);
    sum += map.SampleCmpLevelZero(shadowSampler, shadowUv + float2( step,  step), compareDepth);
    return sum * 0.25;
}

float SampleCascadeFast(uint cascade, float3 worldPos, float3 geomNormal, float nDotL, float4 shadowParams) {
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
        return SampleShadow4Tap(shadowMap0, shadowUv, cascadeInvSizes.x, compareDepth);
    }
    if (cascade == 1u) {
        return SampleShadow4Tap(shadowMap1, shadowUv, cascadeInvSizes.y, compareDepth);
    }
    return SampleShadow4Tap(shadowMap2, shadowUv, cascadeInvSizes.z, compareDepth);
}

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
    return SampleShadow4Tap(farShadowMap, shadowUv, farShadowParams.y, compareDepth);
}

float SampleCascadedShadowFast(float3 worldPos, float3 geomNormal, float nDotL, float4 shadowParams) {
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
    if (viewDepth < cascadeSplits.x) {
        cascade = 0u;
    } else if (viewDepth < cascadeSplits.y) {
        cascade = 1u;
    }

    float visibility = SampleCascadeFast(cascade, worldPos, geomNormal, nDotL, shadowParams);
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
    float3 baseTint = obj.baseColorAndLit.rgb;
    float3 texAlbedo = SampleMaterialTex(obj.textureIndices.x, baseUv).rgb;
    float emissive = max(obj.materialExtra.x, 0.0);
    float scale = emissive > 0.0 ? emissive : 1.0;
    return float4(baseTint * texAlbedo * scale, saturate(obj.materialExtra.w));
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
    float3 fallbackUp = abs(geomNormal.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 fallbackT = normalize(cross(fallbackUp, geomNormal));
    float3 T = SafeNormalize(worldTangent.xyz - geomNormal * dot(geomNormal, worldTangent.xyz), fallbackT);
    float3 B = cross(geomNormal, T) * worldTangent.w;

    float2 baseUv = uv * obj.materialExtra.y;
    float3 normalSample;
    if (obj.slopeBlendParams.x > 0.5) {
        float2 warpedBaseUv = baseUv + uvWarp;
        float baseDistFade = lerp(1.0, 0.20, smoothstep(18.0, 85.0, dist));
        normalSample = DecodeTangentNormal(SampleMaterialTex(obj.textureIndices.y, warpedBaseUv).rg);
        normalSample.xy *= obj.pbrParams.w * baseDistFade;

        if (slopeMask > 0.001) {
            float2 slopeUv = uv * obj.slopeBlendParams.y + uvWarp * 0.6;
            float slopeDistFade = lerp(1.0, 0.42, smoothstep(30.0, 125.0, dist));
            float3 slopeNormalSample = DecodeTangentNormal(SampleMaterialTex(obj.slopeTextureIndices.y, slopeUv).rg);
            slopeNormalSample.xy *= obj.materialExtra.z * slopeDistFade;
            normalSample = lerp(normalSample, slopeNormalSample, slopeMask);
        }
    } else {
        normalSample = DecodeTangentNormal(SampleMaterialTex(obj.textureIndices.y, baseUv).rg);
        normalSample.xy *= obj.pbrParams.w;
    }

    normalSample = SafeNormalize(normalSample, float3(0.0, 0.0, 1.0));
    return SafeNormalize(T * normalSample.x + B * normalSample.y + geomNormal * normalSample.z, geomNormal);
}

SurfaceData EvaluateSurface(VertexOutput input, ObjectData obj) {
    SurfaceData s;
    float3 toCamera = cameraPos.xyz - input.worldPos;
    s.dist = length(toCamera);
    s.V = s.dist > 1e-5 ? (toCamera / s.dist) : float3(0.0, 0.0, 1.0);
    s.L = SafeNormalize(lightDir.xyz, float3(0.0, 1.0, 0.0));

    float2 baseUv = input.uv * obj.materialExtra.y;
    float3 baseTint = obj.baseColorAndLit.rgb;
    s.Ngeom = SafeNormalize(input.worldNormal, float3(0.0, 1.0, 0.0));

    float3 texAlbedo;
    float2 uvWarp = float2(0.0, 0.0);
    s.slopeMask = 0.0;
    // 2-layer slope blending + dual-scale rotated breakup + distance contrast softening for terrain.
    if (obj.slopeBlendParams.x > 0.5) {
        s.slopeMask = ComputeSlopeMask(s.Ngeom, obj);
        uvWarp = float2(sin(input.worldPos.z * 0.055), cos(input.worldPos.x * 0.048)) * 0.14;
        float2 warpedBaseUv = baseUv + uvWarp;
        float2 macroUv = mul(float2x2(0.82, -0.57, 0.57, 0.82), baseUv) * 0.37;

        float3 detailAlbedo = SampleMaterialTex(obj.textureIndices.x, warpedBaseUv).rgb;
        float3 macroAlbedo = SampleMaterialTex(obj.textureIndices.x, macroUv).rgb;
        float3 avgAlbedo = SampleMaterialTexLevel(obj.textureIndices.x, baseUv, 6.0).rgb;

        float distBlend = smoothstep(18.0, 90.0, s.dist);
        texAlbedo = lerp(detailAlbedo, macroAlbedo, lerp(0.32, 0.65, distBlend));
        texAlbedo = lerp(texAlbedo, avgAlbedo, lerp(0.24, 0.62, distBlend));

        if (s.slopeMask > 0.001) {
            float2 slopeUv = input.uv * obj.slopeBlendParams.y + uvWarp * 0.6;
            float3 slopeAlbedo = SampleMaterialTex(obj.slopeTextureIndices.x, slopeUv).rgb;
            texAlbedo = lerp(texAlbedo, slopeAlbedo, s.slopeMask);
        }

        // Low-frequency world-space tonal break-up so expansive dunes never look tiled.
        float macro = sin(input.worldPos.x * 0.045 + cos(input.worldPos.z * 0.037)) *
                      cos(input.worldPos.z * 0.052 - input.worldPos.x * 0.021);
        texAlbedo *= (1.0 + macro * 0.06);
    } else {
        texAlbedo = SampleMaterialTex(obj.textureIndices.x, baseUv).rgb;
    }

    s.albedo = baseTint * texAlbedo;
    s.emissive = max(obj.materialExtra.x, 0.0);
    s.N = ComputePerturbedWorldNormal(s.Ngeom, input.worldTangent, input.uv, obj, s.slopeMask, s.dist, uvWarp);

    float3 orm = SampleMaterialTex(obj.textureIndices.z, baseUv).rgb;
    float matAo = saturate(obj.pbrParams.z * orm.r);
    s.roughness = clamp(obj.pbrParams.y * orm.g, 0.045, 1.0);
    s.metallic = saturate(obj.pbrParams.x * orm.b);
    // Suppress plastic dielectric specular sheen on ultra-rough matte porous surfaces (raw wood, cloth, stone).
    float matteDielectricDamp = 1.0 - smoothstep(0.84, 1.0, s.roughness) * 0.88;
    float dielectricF0 = 0.04 * matteDielectricDamp;
    s.F0 = lerp(float3(dielectricF0, dielectricF0, dielectricF0), s.albedo, s.metallic);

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
            // Lightweight 4-tap PCF fallback for MSAA silhouette sub-samples whose depth differs from sample 0.
            s.shadowVisibility = SampleCascadedShadowFast(input.worldPos, s.Ngeom, geomNdotL, obj.shadowParams);
        }
    }
    s.directRadiance = lightColor.rgb * lightDir.w;

    float ssao = 1.0;
    if (featureFlags.x > 0.5 && obj.materialExtra.w >= 0.995) {
        float2 screenUv = input.position.xy * float2(skyHorizonColor.w, groundHorizonColor.w);
        ssao = ssaoMap.SampleLevel(iblSampler, screenUv, 0);
    }
    s.combinedAo = matAo * ssao;
    s.ssao = ssao;
    s.irradiance = irradianceMap.SampleLevel(iblSampler, s.N, 0).rgb;
    s.lightCount = (uint)cameraPos.w;
    return s;
}

#if defined(GCK_DEBUG_VIEW) && GCK_DEBUG_VIEW
float3 DebugHsvToRgb(float h, float s, float v) {
    float3 p = abs(frac(h.xxx + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return v * lerp(float3(1.0, 1.0, 1.0), saturate(p - 1.0), s);
}

float3 DebugHashObjectColor(uint id) {
    uint h = id * 0x9E3779B1u + 0x85EBCA77u;
    h ^= h >> 16u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13u;
    h *= 0xC2B2AE35u;
    h ^= h >> 16u;
    float hue = frac((float)(h & 0xFFFFu) * (1.0 / 65536.0));
    float sat = 0.68 + 0.27 * frac((float)((h >> 16u) & 0xFFu) * (1.0 / 256.0));
    float val = 0.58 + 0.34 * frac((float)((h >> 24u) & 0xFFu) * (1.0 / 256.0));
    return DebugHsvToRgb(hue, sat, val);
}

float3 EvaluateDebugView(uint mode, SurfaceData s, float3 worldPos, ObjectData obj) {
    if (mode == 5u) {
        // Albedo is already in linear space; return directly to preserve true material/texture color.
        return max(s.albedo, 0.0);
    }

    float3 vis = float3(1.0, 0.0, 1.0);
    if (mode == 1u) {
        vis = s.shadowVisibility.xxx;
    } else if (mode == 2u) {
        vis = s.ssao.xxx;
    } else if (mode == 3u) {
        vis = s.N * 0.5 + 0.5;
    } else if (mode == 4u) {
        vis = saturate(s.dist / 180.0).xxx;
    } else if (mode == 6u) {
        vis = s.roughness.xxx;
    } else if (mode == 8u) {
        float viewDepth = -mul(view, float4(worldPos, 1.0)).z;
        float3 bandColor = float3(0.28, 0.28, 0.32);
        if (cascadeSplits.z > 0.0) {
            if (viewDepth < cascadeSplits.x) {
                bandColor = float3(0.16, 0.88, 0.26); // Cascade 0: green
            } else if (viewDepth < cascadeSplits.y) {
                bandColor = float3(0.96, 0.86, 0.16); // Cascade 1: yellow
            } else if (viewDepth < cascadeSplits.z) {
                bandColor = float3(0.96, 0.32, 0.12); // Cascade 2: orange-red
            } else if (farShadowParams.w > 0.5 && viewDepth < farShadowParams.z) {
                bandColor = float3(0.20, 0.54, 0.98); // Far shadow: blue
            } else {
                bandColor = float3(0.48, 0.36, 0.52); // Beyond shadow range: muted violet
            }
        }
        float shade = 0.45 + 0.55 * saturate(dot(s.N, s.L)) * (0.35 + 0.65 * s.shadowVisibility);
        vis = bandColor * shade;
    } else if (mode == 10u) {
        uint packed = obj.textureIndices.w;
        uint lodIdx = packed & 0xFFu;
        uint lodCount = (packed >> 8u) & 0xFFu;
        float3 lodColor = float3(0.32, 0.56, 0.86); // Single-LOD mesh: cool blue
        if (lodCount > 1u) {
            if (lodIdx == 0u) lodColor = float3(0.16, 0.88, 0.28);      // LOD0: green
            else if (lodIdx == 1u) lodColor = float3(0.96, 0.86, 0.16); // LOD1: yellow
            else if (lodIdx == 2u) lodColor = float3(0.98, 0.48, 0.10); // LOD2: orange
            else lodColor = float3(0.96, 0.14, 0.14);                   // LOD3+: red
        }
        float shade = 0.42 + 0.58 * saturate(dot(s.N, normalize(float3(0.35, 0.85, 0.40))));
        vis = lodColor * shade;
    } else if (mode == 14u) {
        vis = DebugHashObjectColor(obj.slopeTextureIndices.z);
    }
    return pow(saturate(vis), 2.2);
}
#endif

float SampleLocalLightShadow(GpuLocalLight ll, float3 worldPos, float3 geomNormal, float3 lDir, float dist) {
    float nDotL = dot(geomNormal, lDir);
    if (nDotL <= 0.0) {
        return 0.0;
    }

    uint mapW = 512u, mapH = 512u, mapElems = 1u;
    localShadowMaps.GetDimensions(mapW, mapH, mapElems);
    float invRes = 1.0 / max((float)mapW, 1.0);

    float sinTheta = sqrt(saturate(1.0 - nDotL * nDotL));
    float texelWorld = max(dist * 2.0 * invRes, 0.004);
    float normalOffset = clamp(texelWorld * (0.75 + 1.40 * sinTheta), 0.012, 0.085);
    float3 biasedPos = worldPos + geomNormal * normalOffset;

    uint baseSlice = (uint)round(ll.coneParams.z);
    uint slice = baseSlice;
    if (ll.dirAndType.w <= 0.5) {
        // Select cube face using biasedPos so the projected UV always stays strictly inside the chosen face.
        // Cube face order: 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z.
        float3 d = biasedPos - ll.positionAndRange.xyz;
        float3 ad = abs(d);
        uint face = 0u;
        if (ad.x >= ad.y && ad.x >= ad.z) {
            face = (d.x >= 0.0) ? 0u : 1u;
        } else if (ad.y >= ad.x && ad.y >= ad.z) {
            face = (d.y >= 0.0) ? 2u : 3u;
        } else {
            face = (d.z >= 0.0) ? 4u : 5u;
        }
        slice = baseSlice + face;
    }

    float4 lightClip = mul(localShadowViewProj[slice], float4(biasedPos, 1.0));
    if (lightClip.w <= 1e-5) {
        return 1.0;
    }
    float3 lightNdc = lightClip.xyz / lightClip.w;
    float2 shadowUv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    if (shadowUv.x <= 0.0 || shadowUv.x >= 1.0 || shadowUv.y <= 0.0 || shadowUv.y >= 1.0 ||
        lightNdc.z <= 0.0 || lightNdc.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = saturate(lightNdc.z - ll.coneParams.w);
    float step = invRes * 0.90;
    float fSlice = (float)slice;
    float sum = localShadowMaps.SampleCmpLevelZero(shadowSampler, float3(shadowUv + float2(-step, -step), fSlice), compareDepth);
    sum += localShadowMaps.SampleCmpLevelZero(shadowSampler, float3(shadowUv + float2( step, -step), fSlice), compareDepth);
    sum += localShadowMaps.SampleCmpLevelZero(shadowSampler, float3(shadowUv + float2(-step,  step), fSlice), compareDepth);
    sum += localShadowMaps.SampleCmpLevelZero(shadowSampler, float3(shadowUv + float2( step,  step), fSlice), compareDepth);
    return sum * 0.25;
}

float3 ApplyAtmosphericFog(float3 linearColor, float3 worldPos, float3 V, float dist) {
    float fogFactor = ComputeAtmosphericFogFactor(
        cameraPos.xyz, worldPos, dist,
        iblParams.w, fogRangeAndHeight.x, skyZenithColor.w, fogRangeAndHeight.y,
        fogRangeAndHeight.z, fogRangeAndHeight.w, fogExtraParams.x);
    if (fogFactor > 0.0001) {
        float3 atmoColor = EvaluateAtmosphere(-V, false);
        float3 fogColor = (fogColorAndWeight.w > 0.001)
            ? lerp(atmoColor, EvaluateSandFogColor(-V), saturate(fogColorAndWeight.w))
            : atmoColor;
        linearColor = lerp(linearColor, fogColor, fogFactor);
    }
    return linearColor;
}
