#ifndef GCK_COMMON_MATH_HLSLI
#define GCK_COMMON_MATH_HLSLI

static const float PI = 3.14159265359;
static const float GOLDEN_ANGLE = 2.39996323;

float3 SrgbToLinear(float3 srgb) {
    float3 c = max(srgb, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(hi, lo, step(c, 0.04045));
}

float3 SafeNormalize(float3 v, float3 fallback) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12) ? (v * rsqrt(lenSq)) : fallback;
}

float InterleavedGradientNoise(float2 pixelPos) {
    return frac(52.9829189 * frac(dot(pixelPos, float2(0.06711056, 0.00583715))));
}

float ComputeLocalLightWindowedAttenuation(float distSq, float range) {
    float safeRange = max(range, 0.01);
    float ratio2 = distSq / (safeRange * safeRange);
    float smoothWindow = saturate(1.0 - ratio2 * ratio2);
    return (smoothWindow * smoothWindow) / (distSq + 1.0);
}

#endif // GCK_COMMON_MATH_HLSLI
