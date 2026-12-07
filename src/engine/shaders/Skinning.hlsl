// GPU linear-blend skinning compute shader: reads bind-pose Vertex3D + SkinVertexWeights +
// frame bone matrix palette and writes skinned Vertex3D directly into the frame vertex buffer.

struct GpuVertex3D {
    float px, py, pz;
    float nx, ny, nz;
    float tx, ty, tz, tw;
    float u, v;
};

struct GpuSkinWeights {
    uint joints01;
    uint joints23;
    uint weights;
};

StructuredBuffer<GpuVertex3D> srcVertices : register(t0, space0);
StructuredBuffer<GpuSkinWeights> srcWeights : register(t1, space0);
StructuredBuffer<float4x4> boneMatrices : register(t2, space0);
RWStructuredBuffer<GpuVertex3D> dstVertices : register(u0, space0);

cbuffer SkinDispatchConstants : register(b0, space1) {
    uint srcVertexOffset;
    uint srcWeightOffset;
    uint dstVertexOffset;
    uint vertexCount;
    uint boneOffset;
    uint boneCount;
};

float3 FallbackPerpendicular(float3 n) {
    float3 axis = (abs(n.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 p = cross(axis, n);
    float lenSq = dot(p, p);
    return (lenSq > 1e-12) ? (p * rsqrt(lenSq)) : float3(1.0, 0.0, 0.0);
}

[numthreads(64, 1, 1)]
void SkinningMain(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= vertexCount) {
        return;
    }

    GpuVertex3D v = srcVertices[srcVertexOffset + tid.x];
    GpuSkinWeights sw = srcWeights[srcWeightOffset + tid.x];

    uint maxBone = boneCount - 1u;
    uint j0 = min(sw.joints01 & 0xFFFFu, maxBone);
    uint j1 = min((sw.joints01 >> 16u) & 0xFFFFu, maxBone);
    uint j2 = min(sw.joints23 & 0xFFFFu, maxBone);
    uint j3 = min((sw.joints23 >> 16u) & 0xFFFFu, maxBone);

    float w0 = float(sw.weights & 0xFFu);
    float w1 = float((sw.weights >> 8u) & 0xFFu);
    float w2 = float((sw.weights >> 16u) & 0xFFu);
    float w3 = float((sw.weights >> 24u) & 0xFFu);
    float wSum = w0 + w1 + w2 + w3;
    if (wSum <= 1e-6) {
        w0 = 1.0;
        w1 = 0.0;
        w2 = 0.0;
        w3 = 0.0;
    } else {
        float invSum = rcp(wSum);
        w0 *= invSum;
        w1 *= invSum;
        w2 *= invSum;
        w3 *= invSum;
    }

    float4x4 skinM = w0 * boneMatrices[boneOffset + j0];
    if (w1 > 0.0) skinM += w1 * boneMatrices[boneOffset + j1];
    if (w2 > 0.0) skinM += w2 * boneMatrices[boneOffset + j2];
    if (w3 > 0.0) skinM += w3 * boneMatrices[boneOffset + j3];

    float3 pos = mul(skinM, float4(v.px, v.py, v.pz, 1.0)).xyz;

    // Signed adjugate columns transform normals accurately under non-uniform or mirrored bone scale.
    float3 c0 = float3(skinM[0][0], skinM[1][0], skinM[2][0]);
    float3 c1 = float3(skinM[0][1], skinM[1][1], skinM[2][1]);
    float3 c2 = float3(skinM[0][2], skinM[1][2], skinM[2][2]);
    float3 a0 = cross(c1, c2);
    float3 a1 = cross(c2, c0);
    float3 a2 = cross(c0, c1);
    float detSign = (dot(c0, a0) < 0.0) ? -1.0 : 1.0;

    float3 inN = float3(v.nx, v.ny, v.nz);
    float3 rawN = (a0 * inN.x + a1 * inN.y + a2 * inN.z) * detSign;
    float nLenSq = dot(rawN, rawN);
    float3 outN = (nLenSq > 1e-12) ? (rawN * rsqrt(nLenSq)) : inN;

    float3 inT = float3(v.tx, v.ty, v.tz);
    float3 rawT = c0 * inT.x + c1 * inT.y + c2 * inT.z;
    float3 orthoT = rawT - outN * dot(outN, rawT);
    float tLenSq = dot(orthoT, orthoT);
    float3 outT = (tLenSq > 1e-12) ? (orthoT * rsqrt(tLenSq)) : FallbackPerpendicular(outN);

    GpuVertex3D outV;
    outV.px = pos.x;
    outV.py = pos.y;
    outV.pz = pos.z;
    outV.nx = outN.x;
    outV.ny = outN.y;
    outV.nz = outN.z;
    outV.tx = outT.x;
    outV.ty = outT.y;
    outV.tz = outT.z;
    outV.tw = v.tw * detSign;
    outV.u = v.u;
    outV.v = v.v;
    dstVertices[dstVertexOffset + tid.x] = outV;
}
