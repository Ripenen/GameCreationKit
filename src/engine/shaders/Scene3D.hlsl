// Pure PBR 3D scene shader: CSM PCF shadows, split-sum IBL, local lights, skybox,
// depth pre-pass, and wireframe debug pass.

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
    float3 H = SafeNormalize(L + V, N);
    float NdotH = max(dot(N, H), 0.0);
    float HdotV = max(dot(H, V), 0.0);

    float D = DistributionGGX(NdotH, roughness);
    float G = GeometrySmith(NdotV, NdotL, roughness);
    float3 F = FresnelSchlickRoughness(HdotV, F0, roughness);

    float3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 0.0001);
    float3 kD = (1.0 - F) * (1.0 - metallic);
    float3 diffuse = kD * albedo * (1.0 / PI);
    return (diffuse + specular) * radiance * NdotL;
}

float3 EvaluateLocalLight(uint li, SurfaceData s, float3 worldPos, float receiveShadow) {
    GpuLocalLight ll = localLights[li];
    float3 toLight = ll.positionAndRange.xyz - worldPos;
    float distSq = dot(toLight, toLight);
    float range = max(ll.positionAndRange.w, 0.01);
    float rangeSq = range * range;
    if (distSq >= rangeSq) {
        return 0.0;
    }
    float d = sqrt(max(distSq, 1e-6));
    float3 lDir = toLight / d;

    float attenuation = ComputeLocalLightWindowedAttenuation(distSq, range);

    if (ll.dirAndType.w > 0.5) {
        float theta = dot(-lDir, SafeNormalize(ll.dirAndType.xyz, float3(0.0, -1.0, 0.0)));
        attenuation *= smoothstep(ll.coneParams.y, ll.coneParams.x, theta);
    }

    if (attenuation > 1e-5 && ll.coneParams.z >= 0.0 && receiveShadow >= 0.5) {
        attenuation *= SampleLocalLightShadow(ll, worldPos, s.Ngeom, lDir, d);
    }

    if (attenuation > 1e-5) {
        float3 radiance = ll.colorAndPower.rgb * (ll.colorAndPower.w * attenuation);
        return EvaluatePbrDirect(s.N, s.V, lDir, s.albedo, s.metallic, s.roughness, s.F0, radiance);
    }
    return 0.0;
}

float4 ShadowVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    float4 worldPos = mul(obj.world, float4(input.position, 1.0));
    return mul(cascadeViewProj[cascadeIndex], worldPos);
}

float4 LocalShadowVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    float4 worldPos = mul(obj.world, float4(input.position, 1.0));
    return mul(localShadowViewProj[cascadeIndex], worldPos);
}

precise float4 DepthOnlyVertexMain(VertexInput input) : SV_Position {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);
    return ComputeInvariantClipPos(worldPos);
}

VertexOutput VertexMain(VertexInput input) {
    uint idx = instanceIndices[baseInstance + input.instanceId];
    ObjectData obj = objects[idx];
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);

    VertexOutput output;
    output.position = ComputeInvariantClipPos(worldPos);
    output.worldPos = worldPos.xyz;
    output.worldNormal = SafeNormalize(mul((float3x3)obj.normalMatrix, input.normal), float3(0.0, 1.0, 0.0));
    output.worldTangent = float4(SafeNormalize(mul((float3x3)obj.world, input.tangent.xyz), float3(1.0, 0.0, 0.0)),
        input.tangent.w);
    output.uv = input.uv;
    output.objectIdx = idx;
    return output;
}

float4 PixelMain(VertexOutput input) : SV_Target0 {
    ObjectData obj = objects[input.objectIdx];
    if (obj.baseColorAndLit.a < 0.5) {
#if defined(GCK_DEBUG_VIEW) && GCK_DEBUG_VIEW
        uint unlitDebugMode = (uint)round(cloudColorAndPad.w);
        if (unlitDebugMode > 0u && unlitDebugMode != 7u) {
            SurfaceData sUnlit = EvaluateSurface(input, obj);
            return float4(EvaluateDebugView(unlitDebugMode, sUnlit, input.worldPos, obj), 1.0);
        }
#endif
        return EvaluateUnlit(input, obj);
    }

    SurfaceData s = EvaluateSurface(input, obj);
#if defined(GCK_DEBUG_VIEW) && GCK_DEBUG_VIEW
    uint debugMode = (uint)round(cloudColorAndPad.w);
    if (debugMode > 0u && debugMode != 7u) {
        return float4(EvaluateDebugView(debugMode, s, input.worldPos, obj), 1.0);
    }
    if (debugMode == 7u) {
        // Lighting-only clay view: full direct + local lights + shadows + IBL on neutral diffuse surface.
        s.albedo = float3(0.5, 0.5, 0.5);
        s.metallic = 0.0;
        s.F0 = float3(0.04, 0.04, 0.04);
        s.emissive = 0.0;
    }
#endif

    // 1. Directional Global Light + Cascaded 4x MSAA EVSM4 Shadows.
    float3 direct = EvaluatePbrDirect(s.N, s.V, s.L, s.albedo, s.metallic, s.roughness, s.F0, s.directRadiance) *
        s.shadowVisibility;

    // 2. Additional Local Lights (Tiled 2.5D Forward+ bitmask for opaque world, direct loop for viewmodel/translucent).
    float opacity = saturate(obj.materialExtra.w);
    if (s.lightCount > 0u) {
        uint tileCountX = (uint)round(forwardPlusParams.x);
        if (tileCountX > 0u && opacity >= 0.995) {
            uint tileCountY = max((uint)round(forwardPlusParams.y), 1u);
            uint2 pixelCoord = (uint2)max(input.position.xy, 0.0);
            uint tileX = min(pixelCoord.x >> 4u, tileCountX - 1u);
            uint tileY = min(pixelCoord.y >> 4u, tileCountY - 1u);
            uint tileBase = (tileY * tileCountX + tileX) * LIGHT_CULL_TILE_WORDS;
            uint wordCount = min((s.lightCount + 31u) >> 5u, LIGHT_CULL_TILE_WORDS);
            for (uint w = 0u; w < wordCount; ++w) {
                uint mask = tileLightMasks[tileBase + w];
                while (mask != 0u) {
                    uint bit = firstbitlow(mask);
                    mask &= mask - 1u;
                    uint li = (w << 5u) | bit;
                    direct += EvaluateLocalLight(li, s, input.worldPos, obj.shadowParams.x);
                }
            }
        } else {
            uint directLimit = (opacity < 0.995) ? min(s.lightCount, 16u) : s.lightCount;
            for (uint li = 0u; li < directLimit; ++li) {
                direct += EvaluateLocalLight(li, s, input.worldPos, obj.shadowParams.x);
            }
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
    float outAlpha = 1.0;
    if (opacity < 0.995) {
        float fresnelEdge = pow(saturate(1.0 - NdotV), 3.0);
        outAlpha = saturate(opacity + fresnelEdge * 0.48);
    }
    return float4(linearColor, outAlpha);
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
    precise float4 worldPos = ComputeInvariantWorldPos(obj.world, input.position);
    float4 clipPos = ComputeInvariantClipPos(worldPos);
    clipPos.z = max(0.0, clipPos.z - 0.0015 * max(clipPos.w - clipPos.z, 0.0));
    return clipPos;
}

float4 WireframePixelMain() : SV_Target0 {
    return float4(1.4, 0.72, 0.18, 1.0);
}

float4 OverdrawPixelMain() : SV_Target0 {
    // Additive heat unit per rendered fragment (1x dark red -> 4x orange -> 10x+ bright yellow-white).
    return float4(0.14, 0.045, 0.015, 1.0);
}
