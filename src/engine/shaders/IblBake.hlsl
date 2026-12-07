static const float PI = 3.14159265359;

cbuffer IblBakeConstants : register(b0, space1) {
    float4 skyZenithColor;     // rgb = sRGB zenith color, w = output width/height
    float4 skyHorizonColor;    // rgb = sRGB horizon color, w = roughness (for prefilter)
    float4 groundHorizonColor; // rgb = sRGB ground color, w = unused
};

RWTexture2D<float2> brdfLutOut : register(u0, space0);
RWTexture2DArray<float4> cubeOut : register(u0, space0);

float3 SrgbToLinear(float3 srgb) {
    float3 c = max(srgb, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(hi, lo, step(c, 0.04045));
}

float RadicalInverseVdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint N) {
    return float2(float(i) / float(N), RadicalInverseVdC(i));
}

float3 ImportanceSampleGGX(float2 xi, float3 N, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * PI * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));

    float3 H;
    H.x = cos(phi) * sinTheta;
    H.y = sin(phi) * sinTheta;
    H.z = cosTheta;

    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

float3 CubeFaceDir(uint face, float2 uv) {
    // uv in [-1, 1], with uv.y = -1 at top of face and +1 at bottom (Direct3D cubemap convention).
    switch (face) {
    case 0u: return normalize(float3( 1.0, -uv.y, -uv.x)); // +X
    case 1u: return normalize(float3(-1.0, -uv.y,  uv.x)); // -X
    case 2u: return normalize(float3( uv.x,  1.0,  uv.y)); // +Y
    case 3u: return normalize(float3( uv.x, -1.0, -uv.y)); // -Y
    case 4u: return normalize(float3( uv.x, -uv.y,  1.0)); // +Z
    default: return normalize(float3(-uv.x, -uv.y, -1.0)); // -Z
    }
}

float3 EvaluateIblSky(float3 dir) {
    float3 zenith = SrgbToLinear(skyZenithColor.rgb);
    float3 horizon = SrgbToLinear(skyHorizonColor.rgb);
    float3 ground = SrgbToLinear(groundHorizonColor.rgb);

    float up = dir.y;
    if (up >= 0.0) {
        float t = pow(saturate(up), 0.55);
        float3 sky = lerp(horizon, zenith, t);
        // Subtle soft zenith sky-dome luminance for realistic metallic highlights.
        sky += horizon * (0.28 * pow(saturate(up), 2.5));
        return sky;
    } else {
        float t = pow(saturate(-up), 0.45);
        return lerp(horizon * 0.78, ground, t);
    }
}

float GeometrySchlickGGX_IBL(float NdotV, float roughness) {
    float k = (roughness * roughness) * 0.5;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith_IBL(float NdotV, float NdotL, float roughness) {
    return GeometrySchlickGGX_IBL(NdotV, roughness) * GeometrySchlickGGX_IBL(NdotL, roughness);
}

[numthreads(8, 8, 1)]
void BrdfLutMain(uint3 tid : SV_DispatchThreadID) {
    uint size = (uint)skyZenithColor.w;
    if (tid.x >= size || tid.y >= size) {
        return;
    }

    float NdotV = max((float(tid.x) + 0.5) / float(size), 0.001);
    float roughness = max((float(tid.y) + 0.5) / float(size), 0.001);

    float3 V = float3(sqrt(max(1.0 - NdotV * NdotV, 0.0)), 0.0, NdotV);
    float3 N = float3(0.0, 0.0, 1.0);

    float A = 0.0;
    float B = 0.0;
    const uint SampleCount = 256u;
    for (uint i = 0u; i < SampleCount; ++i) {
        float2 xi = Hammersley(i, SampleCount);
        float3 H = ImportanceSampleGGX(xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = max(L.z, 0.0);
        float NdotH = max(H.z, 0.0);
        float VdotH = max(dot(V, H), 0.0);

        if (NdotL > 0.0) {
            float G = GeometrySmith_IBL(NdotV, NdotL, roughness);
            float G_Vis = (G * VdotH) / max(NdotH * NdotV, 0.0001);
            float Fc = pow(1.0 - VdotH, 5.0);
            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }

    brdfLutOut[tid.xy] = float2(A, B) / float(SampleCount);
}

[numthreads(8, 8, 1)]
void IrradianceCubeMain(uint3 tid : SV_DispatchThreadID) {
    uint size = (uint)skyZenithColor.w;
    if (tid.x >= size || tid.y >= size || tid.z >= 6u) {
        return;
    }

    float2 uv = ((float2(tid.xy) + 0.5) / float(size)) * 2.0 - 1.0;
    float3 N = CubeFaceDir(tid.z, uv);

    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);

    // Cosine-weighted hemisphere Monte Carlo integration:
    // pdf = cos(theta) / PI -> integral(L * cos(theta) / PI) = mean(L).
    float3 irradiance = 0.0;
    const uint SampleCount = 128u;
    for (uint i = 0u; i < SampleCount; ++i) {
        float2 xi = Hammersley(i, SampleCount);
        float phi = 2.0 * PI * xi.x;
        float cosTheta = sqrt(1.0 - xi.y);
        float sinTheta = sqrt(xi.y);
        float3 localDir = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
        float3 worldDir = normalize(tangent * localDir.x + bitangent * localDir.y + N * localDir.z);
        irradiance += EvaluateIblSky(worldDir);
    }

    cubeOut[tid] = float4(irradiance / float(SampleCount), 1.0);
}

[numthreads(8, 8, 1)]
void PrefilterCubeMain(uint3 tid : SV_DispatchThreadID) {
    uint size = (uint)skyZenithColor.w;
    if (tid.x >= size || tid.y >= size || tid.z >= 6u) {
        return;
    }

    float2 uv = ((float2(tid.xy) + 0.5) / float(size)) * 2.0 - 1.0;
    float3 N = CubeFaceDir(tid.z, uv);
    float3 R = N;
    float3 V = R;
    float roughness = clamp(skyHorizonColor.w, 0.01, 1.0);

    float3 prefiltered = 0.0;
    float totalWeight = 0.0;
    const uint SampleCount = 128u;
    for (uint i = 0u; i < SampleCount; ++i) {
        float2 xi = Hammersley(i, SampleCount);
        float3 H = ImportanceSampleGGX(xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            prefiltered += EvaluateIblSky(L) * NdotL;
            totalWeight += NdotL;
        }
    }

    cubeOut[tid] = float4(prefiltered / max(totalWeight, 0.0001), 1.0);
}
