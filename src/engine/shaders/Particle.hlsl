static const uint INVALID_TEXTURE_SLOT = 0xFFFFFFFFu;

cbuffer ParticleConstants : register(b0, space0) {
    float4x4 viewProj;
    float4 cameraRightAndNear;   // xyz = camera right, w = nearPlane
    float4 cameraUpAndFar;       // xyz = camera up, w = farPlane
    float4 cameraPosAndFogStart; // xyz = camera world pos, w = fogStart
    float4 fogColorAndDensity;   // rgb = linear fog horizon color, w = fogDensity
    float4 fogRangeAndOpacity;   // x = fogEnd, y = fogMaxOpacity, z = fogHeightBase, w = fogHeightFalloff
    float4 fogHeightAndScatter;  // x = fogHeightDensity, y = fogSunScatter, z = fogColorWeight, w = 0
};

struct ParticleData {
    float4 posAndSize;      // xyz = worldPos, w = size
    float4 velAndRotation;  // xyz = worldVelocity, w = rotation
    float4 color;           // rgb = linear HDR color, a = opacity
    float4 visualParams;    // x = velocityStretch, y = softness, z = flipbookProgress, w = shape
    uint4 textureGrid;      // x = textureSlot, y = cols, z = rows, w = blendMode
};

StructuredBuffer<ParticleData> particles : register(t0, space0);
Texture2D<float4> materialTextures[256] : register(t0, space2);

cbuffer ParticleDrawConstants : register(b0, space1) {
    uint baseParticle;
};

SamplerState particleSampler : register(s0, space1);

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float2 localUv : TEXCOORD1;
    float4 color : TEXCOORD2;
    float4 visualParams : TEXCOORD3;
    float3 worldPos : TEXCOORD4;
    nointerpolation uint textureSlot : TEXCOORD5;
    nointerpolation uint blendMode : TEXCOORD6;
};

static const float2 kQuadCorners[6] = {
    float2(-0.5, -0.5),
    float2( 0.5, -0.5),
    float2(-0.5,  0.5),
    float2(-0.5,  0.5),
    float2( 0.5, -0.5),
    float2( 0.5,  0.5),
};

static const float2 kQuadUvs[6] = {
    float2(0.0, 1.0),
    float2(1.0, 1.0),
    float2(0.0, 0.0),
    float2(0.0, 0.0),
    float2(1.0, 1.0),
    float2(1.0, 0.0),
};

VertexOutput VertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    ParticleData p = particles[baseParticle + instanceId];
    float2 corner = kQuadCorners[vertexId];
    float2 uv = kQuadUvs[vertexId];

    float3 worldCenter = p.posAndSize.xyz;
    float size = p.posAndSize.w;
    float stretch = p.visualParams.x;

    float3 axisX = cameraRightAndNear.xyz;
    float3 axisY = cameraUpAndFar.xyz;
    float scaleX = size;
    float scaleY = size;

    float speedSq = dot(p.velAndRotation.xyz, p.velAndRotation.xyz);
    if (stretch > 0.0 && speedSq > 1e-6) {
        float speed = sqrt(speedSq);
        float3 dir = p.velAndRotation.xyz / speed;
        float3 toCam = normalize(cameraPosAndFogStart.xyz - worldCenter);
        float3 side = cross(toCam, dir);
        float sideLenSq = dot(side, side);
        axisY = dir;
        axisX = (sideLenSq > 1e-6) ? (side / sqrt(sideLenSq)) : cameraRightAndNear.xyz;
        scaleY = size * (1.0 + speed * stretch);
    } else if (abs(p.velAndRotation.w) > 1e-5) {
        float s, c;
        sincos(p.velAndRotation.w, s, c);
        float2 rotated = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
        corner = rotated;
    }

    float3 worldPos = worldCenter + axisX * (corner.x * scaleX) + axisY * (corner.y * scaleY);

    uint cols = max(p.textureGrid.y, 1u);
    uint rows = max(p.textureGrid.z, 1u);
    if (p.textureGrid.x == INVALID_TEXTURE_SLOT) {
        // Untextured procedural shapes (e.g. CloudPuff): corner is screen-aligned rotated [-0.5, 0.5],
        // so corner.y + 0.5 gives upright camera-space vertical shading while localUv spins with the quad.
        uv = corner + 0.5;
    } else if (cols > 1u || rows > 1u) {
        uint totalFrames = cols * rows;
        uint frame = min((uint)floor(saturate(p.visualParams.z) * (float)totalFrames), totalFrames - 1u);
        uint col = frame % cols;
        uint row = frame / cols;
        uv = (uv + float2((float)col, (float)row)) / float2((float)cols, (float)rows);
    }

    VertexOutput output;
    output.position = mul(viewProj, float4(worldPos, 1.0));
    output.uv = uv;
    output.localUv = kQuadCorners[vertexId] * 2.0;
    output.color = p.color;
    output.visualParams = p.visualParams;
    output.worldPos = worldPos;
    output.textureSlot = p.textureGrid.x;
    output.blendMode = p.textureGrid.w;
    return output;
}

float LobeMask(float2 uv, float2 center, float radius, float softness) {
    float dist = length(uv - center) / max(radius, 0.001);
    return 1.0 - smoothstep(1.0 - softness, 1.0, dist);
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    float4 color = input.color;

    if (input.textureSlot != INVALID_TEXTURE_SLOT) {
        float4 tex = materialTextures[NonUniformResourceIndex(input.textureSlot)].Sample(particleSampler, input.uv);
        color *= tex;
    } else {
        float shape = input.visualParams.w;
        if (shape >= 2.5) {
            // Stylized multi-lobe Borderlands dust/smoke cloud puff (ported from StylizedDustPuff.shader).
            // localUv is quad-local [-1, 1] (rotates cleanly with the billboard without corner clipping);
            // input.uv.y is screen-upright [0, 1] so sunlit top / shaded bottom stays upright while spinning.
            float2 lobeUv = input.localUv * 0.5 + 0.5;
            float edgeSoft = clamp(input.visualParams.y * 0.16, 0.08, 0.42);
            float m0 = LobeMask(lobeUv, float2(0.50, 0.52), 0.38, edgeSoft);
            float m1 = LobeMask(lobeUv, float2(0.36, 0.44), 0.28, edgeSoft);
            float m2 = LobeMask(lobeUv, float2(0.64, 0.45), 0.28, edgeSoft);
            float m3 = LobeMask(lobeUv, float2(0.50, 0.65), 0.25, edgeSoft);
            float rawMask = max(max(m0, m1), max(m2, m3));

            float outerFade = 1.0 - smoothstep(0.41, 0.495, length(lobeUv - float2(0.5, 0.5)));
            float fadeIn = smoothstep(0.0, 0.12, input.visualParams.z);
            float mask = saturate(rawMask * outerFade) * fadeIn;

            float vertical = saturate(input.uv.y);
            float smoothShade = saturate((vertical - 0.22) / 0.56);
            float steppedShade = smoothstep(0.36, 0.54, vertical);
            float shade = lerp(smoothShade, steppedShade, 0.55);
            float3 shadowRgb = color.rgb * float3(0.66, 0.57, 0.52);
            color.rgb = lerp(shadowRgb, color.rgb, shade);
            color.a *= mask;
        } else {
            float r2 = dot(input.localUv, input.localUv);
            float r = sqrt(r2);
            float softness = max(input.visualParams.y, 0.25);

            float mask = 0.0;
            if (shape < 0.5) {
                mask = pow(saturate(1.0 - r), softness);
            } else if (shape < 1.5) {
                mask = saturate(exp(-r2 * 6.0) + 0.55 * pow(saturate(1.0 - r), 1.8));
            } else {
                float ringDist = (r - 0.72) / 0.14;
                mask = exp(-ringDist * ringDist) * smoothstep(1.0, 0.86, r);
            }
            color.a *= mask;
        }
    }

    clip(color.a - 0.002);

    float fogMaxOpacity = saturate(fogRangeAndOpacity.y);
    float fogDensity = fogColorAndDensity.w;
    if (fogMaxOpacity > 0.0001 && (fogDensity > 0.0 || fogRangeAndOpacity.x > cameraPosAndFogStart.w || fogHeightAndScatter.x > 0.0)) {
        float dist = length(input.worldPos - cameraPosAndFogStart.xyz);
        float d = max(dist - cameraPosAndFogStart.w, 0.0);
        float expFactor = (fogDensity > 0.0) ? (1.0 - exp(-(d * fogDensity) * (d * fogDensity))) : 0.0;
        float distFactor = expFactor;
        if (fogRangeAndOpacity.x > cameraPosAndFogStart.w) {
            float rangeT = saturate(d / (fogRangeAndOpacity.x - cameraPosAndFogStart.w));
            float rangeFactor = rangeT * rangeT * (3.0 - 2.0 * rangeT);
            distFactor = 1.0 - (1.0 - expFactor) * (1.0 - rangeFactor);
        }
        float groundFog = 0.0;
        float heightFalloff = fogRangeAndOpacity.w;
        float heightDensity = fogHeightAndScatter.x;
        if (heightDensity > 0.0 && heightFalloff > 0.0) {
            float h0 = max(cameraPosAndFogStart.y - fogRangeAndOpacity.z, 0.0);
            float h1 = max(input.worldPos.y - fogRangeAndOpacity.z, 0.0);
            float dh = h1 - h0;
            float heightInt = (abs(dh) < 0.01)
                ? exp(-heightFalloff * 0.5 * (h0 + h1))
                : ((exp(-heightFalloff * h0) - exp(-heightFalloff * h1)) / (heightFalloff * dh));
            float effectiveDist = max(dist - cameraPosAndFogStart.w * 0.45, 0.0);
            groundFog = 1.0 - exp(-effectiveDist * heightDensity * max(heightInt, 0.0));
        }
        float fogFactor = saturate(1.0 - (1.0 - distFactor) * (1.0 - groundFog)) * fogMaxOpacity;
        if (input.blendMode == 0u) {
            color.rgb = lerp(color.rgb, fogColorAndDensity.rgb, fogFactor);
        } else {
            color.rgb *= (1.0 - fogFactor);
        }
    }

    return color;
}
