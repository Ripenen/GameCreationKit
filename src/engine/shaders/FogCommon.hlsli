#ifndef GCK_FOG_COMMON_HLSLI
#define GCK_FOG_COMMON_HLSLI

float ComputeAtmosphericFogFactor(float3 cameraPos, float3 worldPos, float dist,
    float fogStart, float fogEnd, float fogDensity, float fogMaxOpacity,
    float fogHeightBase, float fogHeightFalloff, float fogHeightDensity) {
    float maxOp = saturate(fogMaxOpacity);
    if (maxOp <= 0.0001 || (fogDensity <= 0.0 && fogEnd <= fogStart && fogHeightDensity <= 0.0)) {
        return 0.0;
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
    if (fogHeightDensity > 0.0 && fogHeightFalloff > 0.0) {
        float h0 = max(cameraPos.y - fogHeightBase, 0.0);
        float h1 = max(worldPos.y - fogHeightBase, 0.0);
        float dh = h1 - h0;
        float exponentDelta = fogHeightFalloff * dh;
        float heightInt = (abs(exponentDelta) < 1e-4)
            ? exp(-fogHeightFalloff * 0.5 * (h0 + h1))
            : ((exp(-fogHeightFalloff * h0) - exp(-fogHeightFalloff * h1)) / exponentDelta);
        float effectiveDist = max(dist - fogStart * 0.45, 0.0);
        groundFog = 1.0 - exp(-effectiveDist * fogHeightDensity * max(heightInt, 0.0));
    }

    return saturate(1.0 - (1.0 - distFactor) * (1.0 - groundFog)) * maxOp;
}

#endif // GCK_FOG_COMMON_HLSLI
