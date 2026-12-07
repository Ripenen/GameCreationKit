// Dedicated 4x MSAA isotropic comic ink outline post-effect.
// - Silhouette boundaries against sky/unlit use foreground mask Sobel.
// - Depth steps use one-sided second-derivative (Laplacian) of exact 1/Z: strictly zero on flat
//   floors, roads, and tilted walls at any grazing angle, while catching 0.5m+ steps (like stairs)
//   cleanly on the foreground edge even when viewed level with the tread.
// - Hard geometric creases combine Sobel and center-to-cardinal normal differences so 1-px-thin
//   horizontal surfaces (stair treads) never cancel out in [-1, 0, +1] Sobel filters.
// - Open sky skips samples 1..3 (12 loads instead of 36); foreground runs full 4x MSAA.

float ComputeOutlineFogFade(float dist) {
    float fogMaxOpacity = saturate(fogParams.w);
    if (fogMaxOpacity <= 0.0001) {
        return 1.0;
    }
    float fogStart = fogParams.x;
    float fogEnd = fogParams.y;
    float fogDensity = fogParams.z;
    float d = max(dist - fogStart, 0.0);
    float expFactor = (fogDensity > 0.0) ? (1.0 - exp(-(d * fogDensity) * (d * fogDensity))) : 0.0;
    float distFactor = expFactor;
    if (fogEnd > fogStart) {
        float rangeT = saturate(d / (fogEnd - fogStart));
        float rangeFactor = rangeT * rangeT * (3.0 - 2.0 * rangeT);
        distFactor = 1.0 - (1.0 - expFactor) * (1.0 - rangeFactor);
    }
    float clear = 1.0 - saturate(distFactor) * fogMaxOpacity;
    return clear * clear;
}

float EvaluateOutlineSample(
    float4 t00, float4 t01, float4 t02,
    float4 t10, float4 t11, float4 t12,
    float4 t20, float4 t21, float4 t22,
    float invStep) {
    // Explicitly unlit / no-outline foreground pixels (e.g. glowing projectiles) never receive ink.
    if (t11.a < -0.5) {
        return 0.0;
    }
    // Treat adjacent no-outline pixels as matching the center pixel so unlit objects
    // never stamp a dark ink halo onto the sand or sky behind them.
    if (t00.a < -0.5) t00 = t11;
    if (t01.a < -0.5) t01 = t11;
    if (t02.a < -0.5) t02 = t11;
    if (t10.a < -0.5) t10 = t11;
    if (t12.a < -0.5) t12 = t11;
    if (t20.a < -0.5) t20 = t11;
    if (t21.a < -0.5) t21 = t11;
    if (t22.a < -0.5) t22 = t11;

    float4 closest = t11;
    if (t00.a > closest.a) closest = t00;
    if (t01.a > closest.a) closest = t01;
    if (t02.a > closest.a) closest = t02;
    if (t10.a > closest.a) closest = t10;
    if (t12.a > closest.a) closest = t12;
    if (t20.a > closest.a) closest = t20;
    if (t21.a > closest.a) closest = t21;
    if (t22.a > closest.a) closest = t22;

    if (closest.a < 1e-4) {
        return 0.0;
    }

    float minD = 1.0 / closest.a;
    float minA = min(min(min(t00.a, t01.a), min(t02.a, t10.a)),
        min(min(t11.a, t12.a), min(min(t20.a, t21.a), t22.a)));

    if (minA < 1e-4) {
        // Silhouettes against open sky stay crisp across the entire visible dune horizon,
        // tapering ink opacity subtly at long distance.
        float skyFade = 1.0 - smoothstep(max(outlineExtra.y * 1.4, 230.0), max(outlineExtra.z * 1.4, 380.0), minD);
        if (skyFade <= 0.001) {
            return 0.0;
        }
        float m00 = t00.a > 1e-4 ? 1.0 : 0.0;
        float m01 = t01.a > 1e-4 ? 1.0 : 0.0;
        float m02 = t02.a > 1e-4 ? 1.0 : 0.0;
        float m10 = t10.a > 1e-4 ? 1.0 : 0.0;
        float m12 = t12.a > 1e-4 ? 1.0 : 0.0;
        float m20 = t20.a > 1e-4 ? 1.0 : 0.0;
        float m21 = t21.a > 1e-4 ? 1.0 : 0.0;
        float m22 = t22.a > 1e-4 ? 1.0 : 0.0;

        float gxM = (-m00 - 2.0 * m10 - m20 + m02 + 2.0 * m12 + m22) * 0.25;
        float gyM = (-m00 - 2.0 * m01 - m02 + m20 + 2.0 * m21 + m22) * 0.25;
        float maskGrad = sqrt(gxM * gxM + gyM * gyM);
        float skyInkAlpha = lerp(0.92, 0.62, smoothstep(25.0, 140.0, minD));
        float fogFade = ComputeOutlineFogFade(minD);
        return smoothstep(0.18, 0.55, maskGrad) * skyFade * skyInkAlpha * fogFade;
    }

    float fade = (1.0 - smoothstep(outlineExtra.y, outlineExtra.z, minD)) * ComputeOutlineFogFade(minD);
    if (fade <= 0.001) {
        return 0.0;
    }

    // One-sided second derivative of exact 1/Z (positive only on the closer/foreground edge).
    // Threshold increases gently with distance so minor overlapping car parts stop darkening
    // far silhouettes into a solid blob while outer object silhouettes stay readable.
    float lapH = max(2.0 * t11.a - t10.a - t12.a, 0.0);
    float lapV = max(2.0 * t11.a - t01.a - t21.a, 0.0);
    float lapD1 = max(2.0 * t11.a - t00.a - t22.a, 0.0) * 0.7071;
    float lapD2 = max(2.0 * t11.a - t02.a - t20.a, 0.0) * 0.7071;
    float lapDepth = max(max(lapH, lapV), max(lapD1, lapD2));
    float relDepthJump = (lapDepth * invStep) / max(t11.a, 1e-4);
    float distDepthThresh = outlineParams.z * (1.0 + smoothstep(14.0, 75.0, minD) * 1.4);
    float depthInk = smoothstep(distDepthThresh * 0.65, distDepthThresh * 1.45, relDepthJump);
    float depthInkAlpha = depthInk * lerp(0.92, 0.38, smoothstep(16.0, 85.0, minD)) * fade;

    // Internal normal creases gracefully fade out over 12..42 m so distant props/vehicles keep
    // their painted albedo instead of collapsing into dark ink clusters.
    float normalDistFade = 1.0 - smoothstep(12.0, 42.0, minD);
    if (normalDistFade <= 0.001) {
        return depthInkAlpha;
    }

    float3 gxN = (-t00.xyz - 2.0 * t10.xyz - t20.xyz + t02.xyz + 2.0 * t12.xyz + t22.xyz) * 0.25;
    float3 gyN = (-t00.xyz - 2.0 * t01.xyz - t02.xyz + t20.xyz + 2.0 * t21.xyz + t22.xyz) * 0.25;
    float sobelN = sqrt(dot(gxN, gxN) + dot(gyN, gyN));

    float3 dN0 = t11.xyz - t01.xyz;
    float3 dN1 = t11.xyz - t21.xyz;
    float3 dN2 = t11.xyz - t10.xyz;
    float3 dN3 = t11.xyz - t12.xyz;
    float centerN = sqrt(max(max(dot(dN0, dN0), dot(dN1, dN1)), max(dot(dN2, dN2), dot(dN3, dN3)))) * 0.72;
    float normalGrad = max(sobelN, centerN);

    float distNormalThresh = outlineParams.w * (1.0 + smoothstep(8.0, 40.0, minD) * 0.75);
    float normalInk = smoothstep(distNormalThresh * 0.65, distNormalThresh * 1.35, normalGrad);
    float normalInkAlpha = normalInk * normalDistFade * fade * 0.90;

    return max(depthInkAlpha, normalInkAlpha);
}

float EvaluateComicOutline(int2 pixelCoord) {
    int2 maxCoord = int2(screenParams.xy) - int2(1, 1);
    int x1 = clamp(pixelCoord.x, 0, maxCoord.x);
    int y1 = clamp(pixelCoord.y, 0, maxCoord.y);

#ifdef GCK_SINGLE_SAMPLE
    float4 t11 = normalTex.Load(int3(x1, y1, 0));
    float centerDist = (t11.a > 1e-4) ? (1.0 / t11.a) : 1000.0;
#else
    uint texW = 0, texH = 0, numSamples = 1;
    normalMsaa.GetDimensions(texW, texH, numSamples);
    float4 t11 = normalMsaa.Load(int2(x1, y1), 0);
    float centerDist = (t11.a > 1e-4) ? (1.0 / t11.a) : 1000.0;
#endif

    float distStepScale = lerp(1.0, 0.55, smoothstep(10.0, 38.0, centerDist));
    int stepPx = max(1, int(round(outlineParams.y * (screenParams.y / 1080.0) * 0.75 * distStepScale)));

    int x0 = clamp(pixelCoord.x - stepPx, 0, maxCoord.x);
    int x2 = clamp(pixelCoord.x + stepPx, 0, maxCoord.x);
    int y0 = clamp(pixelCoord.y - stepPx, 0, maxCoord.y);
    int y2 = clamp(pixelCoord.y + stepPx, 0, maxCoord.y);

    float invStep = 1.0 / float(stepPx);

#ifdef GCK_SINGLE_SAMPLE
    float4 t00 = normalTex.Load(int3(x0, y0, 0));
    float4 t01 = normalTex.Load(int3(x1, y0, 0));
    float4 t02 = normalTex.Load(int3(x2, y0, 0));
    float4 t10 = normalTex.Load(int3(x0, y1, 0));
    float4 t12 = normalTex.Load(int3(x2, y1, 0));
    float4 t20 = normalTex.Load(int3(x0, y2, 0));
    float4 t21 = normalTex.Load(int3(x1, y2, 0));
    float4 t22 = normalTex.Load(int3(x2, y2, 0));

    float maxA = max(max(max(t00.a, t01.a), max(t02.a, t10.a)),
        max(max(t11.a, t12.a), max(max(t20.a, t21.a), t22.a)));
    if (maxA < 1e-4) {
        return 0.0;
    }
    return saturate(EvaluateOutlineSample(t00, t01, t02, t10, t11, t12, t20, t21, t22, invStep));
#else
    // Load sample 0 neighborhood + remaining center samples to skip pure open sky quickly.
    float4 t00 = normalMsaa.Load(int2(x0, y0), 0);
    float4 t01 = normalMsaa.Load(int2(x1, y0), 0);
    float4 t02 = normalMsaa.Load(int2(x2, y0), 0);
    float4 t10 = normalMsaa.Load(int2(x0, y1), 0);
    float4 t12 = normalMsaa.Load(int2(x2, y1), 0);
    float4 t20 = normalMsaa.Load(int2(x0, y2), 0);
    float4 t21 = normalMsaa.Load(int2(x1, y2), 0);
    float4 t22 = normalMsaa.Load(int2(x2, y2), 0);

    float maxA0 = max(max(max(t00.a, t01.a), max(t02.a, t10.a)),
        max(max(t11.a, t12.a), max(max(t20.a, t21.a), t22.a)));
    float maxCenterOther = 0.0;
    for (uint sCheck = 1u; sCheck < numSamples; ++sCheck) {
        maxCenterOther = max(maxCenterOther, normalMsaa.Load(int2(x1, y1), sCheck).a);
    }
    if (maxA0 < 1e-4 && maxCenterOther < 1e-4) {
        return 0.0;
    }

    float inkSum = EvaluateOutlineSample(t00, t01, t02, t10, t11, t12, t20, t21, t22, invStep);
    for (uint s = 1u; s < numSamples; ++s) {
        inkSum += EvaluateOutlineSample(
            normalMsaa.Load(int2(x0, y0), s),
            normalMsaa.Load(int2(x1, y0), s),
            normalMsaa.Load(int2(x2, y0), s),
            normalMsaa.Load(int2(x0, y1), s),
            normalMsaa.Load(int2(x1, y1), s),
            normalMsaa.Load(int2(x2, y1), s),
            normalMsaa.Load(int2(x0, y2), s),
            normalMsaa.Load(int2(x1, y2), s),
            normalMsaa.Load(int2(x2, y2), s),
            invStep);
    }

    return saturate(inkSum / float(max(numSamples, 1u)));
#endif
}
