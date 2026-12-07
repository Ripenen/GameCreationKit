cbuffer SmaaConstants : register(b0, space1) {
    float4 rtMetrics; // x = 1/w, y = 1/h, z = w, w = h
};

SamplerState LinearSampler : register(s0, space1);
SamplerState PointSampler : register(s1, space1);

Texture2D<float4> tex0 : register(t0, space0);
Texture2D<float4> tex1 : register(t1, space0);
Texture2D<float4> tex2 : register(t2, space0);

#define SMAA_RT_METRICS rtMetrics
#define SMAA_PRESET_HIGH 1
#define SMAA_CUSTOM_SL 1
#define SMAATexture2D(tex) Texture2D<float4> tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)
#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)
#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)
#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)
#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
#define SMAATexture2DMS2(tex) Texture2DMS<float4, 2> tex
#define SMAALoad(tex, pos, sample) tex.Load(pos, sample)
#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)

#include "SMAA.hlsl"

void FullscreenTriangle(uint vertexId, out float4 position, out float2 texcoord) {
    float2 ndc = float2((vertexId == 1) ? 3.0 : -1.0, (vertexId == 2) ? 3.0 : -1.0);
    position = float4(ndc, 0.0, 1.0);
    texcoord = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

struct SmaaEdgeVsOut {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float4 offset[3] : TEXCOORD1;
};

SmaaEdgeVsOut SmaaEdgeVertexMain(uint vertexId : SV_VertexID) {
    SmaaEdgeVsOut output;
    FullscreenTriangle(vertexId, output.position, output.texcoord);
    SMAAEdgeDetectionVS(output.texcoord, output.offset);
    return output;
}

float4 SmaaEdgePixelMain(SmaaEdgeVsOut input) : SV_Target0 {
    return float4(SMAAColorEdgeDetectionPS(input.texcoord, input.offset, tex0), 0.0, 0.0);
}

struct SmaaBlendWeightVsOut {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float2 pixcoord : TEXCOORD1;
    float4 offset[3] : TEXCOORD2;
};

SmaaBlendWeightVsOut SmaaBlendWeightVertexMain(uint vertexId : SV_VertexID) {
    SmaaBlendWeightVsOut output;
    FullscreenTriangle(vertexId, output.position, output.texcoord);
    SMAABlendingWeightCalculationVS(output.texcoord, output.pixcoord, output.offset);
    return output;
}

float4 SmaaBlendWeightPixelMain(SmaaBlendWeightVsOut input) : SV_Target0 {
    return SMAABlendingWeightCalculationPS(input.texcoord, input.pixcoord, input.offset,
        tex0, tex1, tex2, float4(0.0, 0.0, 0.0, 0.0));
}

struct SmaaNeighborhoodVsOut {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float4 offset : TEXCOORD1;
};

SmaaNeighborhoodVsOut SmaaNeighborhoodVertexMain(uint vertexId : SV_VertexID) {
    SmaaNeighborhoodVsOut output;
    FullscreenTriangle(vertexId, output.position, output.texcoord);
    SMAANeighborhoodBlendingVS(output.texcoord, output.offset);
    return output;
}

float4 SmaaNeighborhoodPixelMain(SmaaNeighborhoodVsOut input) : SV_Target0 {
    return float4(SMAANeighborhoodBlendingPS(input.texcoord, input.offset, tex0, tex1).rgb, 1.0);
}
