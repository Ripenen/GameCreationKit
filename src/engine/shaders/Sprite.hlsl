Texture2D<float4> spriteTexture : register(t0, space0);
SamplerState spriteSampler : register(s0, space1);

struct VertexInput {
    float2 uv : TEXCOORD0;
    float2 center : INSTANCE0;
    float2 axisX : INSTANCE1;
    float2 axisY : INSTANCE2;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VertexOutput VertexMain(VertexInput input) {
    VertexOutput output;
    output.uv = input.uv;
    float2 corner = input.uv * 2.0 - 1.0;
    output.position = float4(input.center + input.axisX * corner.x + input.axisY * corner.y, 0.0, 1.0);
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    return spriteTexture.Sample(spriteSampler, input.uv);
}

float4 WireframePixelMain(VertexOutput input) : SV_Target0 {
    return float4(0.15, 1.0, 0.45, 1.0);
}
