Texture2D<float> fontAtlas : register(t0, space0);
SamplerState fontSampler : register(s0, space1);

struct VertexInput {
    float2 position : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

VertexOutput VertexMain(VertexInput input) {
    VertexOutput output;
    output.position = float4(input.position, 0.0, 1.0);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    float coverage = fontAtlas.Sample(fontSampler, input.uv);
    // Compensate for alpha-blending linear glyph coverage into an sRGB (gamma ~2.2) swapchain.
    // Light text on dark UI panels needs lifted mid-coverage so anti-aliased edges stay smooth;
    // dark text on bright backgrounds uses a slightly steeper curve to avoid bloated strokes.
    float luma = dot(input.color.rgb, float3(0.2126, 0.7152, 0.0722));
    float gamma = lerp(1.35, 0.65, saturate(luma));
    float aa = pow(saturate(coverage), gamma);
    return float4(input.color.rgb, input.color.a * aa);
}

float4 WireframePixelMain(VertexOutput input) : SV_Target0 {
    return float4(0.25, 0.85, 1.0, 1.0);
}
