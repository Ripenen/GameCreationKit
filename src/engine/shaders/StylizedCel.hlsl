// Dedicated Borderlands-style comic cel-shading and object-locked triplanar cross-hatching
// pixel shader. Kept completely separate from pure PBR Scene3D.hlsl to avoid ubershader VGPR
// pressure and duplicate IBL texture fetches.

#include "Scene3DCommon.hlsli"

float EvaluateDiagonalStroke(float coord) {
    float fw = fwidth(coord);
    float nyquist = 1.0 - smoothstep(0.22, 0.52, fw);
    float aa = max(fw * 1.15, 0.04);
    float d = abs(frac(coord) - 0.5);
    return (1.0 - smoothstep(0.11 - aa, 0.11 + aa, d)) * nyquist;
}

float2 EvaluatePlanarHatch(float2 uv, float scale) {
    float wobble = 0.06 * sin(uv.x * scale * 1.7 + uv.y * scale * 0.9);
    float s1 = EvaluateDiagonalStroke((uv.x + uv.y) * scale + wobble);
    float s2 = EvaluateDiagonalStroke((uv.x - uv.y) * scale - wobble);
    return float2(s1, s2);
}

float EvaluateCrossHatching(float3 hatchPos, float3 localNormal, float shadowMask, float deepShadowMask, float dist) {
    if (celSpecRimHatch.w <= 0.001 || (shadowMask <= 0.01 && deepShadowMask <= 0.01)) {
        return 1.0;
    }

    float3 w = pow(abs(normalize(localNormal)), 4.0);
    w /= max(w.x + w.y + w.z, 1e-4);

    float scale = max(celRimColorAndHatchScale.w, 0.5);
    float2 hx = EvaluatePlanarHatch(hatchPos.yz, scale);
    float2 hy = EvaluatePlanarHatch(hatchPos.xz, scale);
    float2 hz = EvaluatePlanarHatch(hatchPos.xy, scale);
    float2 strokes = hx * w.x + hy * w.y + hz * w.z;

    float distFade = 1.0 - smoothstep(35.0, 75.0, dist);
    float hatch = saturate(strokes.x * shadowMask * 0.78 + strokes.y * deepShadowMask * 0.68) * distFade;
    return 1.0 - hatch * saturate(celSpecRimHatch.w);
}

float EvaluateTerrainInkMask(SurfaceData s, float3 worldPos, float rawNdotL) {
    // Tangent-space normal deflection traces wind-blown sand ripples and rocky fissures
    // in pure world space (camera-independent, zero crawling/pop-in band while driving).
    float normalDev = length(s.N - s.Ngeom);
    float leeSide = saturate(0.25 + (dot(s.Ngeom, s.L) - dot(s.N, s.L)) * 5.0);
    float rippleInk = smoothstep(0.055, 0.145, normalDev) * leeSide;
    float rockInk = smoothstep(0.08, 0.19, normalDev) * s.slopeMask;
    float rawInk = max(rippleInk, rockInk);
    if (rawInk <= 0.001) {
        return 0.0;
    }

    // Keep flat sunlit sand calm and sparse; emphasize curved/shaded dune flanks and rock slopes.
    float slopeAccent = saturate(s.slopeMask * 0.85 + (1.0 - rawNdotL) * 0.65);
    float penCoarse = SimplexNoise2D(worldPos.xz * 0.24 + float2(3.1, -1.7)) * 0.5 + 0.5;
    float penFine = SimplexNoise2D(worldPos.xz * 0.95 + float2(-2.4, 5.2)) * 0.5 + 0.5;
    float penNoise = penCoarse * 0.60 + penFine * 0.40;
    float penMask = smoothstep(lerp(0.50, 0.28, slopeAccent), lerp(0.80, 0.64, slopeAccent), penNoise);

    float strokeWeight = lerp(0.18, 0.62, slopeAccent);
    float distFade = 1.0 - smoothstep(75.0, 165.0, s.dist);
    return saturate(rawInk * penMask * strokeWeight * distFade);
}

float4 CelPixelMain(VertexOutput input) : SV_Target0 {
    ObjectData obj = objects[input.objectIdx];
    if (obj.baseColorAndLit.a < 0.5) {
        return EvaluateUnlit(input, obj);
    }

    SurfaceData s = EvaluateSurface(input, obj);
    if (cloudColorAndPad.w > 0.5) {
        return float4(EvaluateDebugView(s), 1.0);
    }

    // Evaluate diffuse cel bands purely from geometric NdotL, and apply smooth cast-shadow
    // visibility afterwards so soft PCF penumbrae never slice into jittering contour rings.
    float rawNdotL = saturate(dot(s.Ngeom, s.L));
    float fwN = max(celBands.z, fwidth(rawNdotL) * 0.85);

    float band1 = smoothstep(celBands.x - fwN, celBands.x + fwN, rawNdotL);
    float band2 = smoothstep(celBands.y - fwN, celBands.y + fwN, rawNdotL);
    float steppedNdotL = lerp(lerp(0.0, 0.56, band1), 1.0, band2);

    float celShadowVis = smoothstep(0.06, 0.94, s.shadowVisibility);
    float steppedDiffuse = steppedNdotL * celShadowVis;
    float shadowAmount = 1.0 - band1 * celShadowVis;
    float3 coolTint = SrgbToLinear(celShadowTintAndSpec.rgb);
    float3 tintedIbl = lerp(s.irradiance, s.irradiance * coolTint * 1.65, celBands.w * shadowAmount);
    float3 ambient = s.albedo * (tintedIbl * iblParams.x + coolTint * (0.14 * shadowAmount)) * s.combinedAo;

    float3 direct = s.albedo * (1.0 - s.metallic * 0.65) * (s.directRadiance * (1.0 / PI)) * steppedDiffuse;

    // Restrict crisp cel specular highlights and environment reflections to genuinely glossy
    // or metallic surfaces (chrome, brushed metal, car paint, helmet) so matte/tiled floors
    // and concrete architecture never show glassy sun puddles.
    float glossyDielectric = smoothstep(0.32, 0.10, s.roughness);
    float metallicGloss = s.metallic * smoothstep(0.62, 0.18, s.roughness);
    float glossMask = max(glossyDielectric, metallicGloss);

    float3 celSpec = float3(0.0, 0.0, 0.0);
    if (glossMask > 0.001) {
        float3 Nspec = normalize(lerp(s.Ngeom, s.N, saturate(0.45 - s.roughness * 0.35)));
        float3 H = normalize(s.L + s.V);
        float NdotH = max(dot(Nspec, H), 0.0);
        float shininess = lerp(120.0, 14.0, s.roughness);
        float specRaw = pow(NdotH, shininess) * celShadowVis;
        float specStep = smoothstep(celShadowTintAndSpec.w - 0.045, celShadowTintAndSpec.w + 0.045, specRaw);
        float3 specColor = lerp(float3(1.0, 1.0, 1.0), s.albedo, s.metallic);
        celSpec = specColor * s.directRadiance * (specStep * celSpecRimHatch.x * glossMask * 0.50);

        float NdotVcel = max(dot(Nspec, s.V), 0.001);
        float3 F_cel = FresnelSchlickRoughness(NdotVcel, s.F0, s.roughness);
        float specOccCel = saturate(pow(NdotVcel + s.combinedAo, exp2(-16.0 * s.roughness - 1.0)) - 1.0 + s.combinedAo);
        float3 Rcel = reflect(-s.V, Nspec);
        float3 celPrefiltered = prefilteredEnvMap.SampleLevel(iblSampler, Rcel, s.roughness * iblParams.y).rgb;
        float2 brdfCel = brdfLut.SampleLevel(iblSampler, float2(NdotVcel, s.roughness), 0).rg;
        float3 celSpecIbl = celPrefiltered * (F_cel * brdfCel.x + brdfCel.y);
        float celReflectWeight = lerp(glossyDielectric * 0.18, 0.92, s.metallic);
        celSpec += celSpecIbl * (specOccCel * iblParams.x * celReflectWeight);
    }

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
            float3 llRadiance = SrgbToLinear(ll.colorAndPower.rgb) * (ll.colorAndPower.w * attenuation);
            float llStep = smoothstep(0.20, 0.35, max(dot(s.N, lDir), 0.0));
            direct += s.albedo * (llRadiance * (1.0 / PI)) * llStep;
        }
    }

    float3 rim = float3(0.0, 0.0, 0.0);
    if (celSpecRimHatch.y > 0.001) {
        float NdotVgeom = max(dot(s.Ngeom, s.V), 0.001);
        float rimFresnel = pow(1.0 - NdotVgeom, max(celSpecRimHatch.z, 0.5));
        float rimGate = smoothstep(0.12, 0.55, rawNdotL * 0.65 + celShadowVis * 0.35);
        float verticalMask = 1.0 - smoothstep(0.70, 0.92, s.Ngeom.y);
        float rimRaw = rimFresnel * rimGate * verticalMask;
        float rimFw = max(0.04, fwidth(rimRaw) * 0.9);
        float rimStep = smoothstep(0.42 - rimFw, 0.42 + rimFw, rimRaw);
        rim = SrgbToLinear(celRimColorAndHatchScale.rgb) * (rimStep * celSpecRimHatch.y * s.combinedAo);
    }

    float deepShadowMask = saturate(shadowAmount * (1.0 - s.combinedAo * 0.55) + (1.0 - s.combinedAo) * 0.50);
    float hatchFactor = EvaluateCrossHatching(input.hatchPos, input.localNormal, shadowAmount, deepShadowMask, s.dist);

    float3 linearColor = (ambient + direct) * hatchFactor + celSpec + rim + s.albedo * s.emissive;
    if (obj.slopeBlendParams.x > 0.5) {
        float terrainInk = EvaluateTerrainInkMask(s, input.worldPos, rawNdotL);
        float3 inkColor = SrgbToLinear(float3(0.12, 0.085, 0.07));
        linearColor = lerp(linearColor, inkColor, terrainInk);
    }
    linearColor = ApplyAtmosphericFog(linearColor, input.worldPos, s.V, s.dist);
    return float4(linearColor, 1.0);
}
