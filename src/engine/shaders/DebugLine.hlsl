// Debug-only 3D wireframe / overlay line shader (compiled only in Debug builds).

cbuffer DebugLineConstants : register(b0, space0) {
    float4x4 viewProj;
    float depthBias;
    float3 pad0;
};

struct VertexInput {
    float3 position : POSITION;
    float4 color : COLOR;
};

struct VertexOutput {
    float4 position : SV_Position;
    float4 color : COLOR;
};

VertexOutput VertexMain(VertexInput input) {
    VertexOutput output;
    float4 clipPos = mul(viewProj, float4(input.position, 1.0));
    if (depthBias > 0.0) {
        clipPos.z = max(0.0, clipPos.z - depthBias * max(clipPos.w - clipPos.z, 0.0));
    }
    output.position = clipPos;
    output.color = input.color;
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    return input.color;
}
