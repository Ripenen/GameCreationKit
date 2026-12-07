// Screen-space Temporal Shadow Filtering (TSF):
// - Raw pass: reconstructs world position & minimum-slope geometric normal from depth, evaluates
//   temporally rotated Vogel-disk PCSS (Cascade 0) / PCF (Cascades 1..2 + Far Shadow) -> RG16F (shadow, linearZ).
// - Resolve pass: depth-aware 3x3 variance clamping + depth-weighted bilinear history reprojection
//   via prevViewProj -> RG16F (filteredShadow, linearZ) for zero-ghosting temporal shadow stability.

#include "CommonMath.hlsli"

static const uint CASCADE_COUNT = 3u;
static const uint FAR_SHADOW_SLOT = 3u;

cbuffer TemporalShadowConstants : register(b0, space0) {
    float4x4 invView;
    float4x4 prevView;
    float4x4 prevViewProj;
    float4x4 cascadeViewProj[4];
    float4 cascadeSplits;      // x=s0, y=s1, z=s2, w=unused
    float4 cascadeTexelSizes;  // xyz=world texel sizes 0..2, w=unused
    float4 cascadeInvSizes;    // xyz=1/size 0..2, w=cascade0ZSpan
    float4 farShadowParams;    // x=farTexelWorld, y=1/farSize, z=farMaxDist, w=farEnabled
    float4 lightDirAndBias;    // xyz=toLightDir, w=depthBias
    float4 screenParams;       // x=width, y=height, z=1/width, w=1/height
    float4 projParams;         // x=1/proj00, y=1/proj11, z=proj22, w=proj23
    float4 temporalParams;     // x=jitterX, y=jitterY, z=blendAlpha, w=historyValid (1 or 0)
    float4 cameraPosAndNormal; // xyz=cameraPos, w=normalBias
};

#ifdef GCK_RESOLVE_PASS
Texture2D<float2> rawShadowTex : register(t0, space0);
Texture2D<float2> prevHistoryTex : register(t1, space0);
#else
#ifdef GCK_SINGLE_SAMPLE
Texture2D<float> depthTex : register(t0, space0);
#else
Texture2DMS<float> depthMsaa : register(t0, space0);
#endif
Texture2D<float> shadowMap0 : register(t1, space0);
Texture2D<float> shadowMap1 : register(t2, space0);
Texture2D<float> shadowMap2 : register(t3, space0);
Texture2D<float> farShadowMap : register(t4, space0);
SamplerComparisonState shadowSampler : register(s0, space1);
SamplerState clampSampler : register(s1, space1);
#endif

struct FullscreenVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

#ifndef GCK_RESOLVE_PASS

float LoadDepth(int2 coord, int2 maxCoord) {
    int2 c = clamp(coord, int2(0, 0), maxCoord);
#ifdef GCK_SINGLE_SAMPLE
    return depthTex.Load(int3(c, 0));
#else
    return depthMsaa.Load(c, 0);
#endif
}

float LinearViewDist(float depth) {
    float denom = depth + projParams.z;
    return projParams.w / (abs(denom) < 1e-6 ? -1e-6 : denom);
}

float3 ReconstructWorldPos(int2 coord, float depth) {
    float2 uv = (float2(coord) + 0.5) * screenParams.zw;
    float linearDist = LinearViewDist(depth);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 viewPos = float3(ndc.x * linearDist * projParams.x, ndc.y * linearDist * projParams.y, -linearDist);
    return mul(invView, float4(viewPos, 1.0)).xyz;
}

float2 VogelDiskSample(uint idx, uint count, float phi) {
    float r = sqrt((float(idx) + 0.5) / float(count));
    float theta = float(idx) * GOLDEN_ANGLE + phi;
    float s, c;
    sincos(theta, s, c);
    return float2(c, s) * r;
}

float SampleCascade0PcssTemporal(float2 shadowUv, float compareDepth, float rotAngle) {
    float texel = cascadeInvSizes.x;

    // 4x GatherRed covers the exact 16-texel 4x4 window around shadowUv for blocker search + early-outs.
    float4 g0 = shadowMap0.GatherRed(clampSampler, shadowUv + float2(-texel, -texel));
    float4 g1 = shadowMap0.GatherRed(clampSampler, shadowUv + float2( texel, -texel));
    float4 g2 = shadowMap0.GatherRed(clampSampler, shadowUv + float2(-texel,  texel));
    float4 g3 = shadowMap0.GatherRed(clampSampler, shadowUv + float2( texel,  texel));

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
    float radiusUv = clamp(penumbraTexels, 0.70, 1.85) * texel;

    float sum = 0.0;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float2 offset = VogelDiskSample(i, 8u, rotAngle) * radiusUv;
        sum += shadowMap0.SampleCmpLevelZero(shadowSampler, shadowUv + offset, compareDepth);
    }
    return sum * (1.0 / 8.0);
}

float SampleCascadeTemporal(uint cascade, float3 worldPos, float3 geomNormal, float nDotL, float rotAngle) {
    float texelWorld = (cascade == 0u) ? cascadeTexelSizes.x
        : ((cascade == 1u) ? cascadeTexelSizes.y : cascadeTexelSizes.z);

    float sinTheta = sqrt(saturate(1.0 - nDotL * nDotL));
    float normalOffset = texelWorld * (0.42 + 0.95 * sinTheta) + cameraPosAndNormal.w * 0.20;
    float3 biasedPos = worldPos + geomNormal * normalOffset;

    float4 lightClip = mul(cascadeViewProj[cascade], float4(biasedPos, 1.0));
    float3 lightNdc = lightClip.xyz / lightClip.w;

    float2 shadowUv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    if (shadowUv.x <= 0.0 || shadowUv.x >= 1.0 || shadowUv.y <= 0.0 || shadowUv.y >= 1.0 ||
        lightNdc.z <= 0.0 || lightNdc.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = saturate(lightNdc.z - lightDirAndBias.w * 0.25);

    if (cascade == 0u) {
        return SampleCascade0PcssTemporal(shadowUv, compareDepth, rotAngle);
    }

    if (cascade == 1u) {
        float radiusUv = cascadeInvSizes.y * 1.65;
        float sum = 0.0;
        [unroll]
        for (uint i = 0u; i < 5u; ++i) {
            float2 offset = VogelDiskSample(i, 5u, rotAngle) * radiusUv;
            sum += shadowMap1.SampleCmpLevelZero(shadowSampler, shadowUv + offset, compareDepth);
        }
        return sum * (1.0 / 5.0);
    }

    float radiusUv = cascadeInvSizes.z * 1.35;
    float sum = 0.0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float2 offset = VogelDiskSample(i, 4u, rotAngle) * radiusUv;
        sum += shadowMap2.SampleCmpLevelZero(shadowSampler, shadowUv + offset, compareDepth);
    }
    return sum * 0.25;
}

float SampleFarShadowTemporal(float3 worldPos, float3 geomNormal, float nDotL, float rotAngle) {
    float sinTheta = sqrt(saturate(1.0 - nDotL * nDotL));
    float normalOffset = farShadowParams.x * (0.45 + 0.95 * sinTheta) + cameraPosAndNormal.w * 0.25;
    float3 biasedPos = worldPos + geomNormal * normalOffset;

    float4 lightClip = mul(cascadeViewProj[FAR_SHADOW_SLOT], float4(biasedPos, 1.0));
    float3 lightNdc = lightClip.xyz / lightClip.w;

    float2 shadowUv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    if (shadowUv.x <= 0.0 || shadowUv.x >= 1.0 || shadowUv.y <= 0.0 || shadowUv.y >= 1.0 ||
        lightNdc.z <= 0.0 || lightNdc.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = saturate(lightNdc.z - lightDirAndBias.w * 0.25);
    float radiusUv = farShadowParams.y * 1.35;
    float sum = 0.0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float2 offset = VogelDiskSample(i, 4u, rotAngle) * radiusUv;
        sum += farShadowMap.SampleCmpLevelZero(shadowSampler, shadowUv + offset, compareDepth);
    }
    return sum * 0.25;
}

float2 TemporalShadowRawPixelMain(FullscreenVertexOutput input) : SV_Target0 {
    int2 maxCoord = int2(screenParams.xy) - int2(1, 1);
    int2 coord = clamp(int2(input.position.xy), int2(0, 0), maxCoord);
    float centerDepth = LoadDepth(coord, maxCoord);
    if (centerDepth >= 0.9999) {
        return float2(1.0, 0.0);
    }

    float viewDepth = LinearViewDist(centerDepth);
    float3 worldPos = ReconstructWorldPos(coord, centerDepth);

    // Minimum-slope 1-pixel normal reconstruction with sky/silhouette guards.
    float dL = LoadDepth(coord + int2(-1, 0), maxCoord);
    float dR = LoadDepth(coord + int2( 1, 0), maxCoord);
    float dU = LoadDepth(coord + int2( 0,-1), maxCoord);
    float dD = LoadDepth(coord + int2( 0, 1), maxCoord);

    bool validL = dL < 0.9999;
    bool validR = dR < 0.9999;
    bool validU = dU < 0.9999;
    bool validD = dD < 0.9999;

    float3 geomNormal;
    if ((validL || validR) && (validU || validD)) {
        bool pickR;
        if (coord.x < 1) {
            pickR = validR;
        } else if (coord.x > maxCoord.x - 1) {
            pickR = !validL;
        } else {
            pickR = validR && (!validL || abs(dR - centerDepth) < abs(centerDepth - dL));
        }
        bool pickD;
        if (coord.y < 1) {
            pickD = validD;
        } else if (coord.y > maxCoord.y - 1) {
            pickD = !validU;
        } else {
            pickD = validD && (!validU || abs(dD - centerDepth) < abs(centerDepth - dU));
        }
        float3 dX = pickR
            ? (ReconstructWorldPos(coord + int2( 1, 0), dR) - worldPos)
            : (worldPos - ReconstructWorldPos(coord + int2(-1, 0), dL));
        float3 dY = pickD
            ? (ReconstructWorldPos(coord + int2( 0, 1), dD) - worldPos)
            : (worldPos - ReconstructWorldPos(coord + int2( 0,-1), dU));
        // Rescale 1-pixel differences to O(1) before crossing so dot(cross, cross) ~ O(z^4) never
        // underflows the degeneracy threshold when the camera approaches a surface (< ~1m).
        float invPixelScale = rcp(max(viewDepth * projParams.y * screenParams.w, 1e-6));
        float3 rawNormal = cross(dX * invPixelScale, dY * invPixelScale);
        float rawLenSq = dot(rawNormal, rawNormal);
        geomNormal = (rawLenSq > 1e-8)
            ? (rawNormal * rsqrt(rawLenSq))
            : SafeNormalize(cameraPosAndNormal.xyz - worldPos, float3(0.0, 1.0, 0.0));
    } else {
        geomNormal = SafeNormalize(cameraPosAndNormal.xyz - worldPos, float3(0.0, 1.0, 0.0));
    }

    if (dot(geomNormal, cameraPosAndNormal.xyz - worldPos) < 0.0) {
        geomNormal = -geomNormal;
    }

    // Only early-out clearly back-facing pixels; leave grazing curved terminators to Pass 4's exact vertex normal.
    float rawNdotL = dot(geomNormal, lightDirAndBias.xyz);
    if (rawNdotL < -0.15) {
        return float2(0.0, viewDepth);
    }
    float nDotL = max(rawNdotL, 0.0);

    float rotAngle = InterleavedGradientNoise(input.position.xy + temporalParams.xy) * (2.0 * PI);
    float maxDist = cascadeSplits.z;
    bool hasFarShadow = (farShadowParams.w > 0.5);

    if (viewDepth > maxDist) {
        if (hasFarShadow && viewDepth < farShadowParams.z) {
            float farVis = SampleFarShadowTemporal(worldPos, geomNormal, nDotL, rotAngle);
            return float2(farVis, viewDepth);
        }
        return float2(1.0, viewDepth);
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

    float visibility = SampleCascadeTemporal(cascade, worldPos, geomNormal, nDotL, rotAngle);

    if (cascade + 1u < CASCADE_COUNT) {
        float blendZone = max((splitFar - splitNear) * 0.20, 0.40);
        float blendStart = splitFar - blendZone;
        if (viewDepth > blendStart) {
            float nextVis = SampleCascadeTemporal(cascade + 1u, worldPos, geomNormal, nDotL, rotAngle);
            float t = saturate((viewDepth - blendStart) / blendZone);
            visibility = lerp(visibility, nextVis, t);
        }
    } else if (hasFarShadow) {
        float farBlendStart = maxDist * 0.82;
        if (viewDepth > farBlendStart) {
            float farVis = SampleFarShadowTemporal(worldPos, geomNormal, nDotL, rotAngle);
            float t = saturate((viewDepth - farBlendStart) / max(maxDist - farBlendStart, 1e-4));
            visibility = lerp(visibility, farVis, t);
        }
    }

    return float2(visibility, viewDepth);
}

#else // GCK_RESOLVE_PASS

float2 TemporalShadowResolvePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    int2 maxCoord = int2(screenParams.xy) - int2(1, 1);
    int2 coord = clamp(int2(input.position.xy), int2(0, 0), maxCoord);
    float2 center = rawShadowTex.Load(int3(coord, 0));
    if (center.g <= 0.0) {
        return float2(1.0, 0.0);
    }

    float centerZ = center.g;
    float depthTol = max(0.04 * centerZ, 0.10);

    // Depth-aware 3x3 neighborhood statistics (center already loaded above).
    float m1 = center.r;
    float m2 = center.r * center.r;
    float statWeight = 1.0;
    float spatialSum = center.r * 2.0;
    float spatialWeight = 2.0;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            int2 nc = clamp(coord + int2(dx, dy), int2(0, 0), maxCoord);
            float2 s = rawShadowTex.Load(int3(nc, 0));
            if (s.g > 0.0 && abs(s.g - centerZ) <= depthTol) {
                m1 += s.r;
                m2 += s.r * s.r;
                statWeight += 1.0;
                spatialSum += s.r;
                spatialWeight += 1.0;
            }
        }
    }

    float invStat = 1.0 / max(statWeight, 1.0);
    float mean = m1 * invStat;
    float variance = max(m2 * invStat - mean * mean, 0.0);
    float stdDev = sqrt(variance);
    float clampMin = saturate(mean - 1.25 * stdDev);
    float clampMax = saturate(mean + 1.25 * stdDev);
    float spatialCenter = spatialSum / spatialWeight;

    if (temporalParams.w < 0.5) {
        return float2(spatialCenter, centerZ);
    }

    // Reconstruct world position from current linear depth and reproject into previous frame.
    float2 uv = (float2(coord) + 0.5) * screenParams.zw;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 viewPos = float3(ndc.x * centerZ * projParams.x, ndc.y * centerZ * projParams.y, -centerZ);
    float3 worldPos = mul(invView, float4(viewPos, 1.0)).xyz;

    float4 prevClip = mul(prevViewProj, float4(worldPos, 1.0));
    if (prevClip.w <= 1e-4) {
        return float2(spatialCenter, centerZ);
    }
    float2 prevUv = float2(prevClip.x / prevClip.w * 0.5 + 0.5, 0.5 - prevClip.y / prevClip.w * 0.5);
    if (prevUv.x <= 0.0 || prevUv.x >= 1.0 || prevUv.y <= 0.0 || prevUv.y >= 1.0) {
        return float2(spatialCenter, centerZ);
    }

    float prevExpectedZ = -mul(prevView, float4(worldPos, 1.0)).z;
    float prevDepthTol = max(0.045 * prevExpectedZ, 0.12);

    // Depth-weighted 2x2 bilinear fetch from previous history (prevents foreground/background edge bleed).
    float2 prevPixel = prevUv * screenParams.xy - 0.5;
    int2 p0 = int2(floor(prevPixel));
    float2 f = frac(prevPixel);

    float w00 = (1.0 - f.x) * (1.0 - f.y);
    float w10 = f.x * (1.0 - f.y);
    float w01 = (1.0 - f.x) * f.y;
    float w11 = f.x * f.y;

    float2 h00 = prevHistoryTex.Load(int3(clamp(p0 + int2(0, 0), int2(0, 0), maxCoord), 0));
    float2 h10 = prevHistoryTex.Load(int3(clamp(p0 + int2(1, 0), int2(0, 0), maxCoord), 0));
    float2 h01 = prevHistoryTex.Load(int3(clamp(p0 + int2(0, 1), int2(0, 0), maxCoord), 0));
    float2 h11 = prevHistoryTex.Load(int3(clamp(p0 + int2(1, 1), int2(0, 0), maxCoord), 0));

    w00 *= (h00.g > 0.0 && abs(h00.g - prevExpectedZ) <= prevDepthTol) ? 1.0 : 0.0;
    w10 *= (h10.g > 0.0 && abs(h10.g - prevExpectedZ) <= prevDepthTol) ? 1.0 : 0.0;
    w01 *= (h01.g > 0.0 && abs(h01.g - prevExpectedZ) <= prevDepthTol) ? 1.0 : 0.0;
    w11 *= (h11.g > 0.0 && abs(h11.g - prevExpectedZ) <= prevDepthTol) ? 1.0 : 0.0;

    float sumW = w00 + w10 + w01 + w11;
    if (sumW < 0.05) {
        return float2(spatialCenter, centerZ);
    }

    float prevShadow = (h00.r * w00 + h10.r * w10 + h01.r * w01 + h11.r * w11) / sumW;
    float clampedPrev = clamp(prevShadow, clampMin, clampMax);
    float filtered = lerp(clampedPrev, center.r, temporalParams.z);
    return float2(filtered, centerZ);
}

#endif
