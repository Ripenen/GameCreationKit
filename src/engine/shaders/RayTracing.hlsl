#include "CommonMath.hlsli"
// Inline DXR 1.1. Root constants and structured buffer strides match RayTracingPass3D.
cbuffer Frame : register(b0) {
    float3 eye; float nearZ;
    float3 forward; float farZ;
    float3 right; uint width;
    float3 up; uint height;
    float3 toSun; float skyPower;
    float3 sun; uint sampleIndex;
    float3 zenith; uint pathMode;
    float3 horizon; uint lightCount;
};
struct Vertex { float3 position, normal; float4 tangent; float2 uv; };
struct Surface {
    float4 colorAndLit, pbr, extra;
    uint albedo, normalMap, orm, firstVertex;
    uint firstIndex, generation, slot, padding;
};
RaytracingAccelerationStructure scene : register(t0);
StructuredBuffer<Vertex> vertices : register(t1);
StructuredBuffer<uint> indices : register(t2);
StructuredBuffer<Surface> surfaces : register(t3);
struct Light { float4 positionAndRange, colorAndPower, dirAndType, coneParams; };
StructuredBuffer<Light> lights : register(t4);
RWStructuredBuffer<float4> history : register(u1);
Texture2D<float4> textures[] : register(t0,space2);
SamplerState linearRepeat : register(s0);

float random01(inout uint seed) {
    seed = seed * 747796405u + 2891336453u;
    uint r = ((seed >> ((seed >> 28) + 4)) ^ seed) * 277803737u;
    return float((r >> 22) ^ r) * (1.0 / 4294967296.0);
}

float3 sampleDirection(float3 axis, float cosine, float angle) {
    float3 tangent = normalize(cross(abs(axis.y)<.99 ? float3(0,1,0) : float3(1,0,0),axis));
    return axis*cosine + sqrt(saturate(1-cosine*cosine)) *
        (cos(angle)*tangent+sin(angle)*cross(axis,tangent));
}

float3 environment(float3 dir) {
    return lerp(horizon,zenith,sqrt(saturate(dir.y))) * skyPower;
}

struct Pixel { float4 color : SV_Target; float depth : SV_Depth; };
Pixel PixelMain(float4 pixel : SV_Position) {
    uint index = uint(pixel.y)*width+uint(pixel.x);
    uint seed = index ^ (sampleIndex*2654435769u);
    float2 coord = pixel.xy;
    if (pathMode) coord += float2(random01(seed), random01(seed))-.5;
    float2 ndc = coord/float2(width,height)*2-1;
    float3 axis = forward + ndc.x*right - ndc.y*up;
    float scale = length(axis);
    RayDesc ray = {eye,nearZ*scale,axis/scale,farZ*scale};
    float3 throughput = 1, radiance = 0;
    Pixel result;
    result.depth = 1;
    [loop] for (uint bounce=0; bounce<(pathMode ? 5u : 2u); ++bounce) {
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(scene,0,255,ray);
        while (query.Proceed()) {}
        if (query.CommittedStatus()!=COMMITTED_TRIANGLE_HIT) {
            radiance += throughput*environment(ray.Direction);
            break;
        }
        float distance = query.CommittedRayT();
        if (!bounce) result.depth = saturate(farZ*(1-nearZ*scale/distance)/(farZ-nearZ));
        float3 p = ray.Origin + ray.Direction*distance;
        Surface m = surfaces[query.CommittedInstanceID()];
        uint base = m.firstIndex+3*query.CommittedPrimitiveIndex();
        Vertex a = vertices[m.firstVertex+indices[base]];
        Vertex b = vertices[m.firstVertex+indices[base+1]];
        Vertex c = vertices[m.firstVertex+indices[base+2]];
        float2 bc = query.CommittedTriangleBarycentrics();
        float3 w = float3(1-bc.x-bc.y,bc);
        float2 uv = (w.x*a.uv+w.y*b.uv+w.z*c.uv)*m.extra.y;
        float3 albedo = m.colorAndLit.rgb * textures[NonUniformResourceIndex(m.albedo)].SampleLevel(linearRepeat,uv,0).rgb;
        radiance += throughput*albedo*(m.extra.x+1-m.colorAndLit.a);
        if (!m.colorAndLit.a) break;
        float3 orm = textures[NonUniformResourceIndex(m.orm)].SampleLevel(linearRepeat,uv,0).rgb;
        float metal = saturate(m.pbr.x*orm.b);
        float roughness = clamp(m.pbr.y*orm.g,.04,1);
        float3x3 inv = (float3x3)query.CommittedWorldToObject3x4();
        float3 geom = normalize(mul(cross(b.position-a.position,c.position-a.position),inv));
        if (dot(geom,ray.Direction)>0) geom = -geom;
        float3 n = mul(w.x*a.normal+w.y*b.normal+w.z*c.normal,inv);
        n = dot(n,n)>1e-10 ? normalize(n) : geom;
        if (dot(n,geom)<0) n = -n;
        if (m.normalMap!=1) {
            float4 t = w.x*a.tangent+w.y*b.tangent+w.z*c.tangent;
            float3 tangent = mul((float3x3)query.CommittedObjectToWorld3x4(),t.xyz);
            tangent -= n*dot(n,tangent);
            if (dot(tangent,tangent)>1e-10) {
                tangent = normalize(tangent);
                float2 xy = (textures[NonUniformResourceIndex(m.normalMap)].SampleLevel(linearRepeat,uv,0).xy*2-1)*m.pbr.w;
                n = normalize(tangent*xy.x+t.w*cross(n,tangent)*xy.y+n*sqrt(saturate(1-dot(xy,xy))));
            }
        }
        if (dot(n,ray.Direction)>=0) n = geom;
        float3 origin = p+geom*max(.0002,.00001*max(abs(p.x),max(abs(p.y),abs(p.z))));
        float3 diffuse = albedo*(1-metal);
        float3 f0 = lerp(.04.xxx,albedo,metal);
        float3 v = -ray.Direction;
        float nv = max(.001,dot(n,v));
        float alpha2 = pow(roughness,4);
        [loop] for (uint i=0; i<=lightCount; ++i) {
            float3 l = toSun, power = sun;
            float limit = 1e30;
            bool castShadow = true;
            if (i) {
                Light light = lights[i-1];
                float3 delta = light.positionAndRange.xyz-origin;
                float d2 = dot(delta,delta), range = light.positionAndRange.w;
                if (d2>=range*range || d2<1e-10) continue;
                limit = sqrt(d2);
                l = delta/limit;
                float falloff = ComputeLocalLightWindowedAttenuation(d2,range);
                if (light.dirAndType.w)
                    falloff *= smoothstep(light.coneParams.y,max(light.coneParams.x,light.coneParams.y+.00001),
                                          dot(-l,light.dirAndType.xyz));
                power = light.colorAndPower.rgb*(falloff*light.colorAndPower.w);
                castShadow = light.coneParams.z>0;
            } else if (pathMode) {
                l = sampleDirection(toSun,1-.000012*random01(seed),2*PI*random01(seed));
            }
            float nl = saturate(dot(n,l));
            if (nl<=0 || dot(geom,l)<=0 || !any(power>0)) continue;
            if (castShadow) {
                RayDesc shadow = {origin,0,l,limit};
                RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> occlusion;
                occlusion.TraceRayInline(scene,0,255,shadow);
                while (occlusion.Proceed()) {}
                if (occlusion.CommittedStatus()!=COMMITTED_NOTHING) continue;
            }
            float3 halfDir = normalize(v+l);
            float nh = saturate(dot(n,halfDir));
            float d = nh*nh*(alpha2-1)+1;
            float3 f = f0+(1-f0)*pow(1-saturate(dot(v,halfDir)),5);
            float vis = .5/max(.00001,nl*sqrt(nv*nv*(1-alpha2)+alpha2)+nv*sqrt(nl*nl*(1-alpha2)+alpha2));
            radiance += throughput*power*nl*((1-f)*diffuse+f*alpha2*vis/(d*d))/PI;
        }
        float3 fresnel = f0+(1-f0)*pow(1-saturate(nv),5);
        if (!pathMode) {
            radiance += throughput*environment(n)*diffuse*(1-fresnel)*m.pbr.z*orm.r;
            throughput *= fresnel*(1-roughness);
            ray.Direction = reflect(-v,n);
        } else {
            // Mixture of GGX half-vector sampling and cosine-weighted diffuse transport.
            float specProbability = clamp(max(fresnel.r,max(fresnel.g,fresnel.b)),.08,.95);
            float u = random01(seed), phi = 6.283185*random01(seed);
            if (random01(seed)<specProbability) {
                float3 h = sampleDirection(n,sqrt((1-u)/(1+(alpha2-1)*u)),phi);
                float vh = dot(v,h);
                ray.Direction = reflect(-v,h);
                float nr = dot(n,ray.Direction);
                if (vh<=0 || nr<=0) break;
                float g = 2*nv*nr/(nr*sqrt(nv*nv*(1-alpha2)+alpha2)+nv*sqrt(nr*nr*(1-alpha2)+alpha2));
                throughput *= (f0+(1-f0)*pow(1-saturate(vh),5))*g*vh/(nv*max(.0001,dot(n,h))*specProbability);
            } else {
                ray.Direction = sampleDirection(n,sqrt(u),phi);
                throughput *= diffuse*(1-fresnel)/(1-specProbability);
            }
        }
        if (dot(ray.Direction,geom)<=0 || !any(throughput>.0001)) break;
        ray.Origin=origin;
        ray.TMin=0;
        ray.TMax=1e30;
    }
    if (pathMode) {
        if (sampleIndex) radiance = lerp(history[index].rgb,radiance,1.0/(sampleIndex+1));
        history[index] = float4(radiance,1);
    }
    result.color = float4(radiance,1);
    return result;
}
