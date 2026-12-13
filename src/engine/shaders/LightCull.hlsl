// Tiled 2.5D Forward+ local light culling compute shader:
// 16x16 screen tiles, per-tile depth min/max + 32-bit 2.5D depth bitmask from the Depth Pre-pass,
// outputting a compact 256-bit (8x uint) visible-light bitmask per tile.

cbuffer LightCullConstants : register(b0, space0) {
    float4x4 view;
    float4 projParams;   // x = 1/proj00, y = 1/proj11, z = proj22, w = proj23
    uint4 screenParams;  // x = width, y = height, z = tileCountX, w = tileCountY
    uint4 lightParams;   // x = lightCount, y = tileWords, z = reserved, w = reserved
};

struct GpuLocalLight {
    float4 positionAndRange; // xyz = world position, w = range
    float4 colorAndPower;    // rgb = linear color, w = intensity
    float4 dirAndType;       // xyz = normalized spot direction, w = type (0 = Point, 1 = Spot)
    float4 coneParams;       // x = cosInner, y = cosOuter, z = shadowBaseSlice, w = shadowBias
};

#ifdef GCK_SINGLE_SAMPLE
Texture2D<float> depthTex : register(t0, space0);
#else
Texture2DMS<float> depthMsaa : register(t0, space0);
#endif
StructuredBuffer<GpuLocalLight> localLights : register(t1, space0);
RWStructuredBuffer<uint> tileLightMasks : register(u0, space0);

static const uint TILE_SIZE = 16u;
static const uint MAX_TILE_WORDS = 8u; // 256 local light bits

groupshared uint gsMinDepthUint;
groupshared uint gsMaxDepthUint;
groupshared uint gsDepthMask;
groupshared uint gsLightMasks[MAX_TILE_WORDS];

float LinearViewDist(float depth) {
    float denom = depth + projParams.z;
    return projParams.w / (abs(denom) < 1e-6 ? -1e-6 : denom);
}

[numthreads(16, 16, 1)]
void LightCullMain(uint3 groupId : SV_GroupID, uint3 dispatchThreadId : SV_DispatchThreadID,
    uint groupIndex : SV_GroupIndex) {
    if (groupIndex == 0u) {
        gsMinDepthUint = 0xFFFFFFFFu;
        gsMaxDepthUint = 0u;
        gsDepthMask = 0u;
    }
    if (groupIndex < MAX_TILE_WORDS) {
        gsLightMasks[groupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    // 1. Reduce per-tile [minDepth, maxDepth] across all MSAA samples (ignoring cleared skybox depth == 1.0).
    uint2 pixel = dispatchThreadId.xy;
    bool inBounds = (pixel.x < screenParams.x) && (pixel.y < screenParams.y);
    float localMinDepth = 1.0;
    float localMaxDepth = 0.0;

#ifdef GCK_SINGLE_SAMPLE
    float validDepth = 1.0;
    bool hasValidSample = false;
    if (inBounds) {
        float d = depthTex.Load(int3(int2(pixel), 0));
        if (d < 0.999999) {
            validDepth = d;
            localMinDepth = d;
            localMaxDepth = d;
            hasValidSample = true;
        }
    }
    if (hasValidSample) {
        InterlockedMin(gsMinDepthUint, asuint(localMinDepth));
        InterlockedMax(gsMaxDepthUint, asuint(localMaxDepth));
    }
#else
    float sampleDepths[8];
    uint validCount = 0u;
    if (inBounds) {
        uint texW = 0u, texH = 0u, sampleCount = 1u;
        depthMsaa.GetDimensions(texW, texH, sampleCount);
        uint clampedSamples = min(sampleCount, 8u);
        for (uint s = 0u; s < clampedSamples; ++s) {
            float d = depthMsaa.Load(int2(pixel), s);
            if (d < 0.999999) {
                sampleDepths[validCount++] = d;
                localMinDepth = min(localMinDepth, d);
                localMaxDepth = max(localMaxDepth, d);
            }
        }
    }
    if (validCount > 0u) {
        InterlockedMin(gsMinDepthUint, asuint(localMinDepth));
        InterlockedMax(gsMaxDepthUint, asuint(localMaxDepth));
    }
#endif
    GroupMemoryBarrierWithGroupSync();

    // 2. Build 2.5D 32-bit linear-depth occupancy mask so silhouette depth discontinuities do not leak lights.
    bool tileHasGeometry = (gsMinDepthUint <= gsMaxDepthUint);
    float tileMinZ = tileHasGeometry ? LinearViewDist(asfloat(gsMinDepthUint)) : 0.0;
    float tileMaxZ = tileHasGeometry ? LinearViewDist(asfloat(gsMaxDepthUint)) : 0.0;
    float depthSpan = max(tileMaxZ - tileMinZ, 1e-4);
    float invDepthSpan = 32.0 / depthSpan;

    if (tileHasGeometry) {
#ifdef GCK_SINGLE_SAMPLE
        if (hasValidSample) {
            float z = LinearViewDist(validDepth);
            uint bit = min(31u, (uint)(max(z - tileMinZ, 0.0) * invDepthSpan));
            InterlockedOr(gsDepthMask, 1u << bit);
        }
#else
        if (validCount > 0u) {
            uint localMask = 0u;
            for (uint s = 0u; s < validCount; ++s) {
                float z = LinearViewDist(sampleDepths[s]);
                uint bit = min(31u, (uint)(max(z - tileMinZ, 0.0) * invDepthSpan));
                localMask |= (1u << bit);
            }
            InterlockedOr(gsDepthMask, localMask);
        }
#endif
    }
    GroupMemoryBarrierWithGroupSync();

    // 3. Cull local lights in parallel (up to 256 lights = 1 light per thread) against frustum, AABB, and 2.5D mask.
    uint lightCount = lightParams.x;
    uint tileWords = min(lightParams.y, MAX_TILE_WORDS);
    if (tileHasGeometry && gsDepthMask != 0u && lightCount > 0u) {
        float invW = 1.0 / max((float)screenParams.x, 1.0);
        float invH = 1.0 / max((float)screenParams.y, 1.0);
        float px0 = (float)(groupId.x * TILE_SIZE);
        float py0 = (float)(groupId.y * TILE_SIZE);
        float px1 = min(px0 + (float)TILE_SIZE, (float)screenParams.x);
        float py1 = min(py0 + (float)TILE_SIZE, (float)screenParams.y);

        float ndcLeft = (px0 * invW) * 2.0 - 1.0;
        float ndcRight = (px1 * invW) * 2.0 - 1.0;
        float ndcTop = 1.0 - (py0 * invH) * 2.0;
        float ndcBottom = 1.0 - (py1 * invH) * 2.0;

        float vxLeft = ndcLeft * projParams.x;
        float vxRight = ndcRight * projParams.x;
        float vyBottom = ndcBottom * projParams.y;
        float vyTop = ndcTop * projParams.y;

        // Inward-pointing unit normals for the 4 frustum side planes passing through the view-space origin.
        float3 planeLeft = normalize(float3(1.0, 0.0, vxLeft));
        float3 planeRight = normalize(float3(-1.0, 0.0, -vxRight));
        float3 planeBottom = normalize(float3(0.0, 1.0, vyBottom));
        float3 planeTop = normalize(float3(0.0, -1.0, -vyTop));

        // Tight view-space AABB enclosing the tile's [tileMinZ, tileMaxZ] frustum slice.
        float minX = min(vxLeft * tileMinZ, vxLeft * tileMaxZ);
        float maxX = max(vxRight * tileMinZ, vxRight * tileMaxZ);
        float minY = min(vyBottom * tileMinZ, vyBottom * tileMaxZ);
        float maxY = max(vyTop * tileMinZ, vyTop * tileMaxZ);
        float3 aabbCenter = float3(0.5 * (minX + maxX), 0.5 * (minY + maxY), -0.5 * (tileMinZ + tileMaxZ));
        float3 aabbExtents = float3(0.5 * (maxX - minX), 0.5 * (maxY - minY), 0.5 * (tileMaxZ - tileMinZ));

        for (uint li = groupIndex; li < lightCount; li += 256u) {
            GpuLocalLight ll = localLights[li];
            float range = ll.positionAndRange.w;
            float3 cullCenterWorld = ll.positionAndRange.xyz;
            float cullRadius = range;

            // Tighter spherical-sector circumsphere for spotlights with outer half-angle < ~56.6 deg.
            if (ll.dirAndType.w > 0.5 && ll.coneParams.y > 0.55) {
                float r = range / (2.0 * ll.coneParams.y);
                cullCenterWorld = ll.positionAndRange.xyz + ll.dirAndType.xyz * r;
                cullRadius = r * 1.01;
            }

            float3 centerView = mul(view, float4(cullCenterWorld, 1.0)).xyz;
            float viewDist = -centerView.z;
            float lightMinZ = viewDist - cullRadius;
            float lightMaxZ = viewDist + cullRadius;

            bool visible = (lightMinZ <= tileMaxZ) && (lightMaxZ >= tileMinZ);
            if (visible) {
                visible = (dot(planeLeft, centerView) >= -cullRadius) &&
                          (dot(planeRight, centerView) >= -cullRadius) &&
                          (dot(planeBottom, centerView) >= -cullRadius) &&
                          (dot(planeTop, centerView) >= -cullRadius);
            }
            if (visible) {
                float3 delta = max(abs(centerView - aabbCenter) - aabbExtents, 0.0);
                visible = dot(delta, delta) <= (cullRadius * cullRadius);
            }
            if (visible) {
                uint minBit = (lightMinZ <= tileMinZ) ? 0u : min(31u, (uint)(max(lightMinZ - tileMinZ, 0.0) * invDepthSpan));
                uint maxBit = (lightMaxZ >= tileMaxZ) ? 31u : min(31u, (uint)(max(lightMaxZ - tileMinZ, 0.0) * invDepthSpan));
                maxBit = max(maxBit, minBit);
                uint lightMask = (0xFFFFFFFFu >> (31u - (maxBit - minBit))) << minBit;
                visible = (lightMask & gsDepthMask) != 0u;
            }
            if (visible) {
                InterlockedOr(gsLightMasks[li >> 5u], 1u << (li & 31u));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // 4. Write the 256-bit tile mask to global memory.
    if (groupIndex < tileWords) {
        uint tileIndex = groupId.y * screenParams.z + groupId.x;
        tileLightMasks[tileIndex * tileWords + groupIndex] = gsLightMasks[groupIndex];
    }
}
