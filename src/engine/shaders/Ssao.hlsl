#include "CommonMath.hlsli"

cbuffer SsaoConstants : register(b0, space0) {
    float4x4 proj;
    float4 screenParams; // x = fullWidth, y = fullHeight, z = halfWidth, w = halfHeight
    float4 ssaoParams;   // x = radius, y = bias, z = intensity, w = enabled (1 or 0)
};

cbuffer BlurConstants : register(b0, space1) {
    float4 blurDir; // xy = texel direction (1/halfW, 0) or (0, 1/halfH), z = fullWidth, w = fullHeight
};

#ifdef GCK_SINGLE_SAMPLE
Texture2D<float> depthTex : register(t0, space0);
#else
Texture2DMS<float> depthMsaa : register(t0, space0);
#endif
Texture2D<float> ssaoInput : register(t1, space0);
SamplerState linearClampSampler : register(s0, space1);

struct FullscreenVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

float LoadFullDepth(int2 fullCoord, int2 maxCoord) {
    int2 c = clamp(fullCoord, int2(0, 0), maxCoord);
#ifdef GCK_SINGLE_SAMPLE
    return depthTex.Load(int3(c, 0));
#else
    return depthMsaa.Load(c, 0);
#endif
}

// Fast analytical right-handed D3D12 [0, 1] linear view-space Z (avoids 4x4 matrix multiply).
float LinearViewZ(float depth) {
    float denom = depth + proj[2][2];
    return -proj[2][3] / (abs(denom) < 1e-6 ? -1e-6 : denom);
}

float3 ReconstructViewPosFast(float2 uv, float depth, float invProj00, float invProj11) {
    float viewZ = LinearViewZ(depth);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x * (-viewZ) * invProj00, ndc.y * (-viewZ) * invProj11, viewZ);
}

float3 ReconstructViewPosFromCoord(int2 fullCoord, int2 maxCoord, float2 invFullSize, float invProj00, float invProj11) {
    float d = LoadFullDepth(fullCoord, maxCoord);
    float2 uv = (float2(fullCoord) + 0.5) * invFullSize;
    return ReconstructViewPosFast(uv, d, invProj00, invProj11);
}

float SsaoPixelMain(FullscreenVertexOutput input) : SV_Target0 {
    if (ssaoParams.w < 0.5) {
        return 1.0;
    }

    int2 fullSize = int2(screenParams.xy);
    int2 maxCoord = fullSize - int2(1, 1);
    float2 invFullSize = 1.0 / screenParams.xy;

    int2 fullCoord = clamp(int2(input.uv * screenParams.xy), int2(0, 0), maxCoord);
    float centerDepth = LoadFullDepth(fullCoord, maxCoord);
    if (centerDepth >= 0.9999) {
        return 1.0;
    }

    float proj00 = proj[0][0];
    float proj11 = proj[1][1];
    float invProj00 = 1.0 / max(abs(proj00), 1e-5);
    float invProj11 = 1.0 / max(abs(proj11), 1e-5);

    float3 P = ReconstructViewPosFast((float2(fullCoord) + 0.5) * invFullSize, centerDepth, invProj00, invProj11);

    // Edge-preserving view-space normal reconstruction using 1-px minimum-slope neighbor differences
    // so thin object edges do not reconstruct corrupted normals from across silhouettes.
    float3 Pl = ReconstructViewPosFromCoord(fullCoord + int2(-1, 0), maxCoord, invFullSize, invProj00, invProj11);
    float3 Pr = ReconstructViewPosFromCoord(fullCoord + int2( 1, 0), maxCoord, invFullSize, invProj00, invProj11);
    float3 Pu = ReconstructViewPosFromCoord(fullCoord + int2( 0,-1), maxCoord, invFullSize, invProj00, invProj11);
    float3 Pd = ReconstructViewPosFromCoord(fullCoord + int2( 0, 1), maxCoord, invFullSize, invProj00, invProj11);

    float3 dX;
    if (fullCoord.x < 1) {
        dX = Pr - P;
    } else if (fullCoord.x > maxCoord.x - 1) {
        dX = P - Pl;
    } else {
        dX = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? (Pr - P) : (P - Pl);
    }

    float3 dY;
    if (fullCoord.y < 1) {
        dY = P - Pd;
    } else if (fullCoord.y > maxCoord.y - 1) {
        dY = Pu - P;
    } else {
        dY = abs(Pd.z - P.z) < abs(P.z - Pu.z) ? (P - Pd) : (Pu - P);
    }

    // Rescale 1-pixel differences to O(1) before crossing so close-range surfaces (< ~1m)
    // do not underflow rawNLenSq and drop out of SSAO.
    float invPixelScale = rcp(max(-P.z * invProj11 * invFullSize.y, 1e-6));
    float3 rawN = cross(dX * invPixelScale, dY * invPixelScale);
    float rawNLenSq = dot(rawN, rawN);
    if (rawNLenSq <= 1e-8) {
        return 1.0;
    }
    float3 N = rawN * rsqrt(rawNLenSq);
    if (dot(N, P) > 0.0) {
        N = -N;
    }

    float3 viewDir = normalize(-P);
    float grazing = 1.0 - saturate(dot(N, viewDir));

    float3 up = abs(N.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(up, N));
    float3 B = cross(N, T);

    float radius = ssaoParams.x;
    float bias = ssaoParams.y * (1.0 + 1.5 * grazing);
    float intensity = ssaoParams.z;

    static const float3 kSsaoKernel[16] = {
        float3(0.031887, 0.000000, 0.177967),
        float3(-0.041972, 0.038450, 0.178344),
        float3(0.006833, -0.077855, 0.184119),
        float3(0.061390, 0.080072, 0.194641),
        float3(-0.125258, -0.022156, 0.209231),
        float3(0.133578, -0.084971, 0.227173),
        float3(-0.050656, 0.188438, 0.247708),
        float3(-0.109861, -0.211530, 0.270022),
        float3(0.271085, 0.099000, 0.293228),
        float3(-0.320154, 0.132155, 0.316346),
        float3(0.174663, -0.373244, 0.338268),
        float3(0.145512, 0.463914, 0.357714),
        float3(-0.492351, -0.285327, 0.373153),
        float3(0.645568, -0.141926, 0.382678),
        float3(-0.438424, 0.623613, 0.383772),
        float3(-0.112228, -0.866056, 0.372825),
    };

    float noiseAngle = InterleavedGradientNoise(input.position.xy) * (2.0 * PI);
    float rotSin, rotCos;
    sincos(noiseAngle, rotSin, rotCos);

    float occlusion = 0.0;
    const int SampleCount = 16;

    [unroll]
    for (int i = 0; i < SampleCount; ++i) {
        float3 k = kSsaoKernel[i];
        float3 hemiScaled = float3(k.x * rotCos - k.y * rotSin, k.x * rotSin + k.y * rotCos, k.z);
        float3 samplePos = P + (T * hemiScaled.x + B * hemiScaled.y + N * hemiScaled.z) * radius;

        float negZ = -samplePos.z;
        if (negZ <= 1e-5) {
            continue;
        }
        float invNegZ = 1.0 / negZ;
        float2 sampleUv = float2(
            samplePos.x * proj00 * invNegZ * 0.5 + 0.5,
            0.5 - samplePos.y * proj11 * invNegZ * 0.5);
        if (sampleUv.x < 0.0 || sampleUv.x > 1.0 || sampleUv.y < 0.0 || sampleUv.y > 1.0) {
            continue;
        }

        int2 sampleCoord = clamp(int2(sampleUv * screenParams.xy), int2(0, 0), maxCoord);
        float sampleDepth = LoadFullDepth(sampleCoord, maxCoord);
        if (sampleDepth >= 0.9999) {
            continue;
        }
        float occZ = LinearViewZ(sampleDepth);

        // In right-handed view space, closer surfaces have LARGER (less negative) Z.
        float deltaZ = occZ - samplePos.z;
        float distCheck = smoothstep(radius * 1.4, 0.0, abs(P.z - occZ));
        if (deltaZ > bias) {
            occlusion += distCheck;
        }
    }

    float ao = 1.0 - (occlusion / float(SampleCount));
    return saturate(pow(saturate(ao), max(intensity, 0.01)));
}

// Separable depth-aware bilateral blur preserving sharp geometric silhouettes.
float SsaoBlurPixelMain(FullscreenVertexOutput input) : SV_Target0 {
    int2 fullSize = int2(blurDir.zw);
    int2 maxCoord = fullSize - int2(1, 1);

    int2 centerCoord = clamp(int2(input.uv * blurDir.zw), int2(0, 0), maxCoord);
    float centerDepth = LoadFullDepth(centerCoord, maxCoord);
    if (centerDepth >= 0.9999) {
        return 1.0;
    }
    float centerViewZ = LinearViewZ(centerDepth);

    float invDepthScale = 1.0 / max(abs(centerViewZ) * 0.035, 0.04);

    static const float weights[5] = {0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216};
    float sum = ssaoInput.SampleLevel(linearClampSampler, input.uv, 0) * weights[0];
    float weightSum = weights[0];

    [unroll]
    for (int i = 1; i <= 4; ++i) {
        float2 uvOffset = blurDir.xy * float(i);

        float2 uvPos = saturate(input.uv + uvOffset);
        int2 cPos = clamp(int2(uvPos * blurDir.zw), int2(0, 0), maxCoord);
        float zPos = LinearViewZ(LoadFullDepth(cPos, maxCoord));
        float wPos = weights[i] * exp(-abs(zPos - centerViewZ) * invDepthScale);
        sum += ssaoInput.SampleLevel(linearClampSampler, uvPos, 0) * wPos;
        weightSum += wPos;

        float2 uvNeg = saturate(input.uv - uvOffset);
        int2 cNeg = clamp(int2(uvNeg * blurDir.zw), int2(0, 0), maxCoord);
        float zNeg = LinearViewZ(LoadFullDepth(cNeg, maxCoord));
        float wNeg = weights[i] * exp(-abs(zNeg - centerViewZ) * invDepthScale);
        sum += ssaoInput.SampleLevel(linearClampSampler, uvNeg, 0) * wNeg;
        weightSum += wNeg;
    }

    return saturate(sum / max(weightSum, 1e-5));
}
