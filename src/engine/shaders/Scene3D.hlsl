// Pure PBR 3D scene shader: CSM PCF shadows, split-sum IBL, local lights, skybox,
// depth/normal pre-passes, and wireframe debug pass (no stylized/cel branching).

#include "Scene3DCommon.hlsli"

float DistributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 0.00001);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) * 0.125;
    return NdotV / max(NdotV * (1.0 - k) + k, 0.00001);
}

float GeometrySmith(float NdotV, float NdotL, float roughness) {
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

float3 FresnelSchlick(float cosTheta, float3 F0) {
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 EvaluatePbrDirect(float3 N, float3 V, float3 L, float3 albedo, float metallic, float roughness,
    float3 F0, float3 radiance) {
    float NdotV = max(dot(N, V), 0.001);
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) {
        return 0.0;
    }
    float3 H = normalize(L + V);
    float NdotH = max(dot(N, H), 0.0);
    float HdotV = max(dot(H, V), 0.0);

    float D = DistributionGGX(NdotH, roughness);
    float G = GeometrySmith(NdotV, NdotL, roughness);
    float3 F = FresnelSchlick(HdotV, F0);

    float3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 0.0001);
    float3 kD = (1.0 - F) * (1.0 - metallic);
    float3 diffuse = kD * albedo * (1.0 / PI);
    return (diffuse + specular) * radiance * NdotL;
}

float4 ShadowVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    float4 worldPos = mul(obj.world, float4(input.position, 1.0));
    return mul(cascadeViewProj[cascadeIndex], worldPos);
}

precise float4 DepthOnlyVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);
    return ComputeInvariantClipPos(worldPos);
}

DepthNormalVertexOutput DepthNormalVertexMain(VertexInput input) {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);
    float4 viewPos = mul(view, worldPos);
    float3 worldN = normalize(mul((float3x3)obj.normalMatrix, input.normal));

    DepthNormalVertexOutput output;
    output.position = ComputeInvariantClipPos(worldPos);
    output.viewNormal = normalize(mul((float3x3)view, worldN));
    output.viewDist = max(-viewPos.z, 0.0);
    output.outlineMask = (obj.baseColorAndLit.a >= 0.5) ? 1.0 : 0.0;
    return output;
}

float4 DepthNormalPixelMain(DepthNormalVertexOutput input) : SV_Target0 {
    if (input.outlineMask < 0.5) {
        return float4(0.0, 0.0, 0.0, -1.0);
    }
    // Exact inverse view distance (1/Z) is strictly linear across every flat plane in screen
    // space, so second-derivative depth edge detection stays zero on grazing floors and roads.
    float invDist = 1.0 / max(input.viewDist, 0.05);
    return float4(normalize(input.viewNormal), invDist);
}

VertexOutput VertexMain(VertexInput input) {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);

    float3 col0 = float3(obj.world[0][0], obj.world[1][0], obj.world[2][0]);
    float3 col1 = float3(obj.world[0][1], obj.world[1][1], obj.world[2][1]);
    float3 col2 = float3(obj.world[0][2], obj.world[1][2], obj.world[2][2]);
    float3 objScale = float3(length(col0), length(col1), length(col2));

    VertexOutput output;
    output.position = ComputeInvariantClipPos(worldPos);
    output.worldPos = worldPos.xyz;
    output.worldNormal = normalize(mul((float3x3)obj.normalMatrix, input.normal));
    output.worldTangent = float4(normalize(mul((float3x3)obj.world, input.tangent.xyz)), input.tangent.w);
    output.uv = input.uv;
    output.objectIdx = idx;
    output.hatchPos = input.position * objScale;
    output.localNormal = normalize(input.normal);
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    ObjectData obj = objects[input.objectIdx];
    if (obj.baseColorAndLit.a < 0.5) {
        return EvaluateUnlit(input, obj);
    }

    SurfaceData s = EvaluateSurface(input, obj);
    if (cloudColorAndPad.w > 0.5) {
        return float4(EvaluateDebugView(s), 1.0);
    }

    // 1. Directional Global Light + Cascaded 4x MSAA EVSM4 Shadows.
    float3 direct = EvaluatePbrDirect(s.N, s.V, s.L, s.albedo, s.metallic, s.roughness, s.F0, s.directRadiance) *
        s.shadowVisibility;

    // 2. Additional Local Lights (Point & Spot, URP-style inverse-square attenuation).
    for (uint li = 0u; li < s.lightCount; ++li) {
        GpuLocalLight ll = localLights[li];
        float3 toLight = ll.positionAndRange.xyz - input.worldPos;
        float distSq = dot(toLight, toLight);
        float range = max(ll.positionAndRange.w, 0.01);
        float rangeSq = range * range;
        if (distSq >= rangeSq) {
            continue;
        }
        float d = sqrt(max(distSq, 1e-6));
        float3 lDir = toLight / d;

        float ratio2 = distSq / rangeSq;
        float smoothWindow = saturate(1.0 - ratio2 * ratio2);
        float attenuation = (smoothWindow * smoothWindow) / (distSq + 1.0);

        if (ll.dirAndType.w > 0.5) {
            float theta = dot(-lDir, normalize(ll.dirAndType.xyz));
            attenuation *= smoothstep(ll.coneParams.y, ll.coneParams.x, theta);
        }

        if (attenuation > 1e-5) {
            float3 radiance = SrgbToLinear(ll.colorAndPower.rgb) * (ll.colorAndPower.w * attenuation);
            direct += EvaluatePbrDirect(s.N, s.V, lDir, s.albedo, s.metallic, s.roughness, s.F0, radiance);
        }
    }

    // 3. Split-Sum IBL modulated by material AO and SSAO.
    float NdotV = max(dot(s.N, s.V), 0.001);
    float3 F_ibl = FresnelSchlickRoughness(NdotV, s.F0, s.roughness);
    float3 R = reflect(-s.V, s.N);
    float3 prefilteredColor = prefilteredEnvMap.SampleLevel(iblSampler, R, s.roughness * iblParams.y).rgb;
    float2 brdf = brdfLut.SampleLevel(iblSampler, float2(NdotV, s.roughness), 0).rg;
    float3 specularIbl = prefilteredColor * (F_ibl * brdf.x + brdf.y);
    float specOcclusion = saturate(pow(NdotV + s.combinedAo, exp2(-16.0 * s.roughness - 1.0)) - 1.0 + s.combinedAo);

    float3 kD_ibl = (1.0 - F_ibl) * (1.0 - s.metallic);
    float3 diffuseIbl = kD_ibl * s.albedo * s.irradiance;
    float3 ambientIbl = (diffuseIbl * s.combinedAo + specularIbl * specOcclusion) * iblParams.x;

    float3 linearColor = ambientIbl + direct + s.albedo * s.emissive;
    linearColor = ApplyAtmosphericFog(linearColor, input.worldPos, s.V, s.dist);
    return float4(linearColor, 1.0);
}

SkyboxVertexOutput SkyboxVertexMain(uint vertexId : SV_VertexID) {
    float2 ndc = float2((vertexId == 1) ? 3.0 : -1.0, (vertexId == 2) ? 3.0 : -1.0);
    SkyboxVertexOutput output;
    output.position = float4(ndc, 1.0, 1.0);
    output.ndc = ndc;
    return output;
}

float4 SkyboxPixelMain(SkyboxVertexOutput input) : SV_Target0 {
    float4 worldFar = mul(invViewProj, float4(input.ndc, 1.0, 1.0));
    float3 rayDir = (worldFar.xyz / worldFar.w) - cameraPos.xyz;
    return float4(EvaluateAtmosphere(rayDir, true), 1.0);
}

float4 WireframeVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    float4 worldPos = mul(obj.world, float4(input.position, 1.0));
    float4 clipPos = mul(viewProj, worldPos);
    clipPos.z = max(0.0, clipPos.z - 0.0015 * max(clipPos.w - clipPos.z, 0.0));
    return clipPos;
}

float4 WireframePixelMain() : SV_Target0 {
    return float4(1.4, 0.72, 0.18, 1.0);
}
