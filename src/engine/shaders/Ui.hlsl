struct UiRectInstance {
    float4 rectPx;      // x, y (top-left px), w, h (px)
    float4 fillColor;   // rgba
    float4 borderColor; // rgba
    float4 style;       // x = cornerRadiusPx / chamferPx / chevron thicknessPx, y = borderWidthPx, z = rotationRad (or dotStrength for mode 2), w = shapeMode (0 = rect, 1 = chevron, 2 = chamfer rect)
};

StructuredBuffer<UiRectInstance> rects : register(t0, space0);

cbuffer UiConstants : register(b0, space1) {
    float2 invViewportSize;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 localPx : TEXCOORD0;
    float2 halfSizePx : TEXCOORD1;
    float4 fillColor : TEXCOORD2;
    float4 borderColor : TEXCOORD3;
    float4 style : TEXCOORD4;
};

static const float2 kCorners[6] = {
    float2(0.0, 0.0),
    float2(1.0, 0.0),
    float2(0.0, 1.0),
    float2(0.0, 1.0),
    float2(1.0, 0.0),
    float2(1.0, 1.0),
};

VertexOutput VertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    UiRectInstance r = rects[instanceId];
    float2 corner = kCorners[vertexId];
    float2 sizePx = max(r.rectPx.zw, 0.0);
    float2 halfSizePx = sizePx * 0.5;
    float2 centerPx = r.rectPx.xy + halfSizePx;
    float2 localPx = (corner - 0.5) * sizePx;

    float2 posPx;
    if (r.style.w < 1.5 && abs(r.style.z) > 1e-5) {
        float s, c;
        sincos(r.style.z, s, c);
        float2 rotatedPx = float2(localPx.x * c - localPx.y * s, localPx.x * s + localPx.y * c);
        posPx = centerPx + rotatedPx;
    } else {
        posPx = r.rectPx.xy + corner * sizePx;
    }

    VertexOutput output;
    output.position = float4(2.0 * posPx.x * invViewportSize.x - 1.0, 1.0 - 2.0 * posPx.y * invViewportSize.y, 0.0, 1.0);
    output.halfSizePx = halfSizePx;
    output.localPx = localPx;
    output.fillColor = r.fillColor;
    output.borderColor = r.borderColor;
    output.style = r.style;
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    float borderWidth = max(input.style.y, 0.0);
    float dist = 0.0;

    if (input.style.w > 1.5) {
        // Octagonal 45-degree chamfered rectangle ("рублено скруглённая" подложка).
        float c = clamp(input.style.x, 0.0, min(input.halfSizePx.x, input.halfSizePx.y));
        float2 p = abs(input.localPx);
        float dBox = max(p.x - input.halfSizePx.x, p.y - input.halfSizePx.y);
        float dCut = ((p.x + p.y) - (input.halfSizePx.x + input.halfSizePx.y - c)) * 0.70710678;
        dist = max(dBox, dCut);
    } else if (input.style.w > 0.5) {
        // Directional chevron pointing along +X in local space.
        float thickness = clamp(input.style.x, 1.0, min(input.halfSizePx.x, input.halfSizePx.y) * 0.35);
        float pad = thickness * 1.25 + 1.5;
        float2 A = float2(min(-1.0, -input.halfSizePx.x + pad), max(1.0, input.halfSizePx.y - pad));
        float2 B = float2(max(1.0, input.halfSizePx.x - pad), 0.0);
        float2 q = float2(input.localPx.x, abs(input.localPx.y));
        float2 pa = q - A;
        float2 ba = B - A;
        float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-4), 0.0, 1.0);
        float r = thickness * lerp(0.65, 1.20, h);
        dist = length(pa - ba * h) - r;
    } else {
        float radius = clamp(input.style.x, 0.0, min(input.halfSizePx.x, input.halfSizePx.y));
        float2 q = abs(input.localPx) - input.halfSizePx + radius;
        dist = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
    }

    float outerAlpha = 1.0 - smoothstep(-0.75, 0.75, dist);
    clip(outerAlpha - 0.002);

    float4 color = input.fillColor;
    if (input.style.w > 1.5 && input.style.z > 0.001) {
        // Stylized staggered halftone micro-dot pattern inside chamfered plates.
        const float pitch = 4.5;
        float2 gridPos = input.localPx + input.halfSizePx;
        float row = floor(gridPos.y / pitch);
        float2 cell = float2(
            frac((gridPos.x + 0.5 * pitch * fmod(abs(row), 2.0)) / pitch) - 0.5,
            frac(gridPos.y / pitch) - 0.5) * pitch;
        float dotDist = length(cell) - 0.95;
        float dotMask = 1.0 - smoothstep(-0.45, 0.45, dotDist);
        float3 dotTint = color.rgb * 0.48 + float3(0.015, 0.015, 0.02);
        color.rgb = lerp(color.rgb, dotTint, dotMask * saturate(input.style.z));
    }
    if (borderWidth > 0.0) {
        float borderMask = smoothstep(-borderWidth - 0.75, -borderWidth + 0.75, dist);
        color = lerp(color, input.borderColor, borderMask);
    }

    color.a *= outerAlpha;
    clip(color.a - 0.002);
    return color;
}
