#ifdef GCK_DEPTH_RESOLVE
#ifdef GCK_SINGLE_SAMPLE
Texture2D<float> depthSourceTex : register(t0, space0);
#else
Texture2DMS<float> depthSourceMsaa : register(t0, space0);
#endif
#else
Texture2D<float4> sourceTexture : register(t0, space0);
Texture2DMS<float4> sourceMsaaTexture : register(t0, space0);
Texture2D<float4> bloomTexture : register(t1, space0);
#ifdef GCK_SINGLE_SAMPLE
Texture2D<float4> hdrTex : register(t2, space0);
#else
Texture2DMS<float4> hdrMsaaTexture : register(t2, space0);
#endif
#endif
SamplerState linearClampSampler : register(s0, space1);

cbuffer CompositeConstants : register(b0, space0) {
    float4 toneParams;       // x = exposure * exp2(postExposure), y = bloomIntensity, z = vignetteIntensity, w = toneMappingMode
    float4 screenParams;     // x = offscreenW, y = offscreenH, z = 1/offscreenW, w = 1/offscreenH
    float4 colorAdjParams;   // x = gamma, y = contrast, z = saturation, w = grainFrame
    float4 wbAndFxParams;    // x = temperature, y = tint, z = chromaticAberration, w = filmGrainIntensity
    float4 splitShadows;     // rgb = splitShadowsColor, w = splitBalance
    float4 splitHighlights;  // rgb = splitHighlightsColor, w = splitStrength
    float4 filmParams;       // x = filmGrainResponse, yzw = reserved
};

cbuffer PostConstants : register(b0, space1) {
    float4 params;
    // Prefilter:  x = invSrcW, y = invSrcH, z = threshold, w = softKnee
    // Downsample: x = invSrcW, y = invSrcH
    // Upsample:   x = invSrcW, y = invSrcH, z = filterRadius
    // FXAA:       x = invSrcW, y = invSrcH, z = aaMode (0 = Off, 1 = FXAA, 2 = FXAA High)
};

struct FullscreenVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

FullscreenVertexOutput FullscreenVertexMain(uint vertexId : SV_VertexID) {
    float2 ndc = float2((vertexId == 1) ? 3.0 : -1.0, (vertexId == 2) ? 3.0 : -1.0);
    FullscreenVertexOutput output;
    output.position = float4(ndc, 0.0, 1.0);
    output.uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return output;
}

#ifdef GCK_DEPTH_RESOLVE
// Resolves single-sample or MSAA hardware depth into linear view-space distance (m).
// params.x = proj[2][2], params.y = proj[3][2], params.z = +1 (world) or -1 (viewmodel overlay).
float DepthResolvePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    int2 p = int2(input.position.xy);
#ifdef GCK_SINGLE_SAMPLE
    float minDepth = depthSourceTex.Load(int3(p, 0));
#else
    uint w = 0, h = 0, numSamples = 1;
    depthSourceMsaa.GetDimensions(w, h, numSamples);
    float minDepth = 1.0;
    for (uint s = 0u; s < numSamples; ++s) {
        minDepth = min(minDepth, depthSourceMsaa.Load(p, s));
    }
#endif
    if (minDepth >= 0.9999) {
        if (params.z < 0.0) {
            discard;
        }
        return 0.0;
    }
    float denom = minDepth + params.x;
    float linearDist = params.y / (abs(denom) < 1e-6 ? -1e-6 : denom);
    return linearDist * params.z;
}
#else

float3 SanitizeHdr(float3 c) {
    bool3 valid = isfinite(c);
    return float3(
        valid.x ? clamp(c.x, 0.0, 65504.0) : 0.0,
        valid.y ? clamp(c.y, 0.0, 65504.0) : 0.0,
        valid.z ? clamp(c.z, 0.0, 65504.0) : 0.0);
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 ResolveHdrMsaaKaris(Texture2DMS<float4> msaaTex, int2 p) {
    uint w = 0, h = 0, numSamples = 1;
    msaaTex.GetDimensions(w, h, numSamples);

    float3 sumColor = float3(0.0, 0.0, 0.0);
    float sumWeight = 0.0;
    for (uint s = 0u; s < numSamples; ++s) {
        float3 c = SanitizeHdr(msaaTex.Load(p, s).rgb);
        float weight = 1.0 / (1.0 + max(c.r, max(c.g, c.b)));
        sumColor += c * weight;
        sumWeight += weight;
    }
    return sumColor / max(sumWeight, 1e-5);
}

// Per-sample Karis-weighted 4x MSAA HDR resolve (only executed when Bloom needs resolved HDR).
float4 HdrResolvePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    return float4(ResolveHdrMsaaKaris(sourceMsaaTexture, int2(input.position.xy)), 1.0);
}

float3 PrefilterColor(float3 color, float threshold, float softKnee) {
    color = min(color, 16.0);
    float brightness = max(color.r, max(color.g, color.b));
    float knee = threshold * softKnee + 1e-5;
    float soft = brightness - threshold + knee;
    soft = clamp(soft, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contribution = max(soft, brightness - threshold) / max(brightness, 1e-5);
    return color * max(contribution, 0.0);
}

// 13-tap Jimenez / URP-style downsample filter with Karis weighting for firefly suppression.
float4 BloomPrefilterPixelMain(FullscreenVertexOutput input) : SV_Target0 {
    float2 texel = params.xy;
    float2 uv = input.uv;

    float3 a = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0,  2.0), 0).rgb;
    float3 b = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 0.0,  2.0), 0).rgb;
    float3 c = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0,  2.0), 0).rgb;
    float3 d = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0,  0.0), 0).rgb;
    float3 e = sourceTexture.SampleLevel(linearClampSampler, uv, 0).rgb;
    float3 f = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0,  0.0), 0).rgb;
    float3 g = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0, -2.0), 0).rgb;
    float3 h = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 0.0, -2.0), 0).rgb;
    float3 i = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0, -2.0), 0).rgb;

    float3 j = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-1.0,  1.0), 0).rgb;
    float3 k = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 1.0,  1.0), 0).rgb;
    float3 l = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-1.0, -1.0), 0).rgb;
    float3 m = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 1.0, -1.0), 0).rgb;

    float3 g0 = SanitizeHdr((a + b + d + e) * 0.25);
    float3 g1 = SanitizeHdr((b + c + e + f) * 0.25);
    float3 g2 = SanitizeHdr((d + e + g + h) * 0.25);
    float3 g3 = SanitizeHdr((e + f + h + i) * 0.25);
    float3 g4 = SanitizeHdr((j + k + l + m) * 0.25);

    float w0 = 0.125 / (1.0 + Luminance(g0));
    float w1 = 0.125 / (1.0 + Luminance(g1));
    float w2 = 0.125 / (1.0 + Luminance(g2));
    float w3 = 0.125 / (1.0 + Luminance(g3));
    float w4 = 0.500 / (1.0 + Luminance(g4));
    float3 avg = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(w0 + w1 + w2 + w3 + w4, 1e-5);

    return float4(PrefilterColor(avg, params.z, params.w), 1.0);
}

float4 BloomDownsamplePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    float2 texel = params.xy;
    float2 uv = input.uv;

    float3 a = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0,  2.0), 0).rgb;
    float3 b = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 0.0,  2.0), 0).rgb;
    float3 c = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0,  2.0), 0).rgb;
    float3 d = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0,  0.0), 0).rgb;
    float3 e = sourceTexture.SampleLevel(linearClampSampler, uv, 0).rgb;
    float3 f = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0,  0.0), 0).rgb;
    float3 g = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-2.0, -2.0), 0).rgb;
    float3 h = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 0.0, -2.0), 0).rgb;
    float3 i = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 2.0, -2.0), 0).rgb;

    float3 j = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-1.0,  1.0), 0).rgb;
    float3 k = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 1.0,  1.0), 0).rgb;
    float3 l = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2(-1.0, -1.0), 0).rgb;
    float3 m = sourceTexture.SampleLevel(linearClampSampler, uv + texel * float2( 1.0, -1.0), 0).rgb;

    float3 color = e * 0.125;
    color += (a + c + g + i) * 0.03125;
    color += (b + d + f + h) * 0.0625;
    color += (j + k + l + m) * 0.125;
    return float4(SanitizeHdr(color), 1.0);
}

// 9-tap tent filter blended additively into the higher-resolution bloom mip.
float4 BloomUpsamplePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    float2 offset = params.xy * params.z;
    float2 uv = input.uv;

    float3 a = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-offset.x,  offset.y), 0).rgb;
    float3 b = sourceTexture.SampleLevel(linearClampSampler, uv + float2(      0.0,  offset.y), 0).rgb;
    float3 c = sourceTexture.SampleLevel(linearClampSampler, uv + float2( offset.x,  offset.y), 0).rgb;
    float3 d = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-offset.x,       0.0), 0).rgb;
    float3 e = sourceTexture.SampleLevel(linearClampSampler, uv, 0).rgb;
    float3 f = sourceTexture.SampleLevel(linearClampSampler, uv + float2( offset.x,       0.0), 0).rgb;
    float3 g = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-offset.x, -offset.y), 0).rgb;
    float3 h = sourceTexture.SampleLevel(linearClampSampler, uv + float2(      0.0, -offset.y), 0).rgb;
    float3 i = sourceTexture.SampleLevel(linearClampSampler, uv + float2( offset.x, -offset.y), 0).rgb;

    float3 upsample = (e * 4.0 + (b + d + f + h) * 2.0 + (a + c + g + i)) * (1.0 / 16.0);
    return float4(SanitizeHdr(upsample), 1.0);
}

// ACES Filmic Tone Mapping (Stephen Hill / Krzysztof Narkowicz RRT+ODT fit).
float3 AcesFilmicToneMap(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

// Khronos PBR Neutral Tone Mapping (preserves saturated cel-shaded hues without hue shifts).
float3 NeutralToneMap(float3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;

    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;

    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) {
        return saturate(color);
    }

    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;

    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return saturate(lerp(color, newPeak.xxx, g));
}

float3 LinearToSrgb(float3 linearColor) {
    float3 c = saturate(linearColor);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return lerp(hi, lo, step(c, 0.0031308));
}

float3 ApplyWhiteBalance(float3 linRgb, float temperature, float tint) {
    if (abs(temperature) < 1e-4 && abs(tint) < 1e-4) {
        return linRgb;
    }
    // Standard illuminant chromaticity + CAT02 LMS white balance in linear HDR space.
    float t1 = temperature * 0.55;
    float t2 = tint * 0.55;
    float x = 0.31271 - t1 * (t1 < 0.0 ? 0.1 : 0.05);
    float y = (2.87 * x - 3.0 * x * x - 0.27509507) + t2 * 0.05;
    float Y = 1.0;
    float X = Y * x / max(y, 1e-4);
    float Z = Y * (1.0 - x - y) / max(y, 1e-4);

    static const float3x3 kLinToLms = float3x3(
         0.3904054, 0.5499412, 0.0089263,
         0.0708415, 0.9631717, 0.0013577,
         0.0231082, 0.1280217, 0.9362454
    );
    static const float3x3 kLmsToLin = float3x3(
         2.8584787, -1.6287901, -0.0248910,
        -0.2101825,  1.1582003,  0.0003242,
        -0.0418120, -0.1181690,  1.0686740
    );
    float3 refLms = float3(0.949237, 1.03542, 1.08728);
    float3 curLms = float3(
         0.7328 * X + 0.4296 * Y - 0.1624 * Z,
        -0.7036 * X + 1.6975 * Y + 0.0061 * Z,
         0.0030 * X + 0.0136 * Y + 0.9834 * Z
    );
    float3 balance = refLms / max(curLms, 1e-4);
    float3 lms = mul(kLinToLms, linRgb) * balance;
    return max(mul(kLmsToLin, lms), 0.0);
}

uint HashPcg3(uint3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v.x ^ v.y ^ v.z;
}

float4 CompositePixelMain(FullscreenVertexOutput input) : SV_Target0 {
    float caStrength = wbAndFxParams.z;
    float2 caOffset = (input.uv - 0.5) * (caStrength * 0.010);

#ifdef GCK_DIRECT_MSAA
#ifdef GCK_SINGLE_SAMPLE
    float3 hdrColor;
    if (caStrength > 0.0001) {
        hdrColor.r = hdrTex.SampleLevel(linearClampSampler, saturate(input.uv + caOffset), 0).r;
        hdrColor.g = hdrTex.Load(int3(int2(input.position.xy), 0)).g;
        hdrColor.b = hdrTex.SampleLevel(linearClampSampler, saturate(input.uv - caOffset), 0).b;
    } else {
        hdrColor = hdrTex.Load(int3(int2(input.position.xy), 0)).rgb;
    }
#else
    float3 hdrColor;
    if (caStrength > 0.0001) {
        float2 maxCoord = max(screenParams.xy - 1.0, float2(0.0, 0.0));
        int2 pR = int2(clamp((input.uv + caOffset) * screenParams.xy, float2(0.0, 0.0), maxCoord));
        int2 pB = int2(clamp((input.uv - caOffset) * screenParams.xy, float2(0.0, 0.0), maxCoord));
        hdrColor.r = ResolveHdrMsaaKaris(hdrMsaaTexture, pR).r;
        hdrColor.g = ResolveHdrMsaaKaris(hdrMsaaTexture, int2(input.position.xy)).g;
        hdrColor.b = ResolveHdrMsaaKaris(hdrMsaaTexture, pB).b;
    } else {
        hdrColor = ResolveHdrMsaaKaris(hdrMsaaTexture, int2(input.position.xy));
    }
#endif
    float3 combined = hdrColor * toneParams.x;
#else
    float3 hdrColor;
    if (caStrength > 0.0001) {
        hdrColor.r = sourceTexture.SampleLevel(linearClampSampler, saturate(input.uv + caOffset), 0).r;
        hdrColor.g = sourceTexture.SampleLevel(linearClampSampler, input.uv, 0).g;
        hdrColor.b = sourceTexture.SampleLevel(linearClampSampler, saturate(input.uv - caOffset), 0).b;
    } else {
        hdrColor = sourceTexture.SampleLevel(linearClampSampler, input.uv, 0).rgb;
    }
    float3 bloom = bloomTexture.SampleLevel(linearClampSampler, input.uv, 0).rgb;
    float3 combined = (hdrColor + bloom * toneParams.y) * toneParams.x;
#endif

    // Sanitize HDR, apply linear white balance, and radial vignette before tone mapping.
    combined = SanitizeHdr(combined);
    combined = ApplyWhiteBalance(combined, wbAndFxParams.x, wbAndFxParams.y);
    float2 centered = input.uv * 2.0 - 1.0;
    float vignette = 1.0 - dot(centered, centered) * toneParams.z;
    combined *= saturate(vignette);

    float3 mapped = toneParams.w > 0.5 ? NeutralToneMap(combined) : AcesFilmicToneMap(combined);
    float3 srgb = LinearToSrgb(mapped);

    // Split toning (soft-light shadow & highlight tinting by luminance + balance).
    float splitStrength = splitHighlights.w;
    if (splitStrength > 0.001) {
        float lum = saturate(Luminance(srgb));
        float t = saturate(lum + splitShadows.w * 0.5);
        float3 tintCol = lerp(splitShadows.rgb, splitHighlights.rgb, smoothstep(0.0, 1.0, t));
        float3 softLit = select(tintCol < 0.5,
            2.0 * srgb * tintCol + srgb * srgb * (1.0 - 2.0 * tintCol),
            sqrt(max(srgb, 0.0)) * (2.0 * tintCol - 1.0) + 2.0 * srgb * (1.0 - tintCol));
        srgb = lerp(srgb, saturate(softLit), splitStrength);
    }

    // Perceptual color adjustments: contrast, midtone gamma, saturation.
    if (abs(colorAdjParams.y) > 1e-4) {
        srgb = saturate((srgb - 0.5) * (1.0 + colorAdjParams.y) + 0.5);
    }
    if (abs(colorAdjParams.x - 1.0) > 1e-4) {
        srgb = pow(max(srgb, 0.0), 1.0 / max(colorAdjParams.x, 0.1));
    }
    if (abs(colorAdjParams.z) > 1e-4) {
        float gradeLuma = Luminance(srgb);
        srgb = saturate(lerp(gradeLuma.xxx, srgb, 1.0 + colorAdjParams.z));
    }

    // Animated luminance-weighted film grain (24fps cadence).
    float grainIntensity = wbAndFxParams.w;
    if (grainIntensity > 0.0005) {
        uint2 grainCoord = uint2(max(input.position.xy, 0.0));
        uint frameSeed = uint(max(colorAdjParams.w, 0.0));
        float h = float(HashPcg3(uint3(grainCoord, frameSeed)) & 0x00FFFFFFu) * (1.0 / 16777216.0);
        float grain = h * 2.0 - 1.0;
        float grainLuma = Luminance(srgb);
        float response = 1.0 - smoothstep(0.30, 0.95, grainLuma) * filmParams.x;
        srgb = saturate(srgb + grain * grainIntensity * response);
    }

    // Store Rec.601 luma in alpha for zero-cost luma reads in the subsequent FXAA/SMAA pass.
    float luma = dot(srgb, float3(0.299, 0.587, 0.114));
    return float4(srgb, luma);
}

// High-quality FXAA 3.11 pass running on the 3D LDR sRGB+Luma buffer before UI/text rendering.
// params.z: 0 = fast 1-tap blit (Off), 1 = FXAA Balanced, 2 = FXAA High.
float4 FxaaPixelMain(FullscreenVertexOutput input) : SV_Target0 {
    float2 uv = input.uv;
    float4 rgbyM = sourceTexture.SampleLevel(linearClampSampler, uv, 0);
    if (params.z < 0.5) {
        return float4(rgbyM.rgb, 1.0);
    }

    const bool highQuality = params.z >= 1.5;
    const float edgeThreshold = highQuality ? 0.0625 : 0.0833;
    static const float FXAA_EDGE_THRESHOLD_MIN = 0.0312;
    const float subpixAmount = highQuality ? 0.75 : 0.50;
    static const float kSearchStepsBalanced[10] = {1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 4.0, 8.0};
    static const float kSearchStepsHigh[12] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0};

    float2 rcpFrame = params.xy;
    float lumaM = rgbyM.a;
    float lumaN = sourceTexture.SampleLevel(linearClampSampler, uv + float2(0.0, -rcpFrame.y), 0).a;
    float lumaS = sourceTexture.SampleLevel(linearClampSampler, uv + float2(0.0,  rcpFrame.y), 0).a;
    float lumaW = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-rcpFrame.x, 0.0), 0).a;
    float lumaE = sourceTexture.SampleLevel(linearClampSampler, uv + float2( rcpFrame.x, 0.0), 0).a;

    float rangeMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float rangeMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float range = rangeMax - rangeMin;

    if (range < max(FXAA_EDGE_THRESHOLD_MIN, rangeMax * edgeThreshold)) {
        return float4(rgbyM.rgb, 1.0);
    }

    float lumaNW = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-rcpFrame.x, -rcpFrame.y), 0).a;
    float lumaNE = sourceTexture.SampleLevel(linearClampSampler, uv + float2( rcpFrame.x, -rcpFrame.y), 0).a;
    float lumaSW = sourceTexture.SampleLevel(linearClampSampler, uv + float2(-rcpFrame.x,  rcpFrame.y), 0).a;
    float lumaSE = sourceTexture.SampleLevel(linearClampSampler, uv + float2( rcpFrame.x,  rcpFrame.y), 0).a;

    float lumaNS = lumaN + lumaS;
    float lumaWE = lumaW + lumaE;
    float lumaNWSW = lumaNW + lumaSW;
    float lumaNENE = lumaNE + lumaSE;
    float lumaNWNE = lumaNW + lumaNE;
    float lumaSWSE = lumaSW + lumaSE;

    float edgeHorz = abs(lumaNWSW - 2.0 * lumaW) + abs(lumaNS - 2.0 * lumaM) * 2.0 + abs(lumaNENE - 2.0 * lumaE);
    float edgeVert = abs(lumaNWNE - 2.0 * lumaN) + abs(lumaWE - 2.0 * lumaM) * 2.0 + abs(lumaSWSE - 2.0 * lumaS);
    bool horzSpan = edgeHorz >= edgeVert;

    float luma1 = horzSpan ? lumaN : lumaW;
    float luma2 = horzSpan ? lumaS : lumaE;
    float grad1 = abs(luma1 - lumaM);
    float grad2 = abs(luma2 - lumaM);
    bool is1Steeper = grad1 >= grad2;
    float gradScaled = 0.25 * max(grad1, grad2);

    float stepLength = horzSpan ? rcpFrame.y : rcpFrame.x;
    float lumaLocalAvg;
    if (is1Steeper) {
        stepLength = -stepLength;
        lumaLocalAvg = 0.5 * (luma1 + lumaM);
    } else {
        lumaLocalAvg = 0.5 * (luma2 + lumaM);
    }

    float2 currentUv = uv;
    if (horzSpan) {
        currentUv.y += stepLength * 0.5;
    } else {
        currentUv.x += stepLength * 0.5;
    }

    float2 offset = horzSpan ? float2(rcpFrame.x, 0.0) : float2(0.0, rcpFrame.y);
    float2 uv1 = currentUv - offset;
    float2 uv2 = currentUv + offset;

    float lumaEnd1 = sourceTexture.SampleLevel(linearClampSampler, uv1, 0).a - lumaLocalAvg;
    float lumaEnd2 = sourceTexture.SampleLevel(linearClampSampler, uv2, 0).a - lumaLocalAvg;
    bool reached1 = abs(lumaEnd1) >= gradScaled;
    bool reached2 = abs(lumaEnd2) >= gradScaled;

    if (!reached1) uv1 -= offset;
    if (!reached2) uv2 += offset;

    if (!reached1 || !reached2) {
        const int searchCount = highQuality ? 12 : 10;
        for (int i = 1; i < searchCount; ++i) {
            if (!reached1) {
                lumaEnd1 = sourceTexture.SampleLevel(linearClampSampler, uv1, 0).a - lumaLocalAvg;
                reached1 = abs(lumaEnd1) >= gradScaled;
            }
            if (!reached2) {
                lumaEnd2 = sourceTexture.SampleLevel(linearClampSampler, uv2, 0).a - lumaLocalAvg;
                reached2 = abs(lumaEnd2) >= gradScaled;
            }
            if (reached1 && reached2) {
                break;
            }
            float stepMul = highQuality ? kSearchStepsHigh[i] : kSearchStepsBalanced[i];
            if (!reached1) uv1 -= offset * stepMul;
            if (!reached2) uv2 += offset * stepMul;
        }
    }

    float dist1 = horzSpan ? (uv.x - uv1.x) : (uv.y - uv1.y);
    float dist2 = horzSpan ? (uv2.x - uv.x) : (uv2.y - uv.y);
    bool dir1Closer = dist1 < dist2;
    float distMin = min(dist1, dist2);
    float spanLen = dist1 + dist2;
    float pixelOffset = -distMin / max(spanLen, 1e-6) + 0.5;

    bool lumaMLtZero = lumaM < lumaLocalAvg;
    bool goodSpan = ((dir1Closer ? lumaEnd1 : lumaEnd2) < 0.0) != lumaMLtZero;
    float finalOffset = goodSpan ? pixelOffset : 0.0;

    float lumaAvg = (2.0 * (lumaNS + lumaWE) + lumaNWSW + lumaNENE) * (1.0 / 12.0);
    float subpix = clamp(abs(lumaAvg - lumaM) / range, 0.0, 1.0);
    subpix = (-2.0 * subpix + 3.0) * subpix * subpix;
    float subpixOffset = subpix * subpix * subpixAmount;

    finalOffset = max(finalOffset, subpixOffset);

    float2 finalUv = uv;
    if (horzSpan) {
        finalUv.y += finalOffset * stepLength;
    } else {
        finalUv.x += finalOffset * stepLength;
    }

    return float4(sourceTexture.SampleLevel(linearClampSampler, finalUv, 0).rgb, 1.0);
}
#endif
