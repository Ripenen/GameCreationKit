#include "mid/SceneRenderer3D.hpp"

#include "mid/Animation.hpp"
#include "mid/Shadow.hpp"
#include "mid/renderer3d/IblBaker.hpp"
#include "mid/renderer3d/ParticleRenderer3D.hpp"
#include "mid/renderer3d/PostProcess3D.hpp"
#include "mid/renderer3d/ShadowMap3D.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"
#include "mid/renderer3d/TemporalShadowPass.hpp"

#include <Scene3DDepthNormalPS.hpp>
#include <Scene3DDepthNormalVS.hpp>
#include <Scene3DDepthVS.hpp>
#include <Scene3DPS.hpp>
#include <Scene3DShadowVS.hpp>
#include <Scene3DSkyboxPS.hpp>
#include <Scene3DSkyboxVS.hpp>
#include <Scene3DVS.hpp>
#include <StylizedCelPS.hpp>
#ifndef NDEBUG
#include <Scene3DWireframePS.hpp>
#include <Scene3DWireframeVS.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace gck {
namespace {

using namespace detail3d;

struct CascadeResult {
    std::array<Mat4, ShadowMapCount> viewProj{};
    std::array<float, CascadeCount> splits{};
    std::array<float, ShadowMapCount> texelWorldSizes{};
    std::array<Vec3, ShadowMapCount> centers{};
    std::array<float, ShadowMapCount> radii{};
    float cascade0ZSpan = 75.0f;
    float farMaxDistance = 320.0f;
};

Quat QuatFromUnitVectors(Vec3 from, Vec3 to) noexcept {
    const float cosTheta = Dot(from, to);
    if (cosTheta >= 1.0f - 1e-7f) {
        return QuatIdentity();
    }
    if (cosTheta <= -1.0f + 1e-6f) {
        Vec3 ortho = Cross({1.0f, 0.0f, 0.0f}, from);
        if (LengthSq(ortho) <= 1e-6f) {
            ortho = Cross({0.0f, 0.0f, 1.0f}, from);
        }
        ortho = Normalize(ortho);
        return {ortho.x, ortho.y, ortho.z, 0.0f};
    }
    const Vec3 axis = Cross(from, to);
    return QuatNormalize({axis.x, axis.y, axis.z, 1.0f + cosTheta});
}

Mat4 BuildLightViewMatrix(Vec3 right, Vec3 up, Vec3 forward) noexcept {
    return {
        Vec4{right.x, up.x, -forward.x, 0.0f},
        Vec4{right.y, up.y, -forward.y, 0.0f},
        Vec4{right.z, up.z, -forward.z, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };
}

// Computes 3 Cascaded Shadow Map matrices using Practical Split Scheme and exact analytical
// minimum bounding spheres (constant radius independent of camera rotation/position).
// Light-space texel snapping is enabled when the sun is static to prevent camera-movement shimmer,
// and disabled while the sun rotates so shadows glide continuously without 1-texel snap lurches.
CascadeResult ComputeCascades(const Camera3D& camera, float aspect, const GlobalLight& light,
    const Mat4& lightView, bool snapToTexels, const std::array<std::uint32_t, ShadowMapCount>& shadowMapSizes) noexcept {
    CascadeResult result{};
    const float nearZ = std::max(camera.nearPlane, 0.05f);
    const float maxDist = std::clamp(light.shadowMaxDistance, nearZ + 2.0f, camera.farPlane);
    const float lambda = std::clamp(light.cascadeSplitLambda, 0.0f, 1.0f);
    const Vec3 camForward = camera.Forward();

    const float tanHalfY = std::tan(camera.fovYRadians * 0.5f);
    const float tanHalfX = tanHalfY * aspect;
    const float frustumK = tanHalfX * tanHalfX + tanHalfY * tanHalfY;

    float prevSplit = nearZ;
    for (std::uint32_t c = 0; c < CascadeCount; ++c) {
        const float p = static_cast<float>(c + 1u) / static_cast<float>(CascadeCount);
        const float logSplit = nearZ * std::pow(maxDist / nearZ, p);
        const float uniSplit = nearZ + (maxDist - nearZ) * p;
        const float splitFar = uniSplit + (logSplit - uniSplit) * lambda;
        result.splits[c] = splitFar;

        // Exact analytical minimum bounding sphere of frustum slice [prevSplit, splitFar].
        const float sliceCenterDist = std::min(0.5f * (1.0f + frustumK) * (prevSplit + splitFar), splitFar);
        const float df = splitFar - sliceCenterDist;
        const float dn = sliceCenterDist - prevSplit;
        const float rFarSq = df * df + frustumK * splitFar * splitFar;
        const float rNearSq = dn * dn + frustumK * prevSplit * prevSplit;
        const float radius = std::sqrt(std::max(rFarSq, rNearSq)) * 1.01f;

        const Vec3 worldCenter = camera.position + camForward * sliceCenterDist;
        const Vec4 lsCenter4 = lightView * Vec4{worldCenter.x, worldCenter.y, worldCenter.z, 1.0f};
        float lsX = lsCenter4.x;
        float lsY = lsCenter4.y;
        float lsZ = lsCenter4.z;
        const float zBack = radius + 35.0f;
        const float zFront = radius + 20.0f;
        const float zSpan = zBack + zFront;
        const float texelWorld = (2.0f * radius) / static_cast<float>(shadowMapSizes[c]);
        if (snapToTexels) {
            lsX = std::round(lsX / texelWorld) * texelWorld;
            lsY = std::round(lsY / texelWorld) * texelWorld;
            const float zQuantStep = zSpan / 65535.0f;
            lsZ = std::round(lsZ / zQuantStep) * zQuantStep;
        }

        // Pull near plane back along -lightDir so high/distant casters remain inside the volume.
        const float orthoNear = -lsZ - zBack;
        const float orthoFar = -lsZ + zFront;
        if (c == 0u) {
            result.cascade0ZSpan = zSpan;
        }
        const Mat4 lightProj = Mat4OrthoRH_ZO(lsX - radius, lsX + radius, lsY - radius, lsY + radius,
            orthoNear, orthoFar);

        result.viewProj[c] = lightProj * lightView;
        result.texelWorldSizes[c] = texelWorld;
        result.centers[c] = worldCenter;
        result.radii[c] = radius;
        prevSplit = splitFar;
    }

    // Cached Far Shadow Map covering distant terrain and large casters beyond CSM range.
    const float farRadius = std::clamp(camera.farPlane * 0.62f, maxDist * 1.5f, 320.0f);
    const Vec3 farCenter = camera.position;
    const Vec4 farLsCenter = lightView * Vec4{farCenter.x, farCenter.y, farCenter.z, 1.0f};
    float farLsX = farLsCenter.x;
    float farLsY = farLsCenter.y;
    float farLsZ = farLsCenter.z;
    const float farZBack = farRadius + 80.0f;
    const float farZFront = farRadius + 40.0f;
    const float farZSpan = farZBack + farZFront;
    const float farTexelWorld = (2.0f * farRadius) / static_cast<float>(shadowMapSizes[FarShadowSlot]);
    if (snapToTexels) {
        farLsX = std::round(farLsX / farTexelWorld) * farTexelWorld;
        farLsY = std::round(farLsY / farTexelWorld) * farTexelWorld;
        const float farZQuantStep = farZSpan / 65535.0f;
        farLsZ = std::round(farLsZ / farZQuantStep) * farZQuantStep;
    }
    const float farOrthoNear = -farLsZ - farZBack;
    const float farOrthoFar = -farLsZ + farZFront;
    const Mat4 farLightProj = Mat4OrthoRH_ZO(
        farLsX - farRadius, farLsX + farRadius, farLsY - farRadius, farLsY + farRadius,
        farOrthoNear, farOrthoFar);

    result.viewProj[FarShadowSlot] = farLightProj * lightView;
    result.texelWorldSizes[FarShadowSlot] = farTexelWorld;
    result.centers[FarShadowSlot] = farCenter;
    result.radii[FarShadowSlot] = farRadius;
    result.farMaxDistance = std::min(camera.farPlane * 0.92f, farRadius * 1.45f);

    return result;
}

} // namespace

SceneRenderer3D::SceneRenderer3D(GpuContext& gpu, std::uint32_t initialObjectCapacity)
    : gpu_(gpu), initialObjectCapacity_(initialObjectCapacity) {}

std::unique_ptr<SceneRenderer3D> SceneRenderer3D::Create(GpuContext& gpu, std::uint32_t initialObjectCapacity) {
    auto renderer = std::unique_ptr<SceneRenderer3D>(new SceneRenderer3D(gpu, initialObjectCapacity));
    renderer->Initialize();
    return renderer;
}

SceneRenderer3D::~SceneRenderer3D() {
    gpu_.WaitIdle();
    const auto& core = gpu_.Core();
    if (instanceIndexMapped_ && instanceIndexBuffer_) {
        core.UnmapBuffer(*instanceIndexBuffer_);
        instanceIndexMapped_ = nullptr;
    }
    if (objectMapped_ && objectBuffer_) {
        core.UnmapBuffer(*objectBuffer_);
        objectMapped_ = nullptr;
    }
    if (localLightMapped_ && localLightBuffer_) {
        core.UnmapBuffer(*localLightBuffer_);
        localLightMapped_ = nullptr;
    }
    if (sceneConstantMapped_ && sceneConstantBuffer_) {
        core.UnmapBuffer(*sceneConstantBuffer_);
        sceneConstantMapped_ = nullptr;
    }
}

void SceneRenderer3D::Initialize() {
    const auto& core = gpu_.Core();
    const std::uint32_t commonMsaaSupport =
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu_.Device(), HdrFormat)) &
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu_.Device(), NormalFormat)) &
        static_cast<std::uint32_t>(core.GetFormatSupport(gpu_.Device(), GpuContext::DepthFormat));
    if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_8X)) != 0u) {
        maxMsaaSamples_ = 8;
    } else if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_4X)) != 0u) {
        maxMsaaSamples_ = 4;
    } else if ((commonMsaaSupport & static_cast<std::uint32_t>(nri::FormatSupportBits::MULTISAMPLE_2X)) != 0u) {
        maxMsaaSamples_ = 2;
    } else {
        maxMsaaSamples_ = 1;
    }
    msaaSamples_ = std::min(msaaSamples_, maxMsaaSamples_);

    const std::uint32_t reserveCap = std::max<std::uint32_t>(initialObjectCapacity_, 64);
    cameraRefs_.reserve(reserveCap);
    cameraBatches_.reserve(16);
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].reserve(reserveCap);
        cascadeBatches_[c].reserve(16);
    }

    // Shadow & Depth Pre-pass pipeline layout:
    // Set 0 (space0): b0 SceneConstants CBV, t0 objects, t7 instanceIndices
    // Root (space1): b0 DrawRootConstants
    const nri::DescriptorRangeDesc shadowRanges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
        {7, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
    };
    const nri::DescriptorSetDesc shadowSet{0, shadowRanges, 3};
    const nri::RootConstantDesc shadowRootConst{0, sizeof(DrawRootConstants), nri::StageBits::VERTEX_SHADER};
    const nri::PipelineLayoutDesc shadowLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &shadowRootConst,
        .rootConstantNum = 1,
        .descriptorSets = &shadowSet,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), shadowLayoutDesc, shadowLayout_.Out(core)),
        "Create 3D shadow/depth pipeline layout");

    // Main HDR PBR + Skybox pipeline layout:
    // Set 0 (space0):
    //   Range 0: b0 SceneConstants CBV
    //   Range 1: t0 objects StructuredBuffer
    //   Range 2: t1..t5 textures (shadowMap0, irradiance, prefiltered, brdfLut, ssaoMap)
    //   Range 3: t6..t7 StructuredBuffers (localLights, instanceIndices)
    //   Range 4: t8..t11 textures (shadowMap1, shadowMap2, farShadowMap, temporalShadowMap)
    // Set 1 (space2): t0[256] materialTextures
    // Root (space1): b0 DrawRootConstants, s0 shadowSampler, s1 materialSampler, s2 iblSampler
    const nri::DescriptorRangeDesc mainSet0Ranges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {1, 5, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
        {6, 2, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {8, 4, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER},
    };
    const nri::DescriptorRangeDesc mainSet1Range{
        0, MaxMaterialTextures, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER,
        nri::DescriptorRangeBits::ARRAY,
    };
    const nri::DescriptorSetDesc mainSetsDesc[] = {
        {0, mainSet0Ranges, 5},
        {2, &mainSet1Range, 1},
    };
    const nri::RootConstantDesc mainRootConst{
        0, sizeof(DrawRootConstants), nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER};

    nri::RootSamplerDesc mainSamplers[3]{};
    mainSamplers[0].registerIndex = 0;
    mainSamplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[0].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::NEAREST};
    mainSamplers[0].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
        nri::AddressMode::CLAMP_TO_BORDER,
    };
    mainSamplers[0].desc.compareOp = nri::CompareOp::LESS_EQUAL;
    mainSamplers[0].desc.borderColor.f = {1.0f, 1.0f, 1.0f, 1.0f};
    mainSamplers[0].desc.mipMax = 1.0f;

    mainSamplers[1].registerIndex = 1;
    mainSamplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[1].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    mainSamplers[1].desc.anisotropy = 8;
    mainSamplers[1].desc.addressModes = {
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
        nri::AddressMode::REPEAT,
    };
    mainSamplers[1].desc.mipMax = 32.0f;

    mainSamplers[2].registerIndex = 2;
    mainSamplers[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
    mainSamplers[2].desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    mainSamplers[2].desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    mainSamplers[2].desc.mipMax = 32.0f;

    const nri::PipelineLayoutDesc mainLayoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &mainRootConst,
        .rootConstantNum = 1,
        .rootSamplers = mainSamplers,
        .rootSamplerNum = 3,
        .descriptorSets = mainSetsDesc,
        .descriptorSetNum = 2,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), mainLayoutDesc, mainLayout_.Out(core)),
        "Create 3D main PBR pipeline layout");

    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = GpuContext::FramesInFlight * 6 + 1,
        .constantBufferMaxNum = GpuContext::FramesInFlight * 6,
        .textureMaxNum = GpuContext::FramesInFlight * 18 + MaxMaterialTextures,
        .structuredBufferMaxNum = GpuContext::FramesInFlight * 12,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)), "Create 3D scene descriptor pool");

    CheckNri(core.AllocateDescriptorSets(*pool_, *shadowLayout_, 0, shadowSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate 3D shadow descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 0, mainSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate 3D main descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *shadowLayout_, 0, viewmodelShadowSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate 3D viewmodel shadow descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 0, viewmodelMainSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate 3D viewmodel main descriptor sets");
    CheckNri(core.AllocateDescriptorSets(*pool_, *mainLayout_, 1, &materialTextureSet_, 1, 0),
        "Allocate 3D material texture descriptor set");

    shadowMap_ = std::make_unique<ShadowMap3D>(gpu_);
    temporalShadowPass_ = std::make_unique<TemporalShadowPass>(gpu_);
    ibl_ = std::make_unique<IblBaker>(gpu_);
    // Defer initial IBL bake until Warmup() or first frame so the scene's configured atmosphere is baked once.
    iblDirty_ = true;
    resources_ = std::make_unique<ResourceStore3D>(gpu_, materialTextureSet_);
    postProcessPass_ = std::make_unique<PostProcess3D>(gpu_);
    particlePass_ = std::make_unique<ParticleRenderer3D>(gpu_, pool_.Get(), materialTextureSet_);
    viewmodelParticlePass_ = std::make_unique<ParticleRenderer3D>(gpu_, pool_.Get(), materialTextureSet_);
    if (msaaSamples_ != MsaaSamples) {
        postProcessPass_->SetMsaaSamples(msaaSamples_);
        particlePass_->SetMsaaSamples(msaaSamples_);
        viewmodelParticlePass_->SetMsaaSamples(msaaSamples_);
    }

    CreateConstantAndLightBuffers();
    EnsureObjectBufferCapacity(reserveCap);
    EnsureInstanceIndexBufferCapacity(reserveCap * (ShadowMapCount + 1));
    CreateShadowPipeline();
    CreateMsaaPipelines();
}

void SceneRenderer3D::CreateConstantAndLightBuffers() {
    const auto& core = gpu_.Core();
    const auto& align = core.GetDeviceDesc(gpu_.Device()).memoryAlignment;

    // Persistently mapped SceneConstants buffer (world + viewmodel per frame in flight)
    const auto cbAlign = std::max<std::uint64_t>(256, align.constantBufferOffset);
    sceneConstantStride_ = AlignUp(sizeof(GpuSceneConstants), cbAlign);
    const std::uint64_t totalCbBytes = sceneConstantStride_ * GpuContext::FramesInFlight * 2;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = totalCbBytes, .usage = nri::BufferUsageBits::CONSTANT}, sceneConstantBuffer_.Out(core)),
        "Create 3D scene constant buffer");
    sceneConstantMapped_ = static_cast<std::uint8_t*>(core.MapBuffer(*sceneConstantBuffer_, 0, totalCbBytes));
    if (!sceneConstantMapped_) {
        throw std::runtime_error("Could not persistently map 3D scene constant buffer");
    }
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateBufferView({
            .buffer = sceneConstantBuffer_.Get(),
            .type = nri::BufferView::CONSTANT_BUFFER,
            .offset = sceneConstantStride_ * i,
            .size = sceneConstantStride_,
        }, sceneConstantViews_[i].Out(core)), "Create 3D scene constant buffer view");
        CheckNri(core.CreateBufferView({
            .buffer = sceneConstantBuffer_.Get(),
            .type = nri::BufferView::CONSTANT_BUFFER,
            .offset = sceneConstantStride_ * (GpuContext::FramesInFlight + i),
            .size = sceneConstantStride_,
        }, viewmodelSceneConstantViews_[i].Out(core)), "Create 3D viewmodel scene constant buffer view");
    }

    // Persistently mapped LocalLight structured buffer
    const std::uint64_t srvAlign = std::max<std::uint64_t>(1, align.bufferShaderResourceOffset);
    const std::uint64_t lightAlign = std::lcm<std::uint64_t>(sizeof(GpuLocalLight), srvAlign);
    localLightFrameStride_ = AlignUp(static_cast<std::uint64_t>(MaxLocalLights) * sizeof(GpuLocalLight), lightAlign);
    const std::uint64_t totalLightBytes = localLightFrameStride_ * GpuContext::FramesInFlight;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalLightBytes,
            .structureStride = sizeof(GpuLocalLight),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, localLightBuffer_.Out(core)), "Create 3D local light structured buffer");
    localLightMapped_ = static_cast<std::uint8_t*>(core.MapBuffer(*localLightBuffer_, 0, totalLightBytes));
    if (!localLightMapped_) {
        throw std::runtime_error("Could not persistently map 3D local light buffer");
    }
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateBufferView({
            .buffer = localLightBuffer_.Get(),
            .type = nri::BufferView::STRUCTURED_BUFFER,
            .offset = localLightFrameStride_ * i,
            .size = static_cast<std::uint64_t>(MaxLocalLights) * sizeof(GpuLocalLight),
            .structureStride = sizeof(GpuLocalLight),
        }, localLightViews_[i].Out(core)), "Create 3D local light structured buffer view");
    }
}

void SceneRenderer3D::EnsureObjectBufferCapacity(std::uint32_t requiredObjects) {
    if (requiredObjects <= objectCapacity_) {
        return;
    }

    std::uint32_t newCapacity = objectCapacity_ ? objectCapacity_ : 64;
    while (newCapacity < requiredObjects) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredObjects;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    if (objectBuffer_) {
        gpu_.WaitIdle();
    }

    const std::uint64_t srvAlign = std::max<std::uint64_t>(
        1, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.bufferShaderResourceOffset);
    const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(GpuObjectData), srvAlign);
    const std::uint64_t newFrameStride = AlignUp(
        static_cast<std::uint64_t>(newCapacity) * sizeof(GpuObjectData), frameAlign);
    const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalBytes,
            .structureStride = sizeof(GpuObjectData),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create 3D object structured buffer");

    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not persistently map 3D object buffer");
    }

    std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
    try {
        for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
            CheckNri(core.CreateBufferView({
                .buffer = newBuffer.Get(),
                .type = nri::BufferView::STRUCTURED_BUFFER,
                .offset = newFrameStride * i,
                .size = static_cast<std::uint64_t>(newCapacity) * sizeof(GpuObjectData),
                .structureStride = sizeof(GpuObjectData),
            }, newViews[i].Out(core)), "Create 3D object structured buffer view");
        }
    } catch (...) {
        core.UnmapBuffer(*newBuffer);
        throw;
    }

    if (objectMapped_ && objectBuffer_) {
        core.UnmapBuffer(*objectBuffer_);
        objectMapped_ = nullptr;
    }
    objectBufferViews_ = std::move(newViews);
    objectBuffer_ = std::move(newBuffer);
    objectMapped_ = newMapped;
    objectCapacity_ = newCapacity;
    objectFrameStride_ = newFrameStride;
    UpdateFrameDescriptorSets();
}

void SceneRenderer3D::EnsureInstanceIndexBufferCapacity(std::uint32_t requiredIndices) {
    if (requiredIndices <= instanceIndexCapacity_) {
        return;
    }

    std::uint32_t newCapacity = instanceIndexCapacity_ ? instanceIndexCapacity_ : 256;
    while (newCapacity < requiredIndices) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredIndices;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    if (instanceIndexBuffer_) {
        gpu_.WaitIdle();
    }

    const std::uint64_t srvAlign = std::max<std::uint64_t>(
        1, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.bufferShaderResourceOffset);
    const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(std::uint32_t), srvAlign);
    const std::uint64_t newFrameStride = AlignUp(
        static_cast<std::uint64_t>(newCapacity) * sizeof(std::uint32_t), frameAlign);
    const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalBytes,
            .structureStride = sizeof(std::uint32_t),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create 3D instance index structured buffer");

    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not persistently map 3D instance index buffer");
    }

    std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
    try {
        for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
            CheckNri(core.CreateBufferView({
                .buffer = newBuffer.Get(),
                .type = nri::BufferView::STRUCTURED_BUFFER,
                .offset = newFrameStride * i,
                .size = static_cast<std::uint64_t>(newCapacity) * sizeof(std::uint32_t),
                .structureStride = sizeof(std::uint32_t),
            }, newViews[i].Out(core)), "Create 3D instance index buffer view");
        }
    } catch (...) {
        core.UnmapBuffer(*newBuffer);
        throw;
    }

    if (instanceIndexMapped_ && instanceIndexBuffer_) {
        core.UnmapBuffer(*instanceIndexBuffer_);
        instanceIndexMapped_ = nullptr;
    }
    instanceIndexViews_ = std::move(newViews);
    instanceIndexBuffer_ = std::move(newBuffer);
    instanceIndexMapped_ = newMapped;
    instanceIndexCapacity_ = newCapacity;
    instanceIndexFrameStride_ = newFrameStride;
    UpdateFrameDescriptorSets();
}

void SceneRenderer3D::UpdateFrameDescriptorSets() {
    if (!objectBufferViews_[0] || !instanceIndexViews_[0]) {
        return;
    }
    const auto& core = gpu_.Core();
    const nri::Descriptor* ssaoDescriptor = postProcessPass_->SsaoSrv()
        ? postProcessPass_->SsaoSrv()
        : resources_->DefaultWhiteLinearSrv();
    const nri::Descriptor* sceneTextures[5] = {
        shadowMap_->CascadeSrv(0),
        ibl_->IrradianceSrv(),
        ibl_->PrefilteredSrv(),
        ibl_->BrdfLutSrv(),
        ssaoDescriptor,
    };

    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        const nri::Descriptor* cbView = sceneConstantViews_[i].Get();
        const nri::Descriptor* vmCbView = viewmodelSceneConstantViews_[i].Get();
        const nri::Descriptor* objView = objectBufferViews_[i].Get();
        const nri::Descriptor* idxView = instanceIndexViews_[i].Get();
        const nri::Descriptor* mainBuffers[2] = {localLightViews_[i].Get(), idxView};
        const nri::Descriptor* temporalSrv = (temporalShadowPass_ && temporalShadowPass_->HistorySrv(i))
            ? temporalShadowPass_->HistorySrv(i)
            : resources_->DefaultWhiteLinearSrv();
        const nri::Descriptor* extraShadows[4] = {
            shadowMap_->CascadeSrv(1),
            shadowMap_->CascadeSrv(2),
            shadowMap_->CascadeSrv(FarShadowSlot),
            temporalSrv,
        };
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = shadowSets_[i], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
            {.descriptorSet = shadowSets_[i], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
            {.descriptorSet = shadowSets_[i], .rangeIndex = 2, .descriptors = &idxView, .descriptorNum = 1},
            {.descriptorSet = mainSets_[i], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
            {.descriptorSet = mainSets_[i], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
            {.descriptorSet = mainSets_[i], .rangeIndex = 2, .descriptors = sceneTextures, .descriptorNum = 5},
            {.descriptorSet = mainSets_[i], .rangeIndex = 3, .descriptors = mainBuffers, .descriptorNum = 2},
            {.descriptorSet = mainSets_[i], .rangeIndex = 4, .descriptors = extraShadows, .descriptorNum = 4},
            {.descriptorSet = viewmodelShadowSets_[i], .rangeIndex = 0, .descriptors = &vmCbView, .descriptorNum = 1},
            {.descriptorSet = viewmodelShadowSets_[i], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
            {.descriptorSet = viewmodelShadowSets_[i], .rangeIndex = 2, .descriptors = &idxView, .descriptorNum = 1},
            {.descriptorSet = viewmodelMainSets_[i], .rangeIndex = 0, .descriptors = &vmCbView, .descriptorNum = 1},
            {.descriptorSet = viewmodelMainSets_[i], .rangeIndex = 1, .descriptors = &objView, .descriptorNum = 1},
            {.descriptorSet = viewmodelMainSets_[i], .rangeIndex = 2, .descriptors = sceneTextures, .descriptorNum = 5},
            {.descriptorSet = viewmodelMainSets_[i], .rangeIndex = 3, .descriptors = mainBuffers, .descriptorNum = 2},
            {.descriptorSet = viewmodelMainSets_[i], .rangeIndex = 4, .descriptors = extraShadows, .descriptorNum = 4},
        };
        core.UpdateDescriptorRanges(updates, 16);
    }
}

void SceneRenderer3D::CreateShadowPipeline() {
    const auto& core = gpu_.Core();

    // Single-sample D16_UNORM CSM depth-only pipeline with hardware rasterizer depth bias
    const nri::ShaderDesc shader{nri::StageBits::VERTEX_SHADER, Scene3DShadowVS, sizeof(Scene3DShadowVS)};
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = shadowLayout_.Get(),
        .vertexInput = &Vertex3DInput,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {
            .depthBias = {.constant = 2.0f, .clamp = 0.0f, .slope = 2.0f},
            .fillMode = nri::FillMode::SOLID,
            .cullMode = nri::CullMode::BACK,
            .frontCounterClockwise = true,
            .depthClamp = true,
        },
        .multisample = nullptr,
        .outputMerger = {
            .colors = nullptr,
            .colorNum = 0,
            .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = true},
            .depthStencilFormat = ShadowFormat,
        },
        .shaders = &shader,
        .shaderNum = 1,
    };
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, shadowPipeline_.Out(core)),
        "Create CSM shadow pipeline");
}

void SceneRenderer3D::CreateMsaaPipelines() {
    const auto& core = gpu_.Core();
    depthPrepassPipeline_.Reset();
    depthNormalPrepassPipeline_.Reset();
    mainPipeline_.Reset();
    celPipeline_.Reset();
    skyboxPipeline_.Reset();
#ifndef NDEBUG
    wireframePipeline_.Reset();
#endif

    const nri::MultisampleDesc multisampleDesc{.sampleMask = nri::ALL, .sampleNum = msaaSamples_};
    const nri::MultisampleDesc* multisample = (msaaSamples_ > 1) ? &multisampleDesc : nullptr;
    const nri::ColorAttachmentDesc hdrColor{
        .format = HdrFormat,
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = false,
    };

    // 2. Depth Pre-pass pipeline (Early-Z + SSAO depth source)
    {
        const nri::ShaderDesc shader{nri::StageBits::VERTEX_SHADER, Scene3DDepthVS, sizeof(Scene3DDepthVS)};
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = shadowLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = nullptr,
                .colorNum = 0,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = true},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = &shader,
            .shaderNum = 1,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, depthPrepassPipeline_.Out(core)),
            "Create depth pre-pass pipeline");
    }

    // 2b. Depth + View-Normal Pre-pass pipeline (for Borderlands comic outlines)
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DDepthNormalVS, sizeof(Scene3DDepthNormalVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DDepthNormalPS, sizeof(Scene3DDepthNormalPS)},
        };
        const nri::ColorAttachmentDesc normalColor{
            .format = NormalFormat,
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = false,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = shadowLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &normalColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = true},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, depthNormalPrepassPipeline_.Out(core)),
            "Create depth+normal pre-pass pipeline");
    }

    // 3. Main 3D HDR PBR pipeline (Early-Z: LESS_EQUAL, write=false)
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DVS, sizeof(Scene3DVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DPS, sizeof(Scene3DPS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, mainPipeline_.Out(core)),
            "Create 3D HDR PBR pipeline");
    }

    // 3b. Dedicated Stylized Cel-Shading + Cross-Hatching pipeline
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DVS, sizeof(Scene3DVS)},
            {nri::StageBits::FRAGMENT_SHADER, StylizedCelPS, sizeof(StylizedCelPS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, celPipeline_.Out(core)),
            "Create 3D HDR Stylized Cel pipeline");
    }

    // 4. Procedural Skybox pipeline
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DSkyboxVS, sizeof(Scene3DSkyboxVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DSkyboxPS, sizeof(Scene3DSkyboxPS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, skyboxPipeline_.Out(core)),
            "Create 3D skybox HDR pipeline");
    }

#ifndef NDEBUG
    {
        const nri::ShaderDesc shaders[] = {
            {nri::StageBits::VERTEX_SHADER, Scene3DWireframeVS, sizeof(Scene3DWireframeVS)},
            {nri::StageBits::FRAGMENT_SHADER, Scene3DWireframePS, sizeof(Scene3DWireframePS)},
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = mainLayout_.Get(),
            .vertexInput = &Vertex3DInput,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::WIREFRAME,
                .cullMode = nri::CullMode::BACK,
                .frontCounterClockwise = true,
            },
            .multisample = multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, wireframePipeline_.Out(core)),
            "Create 3D wireframe HDR pipeline");
    }
#endif
}

void SceneRenderer3D::SetMsaaMode(MsaaMode mode) {
    const std::uint8_t samples = std::min(MsaaSampleCount(mode), maxMsaaSamples_);
    if (samples == msaaSamples_) {
        return;
    }
    gpu_.WaitIdle();
    msaaSamples_ = samples;
    CreateMsaaPipelines();
    postProcessPass_->SetMsaaSamples(samples);
    particlePass_->SetMsaaSamples(samples);
    viewmodelParticlePass_->SetMsaaSamples(samples);
    for (IHdrRenderPass3D* pass : customHdrPasses_) {
        pass->OnMsaaChanged(samples);
    }
    temporalShadowPass_->InvalidateHistory();
    frameRendered_ = false;
}

void SceneRenderer3D::AddHdrPass(IHdrRenderPass3D* pass) {
    if (!pass) {
        return;
    }
    if (std::find(customHdrPasses_.begin(), customHdrPasses_.end(), pass) != customHdrPasses_.end()) {
        return;
    }
    customHdrPasses_.push_back(pass);
    pass->OnMsaaChanged(msaaSamples_);
}

void SceneRenderer3D::RemoveHdrPass(IHdrRenderPass3D* pass) noexcept {
    std::erase(customHdrPasses_, pass);
}

void SceneRenderer3D::SetShadowQuality(ShadowQuality quality) {
    if (quality == shadowQuality_) {
        return;
    }
    shadowQuality_ = quality;
    cascadeValid_.fill(false);
    temporalShadowPass_->InvalidateHistory();
    if (quality != ShadowQuality::Off) {
        if (shadowMap_->Resize(ShadowCascadeResolutions(quality))) {
            const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
                shadowMap_->CascadeSrv(0),
                shadowMap_->CascadeSrv(1),
                shadowMap_->CascadeSrv(2),
                shadowMap_->CascadeSrv(FarShadowSlot),
            };
            temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
            UpdateFrameDescriptorSets();
        }
    }
}

MeshHandle SceneRenderer3D::RegisterMesh(const Mesh3DData& data, bool generateLods) {
    return resources_->RegisterMesh(data, generateLods);
}

MeshHandle SceneRenderer3D::RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
    float baseMinScreenSize) {
    return resources_->RegisterMeshWithLods(baseMesh, extraLods, baseMinScreenSize);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    bool generateLods) {
    return resources_->RegisterSkinnedMesh(data, weights, generateLods);
}

MeshHandle SceneRenderer3D::RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
    std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize) {
    return resources_->RegisterSkinnedMeshWithLods(baseMesh, weights, extraLods, baseMinScreenSize);
}

bool SceneRenderer3D::UnregisterMesh(MeshHandle handle) {
    return resources_->UnregisterMesh(handle);
}

TextureHandle SceneRenderer3D::LoadTexture(std::string_view assetPath, bool srgb) {
    return resources_->LoadTexture(assetPath, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::LoadTextures(std::span<const std::string_view> assetPaths) {
    return resources_->LoadTextures(assetPaths);
}

std::vector<TextureHandle> SceneRenderer3D::UploadPreparedTextures(std::span<const PreparedTextureUpload> items) {
    return resources_->UploadPreparedTextures(items);
}

TextureHandle SceneRenderer3D::CreateTexture(std::uint16_t width, std::uint16_t height,
    std::span<const std::uint8_t> rgba, bool srgb) {
    return resources_->CreateTexture(width, height, rgba, srgb);
}

std::vector<TextureHandle> SceneRenderer3D::CreateTextures(std::span<const TextureCreateRequest3D> requests) {
    return resources_->CreateTextures(requests);
}

bool SceneRenderer3D::UnloadTexture(TextureHandle handle) {
    return resources_->UnloadTexture(handle);
}

void SceneRenderer3D::Warmup(WindowSize renderViewport, nri::Format swapChainFormat) {
    if (iblDirty_ || !ibl_->IsInitialized()) {
        const bool alreadyInitialized = ibl_->IsInitialized();
        if (alreadyInitialized) {
            gpu_.WaitIdle();
        }
        ibl_->Bake(atmosphere_, !alreadyInitialized);
        iblDirty_ = false;
    }

    if (renderViewport.width == 0 || renderViewport.height == 0) {
        return;
    }

    const bool postTargetsRecreated = postProcessPass_->Warmup(
        renderViewport, resources_->DefaultWhiteLinearSrv(), swapChainFormat, postProcess_, stylized_);
    const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
        shadowMap_->CascadeSrv(0),
        shadowMap_->CascadeSrv(1),
        shadowMap_->CascadeSrv(2),
        shadowMap_->CascadeSrv(FarShadowSlot),
    };
    const bool temporalTargetsRecreated =
        temporalShadowPass_->EnsureTargets(renderViewport, postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    if (postTargetsRecreated && !temporalTargetsRecreated) {
        temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    }
    if (postTargetsRecreated || temporalTargetsRecreated) {
        UpdateFrameDescriptorSets();
    }
}

void SceneRenderer3D::RenderOffscreenPasses(nri::CommandBuffer& commands, const Camera3D& camera, WindowSize viewport,
    const GlobalLight& light, std::span<const Object3D> objects, std::span<const LocalLight> localLights,
    std::span<const ParticleRenderData> particles, std::span<const Object3D> viewmodelObjects,
    const ViewmodelRenderSettings& viewmodelSettings, std::span<const ParticleRenderData> viewmodelParticles) {
    cameraRefs_.clear();
    cameraBatches_.clear();
    viewmodelRefs_.clear();
    viewmodelBatches_.clear();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].clear();
        cascadeBatches_[c].clear();
    }
    if (skinningPass_) {
        skinningPass_->ResetFrame();
    }
    frameRendered_ = false;
    lastStats_ = {};
    preparedFrameSlot_ = gpu_.FrameSlot();
    if (viewport.width == 0 || viewport.height == 0) {
        return;
    }

    if (iblDirty_ || !ibl_->IsInitialized()) {
        const bool alreadyInitialized = ibl_->IsInitialized();
        if (alreadyInitialized) {
            gpu_.WaitIdle();
        }
        ibl_->Bake(atmosphere_, !alreadyInitialized);
        iblDirty_ = false;
    }

    const bool postTargetsRecreated = postProcessPass_->EnsureTargets(viewport, resources_->DefaultWhiteLinearSrv());
    const std::array<nri::Descriptor*, ShadowMapCount> shadowSrvs{
        shadowMap_->CascadeSrv(0),
        shadowMap_->CascadeSrv(1),
        shadowMap_->CascadeSrv(2),
        shadowMap_->CascadeSrv(FarShadowSlot),
    };
    const bool temporalTargetsRecreated =
        temporalShadowPass_->EnsureTargets(viewport, postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    if (postTargetsRecreated && !temporalTargetsRecreated) {
        temporalShadowPass_->UpdateExternalDescriptors(postProcessPass_->HdrDepthMsaaSrv(), shadowSrvs);
    }
    if (postTargetsRecreated || temporalTargetsRecreated) {
        UpdateFrameDescriptorSets();
    }

    const auto& core = gpu_.Core();
    const float aspect = static_cast<float>(viewport.width) / static_cast<float>(viewport.height);
    const Mat4 view = camera.ViewMatrix();
    const Mat4 proj = camera.ProjectionMatrix(aspect);
    const Mat4 invProj = Mat4Inverse(proj);
    const Mat4 viewProj = proj * view;
    const Mat4 invViewProj = Mat4Inverse(viewProj);
    const FrustumPlanes cameraFrustum = ExtractFrustumPlanes(viewProj);
    const Vec3 normLightDir = Normalize(light.direction, {0.4f, -1.0f, 0.3f});

    // Keep parallel-transported shadow light basis smooth every frame as the sun orbits,
    // enabling texel snapping whenever the sun is stationary and disabling it while orbiting
    // so shadows glide continuously without discrete ticks or 1-texel snap jumps.
    constexpr float kSunStaticEpsilonSq = 1e-12f;
    const bool sunMoving = hasShadowLightBasis_ && (LengthSq(normLightDir - shadowLightDir_) > kSunStaticEpsilonSq);
    const bool shadowSunChanged = !hasShadowLightBasis_ || sunMoving;
    if (shadowSunChanged) {
        Vec3 rightVec{};
        if (!hasShadowLightBasis_) {
            rightVec = Cross(normLightDir, {0.0f, 1.0f, 0.0f});
            if (LengthSq(rightVec) <= 1e-8f) {
                rightVec = Cross(normLightDir, {0.0f, 0.0f, 1.0f});
            }
            hasShadowLightBasis_ = true;
        } else {
            const Quat deltaQ = QuatFromUnitVectors(shadowLightDir_, normLightDir);
            rightVec = QuatRotate(deltaQ, shadowLightRight_);
            rightVec = rightVec - normLightDir * Dot(rightVec, normLightDir);
        }
        shadowLightDir_ = normLightDir;
        shadowLightRight_ = Normalize(rightVec, {1.0f, 0.0f, 0.0f});
        shadowLightUp_ = Normalize(Cross(shadowLightRight_, shadowLightDir_), {0.0f, 1.0f, 0.0f});
    }

    const bool shadowsEnabled = (shadowQuality_ != ShadowQuality::Off);
    const std::array<std::uint32_t, ShadowMapCount> shadowSizes = shadowMap_->Sizes();
    CascadeResult cascades{};
    std::array<FrustumPlanes, ShadowMapCount> cascadeFrustums{};
    std::array<float, ShadowMapCount> cascadeMinCasterRadius{};
    std::uint8_t cascadeUpdateMask = 0;
    if (shadowsEnabled) {
        const Mat4 lightView = BuildLightViewMatrix(shadowLightRight_, shadowLightUp_, shadowLightDir_);
        cascades = ComputeCascades(camera, aspect, light, lightView, !sunMoving, shadowSizes);
        cascadeUpdateMask |= static_cast<std::uint8_t>(1u << 0);

        for (std::uint32_t c = 1; c < CascadeCount; ++c) {
            const bool scheduleDue = (c == 1u)
                ? ((shadowFrameIndex_ & 1ull) == 0ull)
                : ((shadowFrameIndex_ & 3ull) == 1ull);
            const Vec3 dc = cascades.centers[c] - cachedCascadeCenters_[c];
            const float maxShift = 0.15f * cascades.radii[c];
            const bool centerMovedTooFar = Dot(dc, dc) > (maxShift * maxShift);
            const bool radiusChanged = std::abs(cascades.radii[c] - cachedCascadeRadii_[c]) > (0.05f * cascades.radii[c]);
            if (!cascadeValid_[c] || shadowSunChanged || scheduleDue || centerMovedTooFar || radiusChanged) {
                cascadeUpdateMask |= static_cast<std::uint8_t>(1u << c);
            }
        }

        // Far Shadow Map (slot 3): cached across frames; refreshes only on init/resize, large camera travel
        // (>25% of far radius), instant sun jump, or every 4th frame (phase 2) during slow sun orbit.
        const Vec3 farDc = cascades.centers[FarShadowSlot] - cachedCascadeCenters_[FarShadowSlot];
        const float farMaxShift = 0.25f * cascades.radii[FarShadowSlot];
        const bool farMovedTooFar = Dot(farDc, farDc) > (farMaxShift * farMaxShift);
        const bool farRadiusChanged =
            std::abs(cascades.radii[FarShadowSlot] - cachedCascadeRadii_[FarShadowSlot]) >
            (0.05f * cascades.radii[FarShadowSlot]);
        const bool farSunRefresh = shadowSunChanged && (!sunMoving || (shadowFrameIndex_ & 3ull) == 2ull);
        if (!cascadeValid_[FarShadowSlot] || farSunRefresh || farMovedTooFar || farRadiusChanged) {
            cascadeUpdateMask |= static_cast<std::uint8_t>(1u << FarShadowSlot);
        }

        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((cascadeUpdateMask & (1u << c)) != 0u) {
                cachedCascadeViewProj_[c] = cascades.viewProj[c];
                cachedCascadeTexelSizes_[c] = cascades.texelWorldSizes[c];
                cachedCascadeCenters_[c] = cascades.centers[c];
                cachedCascadeRadii_[c] = cascades.radii[c];
                cascadeValid_[c] = true;
                cascadeFrustums[c] = ExtractFrustumPlanes(cachedCascadeViewProj_[c]);
            }
        }
        // Cull tiny sub-texel shadow casters in medium, far, and horizon shadow maps.
        cascadeMinCasterRadius[0] = 0.0f;
        cascadeMinCasterRadius[1] = cachedCascadeTexelSizes_[1] * 2.5f;
        cascadeMinCasterRadius[2] = cachedCascadeTexelSizes_[2] * 1.6f;
        cascadeMinCasterRadius[FarShadowSlot] = cachedCascadeTexelSizes_[FarShadowSlot] * 2.5f;
    }
    const Vec3 toLightDir = -normLightDir;

    // 1. Camera + per-cascade CSM frustum culling & direct upload into persistently mapped object buffer.
    const std::size_t maxTotalObjects = objects.size() + viewmodelObjects.size();
    if (maxTotalObjects > 0) {
        EnsureObjectBufferCapacity(static_cast<std::uint32_t>(maxTotalObjects));
    }
    auto* mappedObjects = reinterpret_cast<GpuObjectData*>(objectMapped_ + objectFrameStride_ * preparedFrameSlot_);

    const auto packObjectData = [&](const Object3D& obj, const Mat4& world, const Material* mat,
        const Shadow* shadow) noexcept -> GpuObjectData {
        const Illumination* illum = mat ? mat->GetExtension<Illumination>() : obj.GetExtension<Illumination>();
        const Color3f matColor = mat ? mat->baseColor : Color3f{1.0f, 1.0f, 1.0f};
        const Color3f finalColor{
            matColor.r * obj.colorTint.r,
            matColor.g * obj.colorTint.g,
            matColor.b * obj.colorTint.b,
        };

        const bool litEnabled = illum ? illum->enabled : true;
        const float metallic = illum ? illum->metallic : 0.0f;
        const float roughness = illum ? illum->roughness : 0.5f;
        const float ao = illum ? illum->ao : 1.0f;
        const float normalStrength = illum ? illum->normalStrength : 1.0f;
        const float emissive = illum ? illum->emissive : 0.0f;
        const float uvScale = illum ? illum->uvScale : 1.0f;
        const float slopeNormalStrength = illum ? illum->slopeNormalStrength : 1.0f;

        const std::uint32_t albedoIdx =
            illum ? resources_->ResolveTextureSlot(illum->albedoMap, DefaultAlbedoSlot) : DefaultAlbedoSlot;
        const std::uint32_t normalIdx =
            illum ? resources_->ResolveTextureSlot(illum->normalMap, DefaultNormalSlot) : DefaultNormalSlot;
        const std::uint32_t ormIdx =
            illum ? resources_->ResolveTextureSlot(illum->metallicRoughnessMap, DefaultOrmSlot) : DefaultOrmSlot;

        const bool slopeBlendEnabled = illum ? illum->slopeBlendEnabled : false;
        const std::uint32_t slopeAlbedoIdx =
            (illum && slopeBlendEnabled)
                ? resources_->ResolveTextureSlot(illum->slopeAlbedoMap, albedoIdx)
                : albedoIdx;
        const std::uint32_t slopeNormalIdx =
            (illum && slopeBlendEnabled)
                ? resources_->ResolveTextureSlot(illum->slopeNormalMap, normalIdx)
                : normalIdx;

        const bool receiveShadow = shadow ? shadow->receive : false;
        const float bias = shadow ? shadow->bias : 0.0008f;
        const float normalBias = shadow ? shadow->normalBias : 0.02f;
        const float strength = shadow ? shadow->strength : 0.85f;

        return {
            .world = world,
            .normalMatrix = obj.transform.NormalMatrix(),
            .baseColorAndLit = {finalColor.r, finalColor.g, finalColor.b, litEnabled ? 1.0f : 0.0f},
            .pbrParams = {metallic, roughness, ao, normalStrength},
            .shadowParams = {receiveShadow ? 1.0f : 0.0f, bias, normalBias, strength},
            .materialExtra = {emissive, uvScale, slopeNormalStrength, 0.0f},
            .textureIndices = {albedoIdx, normalIdx, ormIdx, 0u},
            .slopeBlendParams = {
                slopeBlendEnabled ? 1.0f : 0.0f,
                illum ? illum->slopeUvScale : 1.0f,
                illum ? illum->slopeStartCos : 0.965f,
                illum ? illum->slopeEndCos : 0.86f,
            },
            .slopeTextureIndices = {slopeAlbedoIdx, slopeNormalIdx, 0u, 0u},
        };
    };

    const float projScaleY = proj.cols[1].y * lodBias_;
    std::uint32_t activeObjectCount = 0;
    std::uint32_t visibleCount = 0;
    std::uint32_t renderedTriangles = 0;
    std::uint32_t shadowTriangles = 0;
    for (const Object3D& obj : objects) {
        const GpuMesh* mesh = resources_->FindMesh(obj.Mesh());
        if (!mesh) {
            throw std::runtime_error("3D object references an invalid or unregistered MeshHandle");
        }

        const float maxScale = std::max({std::abs(obj.transform.scale.x), std::abs(obj.transform.scale.y),
            std::abs(obj.transform.scale.z)});
        if (maxScale <= 1e-6f) {
            continue;
        }

        const SkinnedPose* skin = mesh->hasSkinning ? obj.GetExtension<SkinnedPose>() : nullptr;
        const bool useSkinning = mesh->hasSkinning && skin && skin->skinMatrices && skin->jointCount > 0;
        const Vec3 localCenter = (useSkinning && skin->boundingRadius > 0.0f)
            ? skin->boundingCenter
            : mesh->boundingCenter;
        const float localRadius = useSkinning
            ? (skin->boundingRadius > 0.0f ? skin->boundingRadius : mesh->boundingRadius * 1.5f)
            : mesh->boundingRadius;

        const Mat4 world = obj.transform.WorldMatrix();
        const Vec4 wc = world * Vec4{localCenter.x, localCenter.y, localCenter.z, 1.0f};
        const Vec3 worldCenter{wc.x, wc.y, wc.z};
        const float worldRadius = localRadius * maxScale;

        const bool visible = SphereIntersectsFrustum(cameraFrustum, worldCenter, worldRadius);

        const Material* mat = obj.material.get();
        const Shadow* shadow = mat ? mat->GetExtension<Shadow>() : obj.GetExtension<Shadow>();
        const bool castShadow = shadowsEnabled && shadow && shadow->cast;

        std::uint8_t cascadeMask = 0;
        if (castShadow) {
            for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
                if ((cascadeUpdateMask & (1u << c)) != 0u &&
                    worldRadius >= cascadeMinCasterRadius[c] &&
                    SphereIntersectsShadowFrustum(cascadeFrustums[c], worldCenter, worldRadius)) {
                    cascadeMask |= static_cast<std::uint8_t>(1u << c);
                }
            }
        }

        if (!visible && cascadeMask == 0) {
            continue;
        }

        std::uint32_t drawBaseVertex = mesh->baseVertex;
        if (useSkinning) {
            if (!skinningPass_) {
                skinningPass_ = std::make_unique<SkinningPass3D>(gpu_);
            }
            drawBaseVertex = skinningPass_->QueueSkinning(*mesh, skin->skinMatrices, skin->jointCount);
        }

        const std::uint32_t objIdx = activeObjectCount++;
        mappedObjects[objIdx] = packObjectData(obj, world, mat, shadow);

        std::uint32_t lodIdx = 0u;
        if (mesh->lodCount > 1u) {
            const float dist = std::max(Length(worldCenter - camera.position) - worldRadius * 0.5f, 0.01f);
            const float screenSize = (worldRadius * projScaleY) / dist;
            while (lodIdx + 1u < mesh->lodCount && screenSize < mesh->lods[lodIdx].minScreenSize) {
                ++lodIdx;
            }
        }

        if (visible) {
            ++visibleCount;
            const detail3d::MeshLodRange& camLod = mesh->lods[lodIdx];
            cameraRefs_.push_back({drawBaseVertex, camLod.baseIndex, camLod.indexCount, objIdx, useSkinning});
            renderedTriangles += camLod.indexCount / 3u;
        }
        const bool receiveShadow = shadow ? shadow->receive : false;
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((cascadeMask & (1u << c)) != 0u) {
                std::uint32_t shadowLodIdx = lodIdx;
                if (!receiveShadow && mesh->lodCount > 1u) {
                    if (c == FarShadowSlot) {
                        shadowLodIdx = mesh->lodCount - 1u;
                    } else if (c > 0u) {
                        shadowLodIdx = std::min(lodIdx + c, mesh->lodCount - 1u);
                    }
                }
                const detail3d::MeshLodRange& shadowLod = mesh->lods[shadowLodIdx];
                cascadeRefs_[c].push_back(
                    {drawBaseVertex, shadowLod.baseIndex, shadowLod.indexCount, objIdx, useSkinning});
                shadowTriangles += shadowLod.indexCount / 3u;
            }
        }
    }

    Mat4 vmProj = proj;
    Mat4 vmViewProj = viewProj;
    Mat4 vmInvViewProj = invViewProj;
    if (!viewmodelObjects.empty()) {
        const float vmNear = std::max(viewmodelSettings.nearPlane, 0.005f);
        const float vmFar = std::max(viewmodelSettings.farPlane, vmNear + 0.5f);
        const float vmFov = std::clamp(viewmodelSettings.fovYRadians, 0.25f, 2.2f);
        vmProj = Mat4PerspectiveRH_ZO(vmFov, aspect, vmNear, vmFar);
        vmViewProj = vmProj * view;
        vmInvViewProj = Mat4Inverse(vmViewProj);
        const FrustumPlanes vmFrustum = ExtractFrustumPlanes(vmViewProj);

        for (const Object3D& obj : viewmodelObjects) {
            const GpuMesh* mesh = resources_->FindMesh(obj.Mesh());
            if (!mesh) {
                throw std::runtime_error("3D viewmodel object references an invalid or unregistered MeshHandle");
            }

            const float maxScale = std::max({std::abs(obj.transform.scale.x), std::abs(obj.transform.scale.y),
                std::abs(obj.transform.scale.z)});
            if (maxScale <= 1e-6f) {
                continue;
            }

            const SkinnedPose* skin = mesh->hasSkinning ? obj.GetExtension<SkinnedPose>() : nullptr;
            const bool useSkinning = mesh->hasSkinning && skin && skin->skinMatrices && skin->jointCount > 0;
            const Vec3 localCenter = (useSkinning && skin->boundingRadius > 0.0f)
                ? skin->boundingCenter
                : mesh->boundingCenter;
            const float localRadius = useSkinning
                ? (skin->boundingRadius > 0.0f ? skin->boundingRadius : mesh->boundingRadius * 1.5f)
                : mesh->boundingRadius;

            const Mat4 world = obj.transform.WorldMatrix();
            const Vec4 wc = world * Vec4{localCenter.x, localCenter.y, localCenter.z, 1.0f};
            const Vec3 worldCenter{wc.x, wc.y, wc.z};
            const float worldRadius = localRadius * maxScale;
            if (!SphereIntersectsFrustum(vmFrustum, worldCenter, worldRadius)) {
                continue;
            }

            std::uint32_t drawBaseVertex = mesh->baseVertex;
            if (useSkinning) {
                if (!skinningPass_) {
                    skinningPass_ = std::make_unique<SkinningPass3D>(gpu_);
                }
                drawBaseVertex = skinningPass_->QueueSkinning(*mesh, skin->skinMatrices, skin->jointCount);
            }

            const Material* mat = obj.material.get();
            const Shadow* shadow = mat ? mat->GetExtension<Shadow>() : obj.GetExtension<Shadow>();
            const std::uint32_t objIdx = activeObjectCount++;
            mappedObjects[objIdx] = packObjectData(obj, world, mat, shadow);

            ++visibleCount;
            const detail3d::MeshLodRange& vmLod = mesh->lods[0];
            viewmodelRefs_.push_back({drawBaseVertex, vmLod.baseIndex, vmLod.indexCount, objIdx, useSkinning});
            renderedTriangles += vmLod.indexCount / 3u;
        }
    }

    // 2. Group per-pass refs by vertex source/mesh and write compact 4-byte instance indirection indices.
    std::size_t totalInstanceEntries = cameraRefs_.size() + viewmodelRefs_.size();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        totalInstanceEntries += cascadeRefs_[c].size();
    }
    if (totalInstanceEntries > 0) {
        EnsureInstanceIndexBufferCapacity(static_cast<std::uint32_t>(totalInstanceEntries));
    }
    auto* mappedIndices = reinterpret_cast<std::uint32_t*>(
        instanceIndexMapped_ + instanceIndexFrameStride_ * preparedFrameSlot_);
    std::uint32_t writeCursor = 0;

    const auto buildBatches = [&](std::vector<InstanceRef>& refs, std::vector<InstanceBatch>& outBatches) {
        if (refs.empty()) {
            return;
        }
        std::sort(refs.begin(), refs.end(), [](const InstanceRef& a, const InstanceRef& b) noexcept {
            if (a.isSkinned != b.isSkinned) {
                return !a.isSkinned;
            }
            if (a.baseIndex != b.baseIndex) {
                return a.baseIndex < b.baseIndex;
            }
            if (a.baseVertex != b.baseVertex) {
                return a.baseVertex < b.baseVertex;
            }
            return a.indexCount < b.indexCount;
        });
        std::size_t i = 0;
        while (i < refs.size()) {
            const InstanceRef& key = refs[i];
            const std::uint32_t batchStart = writeCursor;
            while (i < refs.size() && refs[i].isSkinned == key.isSkinned && refs[i].baseVertex == key.baseVertex &&
                refs[i].baseIndex == key.baseIndex && refs[i].indexCount == key.indexCount) {
                mappedIndices[writeCursor++] = refs[i].objectIndex;
                ++i;
            }
            outBatches.push_back({
                key.baseVertex,
                key.baseIndex,
                key.indexCount,
                batchStart,
                writeCursor - batchStart,
                key.isSkinned,
            });
        }
    };

    buildBatches(cameraRefs_, cameraBatches_);
    buildBatches(viewmodelRefs_, viewmodelBatches_);
    std::uint32_t totalShadowDraws = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        buildBatches(cascadeRefs_[c], cascadeBatches_[c]);
        totalShadowDraws += static_cast<std::uint32_t>(cascadeBatches_[c].size());
    }

    // 3. Upload LocalLights into persistently mapped structured buffer.
    const auto lightCount = static_cast<std::uint32_t>(std::min<std::size_t>(localLights.size(), MaxLocalLights));
    if (lightCount > 0) {
        auto* mappedLights = reinterpret_cast<GpuLocalLight*>(
            localLightMapped_ + localLightFrameStride_ * preparedFrameSlot_);
        for (std::uint32_t i = 0; i < lightCount; ++i) {
            const LocalLight& l = localLights[i];
            const Vec3 dir = Normalize(l.direction, {0.0f, -1.0f, 0.0f});
            const float cosInner = std::cos(std::min(l.innerConeRadians, l.outerConeRadians));
            const float cosOuter = std::cos(std::max(l.innerConeRadians, l.outerConeRadians));
            mappedLights[i] = {
                .positionAndRange = {l.position.x, l.position.y, l.position.z, l.range},
                .colorAndPower = {l.color.r, l.color.g, l.color.b, l.intensity},
                .dirAndType = {dir.x, dir.y, dir.z, l.type == LightType::Spot ? 1.0f : 0.0f},
                .coneParams = {cosInner, cosOuter, 0.0f, 0.0f},
            };
        }
    }

    // 4. Upload SceneConstants into persistently mapped constant buffer.
    {
        GpuSceneConstants sceneData{};
        sceneData.view = view;
        sceneData.viewProj = viewProj;
        sceneData.invViewProj = invViewProj;
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            sceneData.cascadeViewProj[c] = cachedCascadeViewProj_[c];
        }
        if (shadowsEnabled) {
            sceneData.cascadeSplits = {
                cascades.splits[0],
                cascades.splits[1],
                cascades.splits[2],
                0.0f,
            };
            sceneData.cascadeTexelSizes = {
                cachedCascadeTexelSizes_[0],
                cachedCascadeTexelSizes_[1],
                cachedCascadeTexelSizes_[2],
                0.0f,
            };
            sceneData.cascadeInvSizes = {
                1.0f / static_cast<float>(shadowSizes[0]),
                1.0f / static_cast<float>(shadowSizes[1]),
                1.0f / static_cast<float>(shadowSizes[2]),
                cascades.cascade0ZSpan,
            };
            sceneData.farShadowParams = {
                cachedCascadeTexelSizes_[FarShadowSlot],
                1.0f / static_cast<float>(shadowSizes[FarShadowSlot]),
                cascades.farMaxDistance,
                1.0f,
            };
        } else {
            sceneData.cascadeSplits = {0.0f, 0.0f, 0.0f, 0.0f};
            sceneData.cascadeTexelSizes = {0.0f, 0.0f, 0.0f, 0.0f};
            sceneData.cascadeInvSizes = {0.0f, 0.0f, 0.0f, 0.0f};
            sceneData.farShadowParams = {0.0f, 0.0f, 0.0f, 0.0f};
        }
        sceneData.cameraPosAndLightCount = {
            camera.position.x, camera.position.y, camera.position.z, static_cast<float>(lightCount)};
        sceneData.lightDirAndPower = {toLightDir.x, toLightDir.y, toLightDir.z, light.intensity};
        sceneData.lightColorAndSunPower = {light.color.r, light.color.g, light.color.b, atmosphere_.sunDiscIntensity};
        sceneData.iblParams = {
            light.iblIntensity,
            static_cast<float>(PrefilterMipCount - 1u),
            atmosphere_.sunDiscRadius,
            atmosphere_.fogStart,
        };
        sceneData.skyZenithAndFogDensity = {
            atmosphere_.skyZenithColor.r, atmosphere_.skyZenithColor.g, atmosphere_.skyZenithColor.b,
            atmosphere_.fogDensity};
        sceneData.skyHorizonAndInvW = {
            atmosphere_.skyHorizonColor.r, atmosphere_.skyHorizonColor.g, atmosphere_.skyHorizonColor.b,
            1.0f / static_cast<float>(viewport.width)};
        sceneData.groundHorizonAndInvH = {
            atmosphere_.groundHorizonColor.r, atmosphere_.groundHorizonColor.g, atmosphere_.groundHorizonColor.b,
            1.0f / static_cast<float>(viewport.height)};
        const bool celActive = stylized_.IsCelShadingActive();
        const bool hatchActive = stylized_.IsHatchingActive();
        sceneData.featureFlags = {
            ssao_.enabled ? 1.0f : 0.0f,
            celActive ? 1.0f : 0.0f,
            atmosphere_.cloudCoverage,
            atmosphere_.cloudScale,
        };
        sceneData.celBands = {
            stylized_.cel.shadowThreshold,
            stylized_.cel.midThreshold,
            stylized_.cel.bandSoftness,
            stylized_.cel.shadowTintStrength,
        };
        sceneData.celShadowTintAndSpec = {
            stylized_.cel.shadowTint.r,
            stylized_.cel.shadowTint.g,
            stylized_.cel.shadowTint.b,
            stylized_.cel.specularThreshold,
        };
        sceneData.celSpecRimHatch = {
            stylized_.cel.specularIntensity,
            stylized_.cel.rimIntensity,
            stylized_.cel.rimPower,
            hatchActive ? stylized_.hatching.intensity : 0.0f,
        };
        sceneData.celRimColorAndHatchScale = {
            stylized_.cel.rimColor.r,
            stylized_.cel.rimColor.g,
            stylized_.cel.rimColor.b,
            stylized_.hatching.scale,
        };
#ifndef NDEBUG
        const float debugViewFloat = static_cast<float>(debugView_);
#else
        constexpr float debugViewFloat = 0.0f;
#endif
        sceneData.cloudColorAndPad = {
            atmosphere_.cloudColor.r,
            atmosphere_.cloudColor.g,
            atmosphere_.cloudColor.b,
            debugViewFloat,
        };
        sceneData.cloudShadowColorAndPad = {
            atmosphere_.cloudShadowColor.r,
            atmosphere_.cloudShadowColor.g,
            atmosphere_.cloudShadowColor.b,
            0.0f,
        };
        sceneData.fogColorAndWeight = {
            atmosphere_.fogColor.r,
            atmosphere_.fogColor.g,
            atmosphere_.fogColor.b,
            atmosphere_.fogColorWeight,
        };
        sceneData.fogRangeAndHeight = {
            atmosphere_.fogEnd,
            atmosphere_.fogMaxOpacity,
            atmosphere_.fogHeightBase,
            atmosphere_.fogHeightFalloff,
        };
        sceneData.fogExtraParams = {
            atmosphere_.fogHeightDensity,
            atmosphere_.fogSunScatter,
            atmosphere_.fogHorizonHeight,
            0.0f,
        };

        std::memcpy(sceneConstantMapped_ + sceneConstantStride_ * preparedFrameSlot_, &sceneData,
            sizeof(GpuSceneConstants));

        if (!viewmodelBatches_.empty()) {
            GpuSceneConstants vmSceneData = sceneData;
            vmSceneData.viewProj = vmViewProj;
            vmSceneData.invViewProj = vmInvViewProj;
            vmSceneData.featureFlags.x = 0.0f; // Disable world-depth SSAO on viewmodel.
            vmSceneData.cascadeSplits.w = 1.0f; // Bypass world-depth temporal shadow buffer.
            vmSceneData.skyZenithAndFogDensity.w = 0.0f;
            vmSceneData.fogRangeAndHeight.y = 0.0f;
            std::memcpy(sceneConstantMapped_ + sceneConstantStride_ * (GpuContext::FramesInFlight + preparedFrameSlot_),
                &vmSceneData, sizeof(GpuSceneConstants));
        }
    }

    const HdrPassContext hdrCtx{
        .frameSlot = preparedFrameSlot_,
        .viewport = viewport,
        .camera = &camera,
        .view = view,
        .proj = proj,
        .viewProj = viewProj,
        .viewmodelProj = vmProj,
        .viewmodelViewProj = vmViewProj,
        .light = &light,
        .atmosphere = &atmosphere_,
        .celEnabled = stylized_.IsCelShadingActive(),
        .hasViewmodel = !viewmodelBatches_.empty(),
    };
    for (IHdrRenderPass3D* pass : customHdrPasses_) {
        pass->PrepareFrame(hdrCtx);
    }
    particlePass_->PrepareFrame(preparedFrameSlot_, camera, viewProj, atmosphere_, *resources_, particles);
    if (!viewmodelParticles.empty()) {
        Camera3D vmCamera = camera;
        vmCamera.fovYRadians = viewmodelSettings.fovYRadians > 0.05f ? viewmodelSettings.fovYRadians : camera.fovYRadians;
        vmCamera.nearPlane = std::max(viewmodelSettings.nearPlane, 0.005f);
        vmCamera.farPlane = std::max(viewmodelSettings.farPlane, vmCamera.nearPlane + 1.0f);
        AtmosphereSettings vmAtmo = atmosphere_;
        vmAtmo.fogDensity = 0.0f;
        viewmodelParticlePass_->PrepareFrame(preparedFrameSlot_, vmCamera, vmViewProj, vmAtmo, *resources_,
            viewmodelParticles);
    } else {
        viewmodelParticlePass_->PrepareFrame(preparedFrameSlot_, camera, vmViewProj, atmosphere_, *resources_, {});
    }

    lastStats_ = {
        .totalObjects = static_cast<std::uint32_t>(objects.size() + viewmodelObjects.size()),
        .visibleObjects = visibleCount,
        .instancedDrawCalls = static_cast<std::uint32_t>(cameraBatches_.size() + viewmodelBatches_.size()),
        .shadowDrawCalls = totalShadowDraws,
        .renderedTriangles = renderedTriangles,
        .shadowTriangles = shadowTriangles,
        .localLightCount = lightCount,
        .particleCount = particlePass_->ActiveCount() + viewmodelParticlePass_->ActiveCount(),
        .skinnedDispatches = skinningPass_ ? skinningPass_->DispatchedMeshCount() : 0u,
        .skinnedVertices = skinningPass_ ? skinningPass_->DispatchedVertexCount() : 0u,
    };

    // =========================================================================
    // Pass 0: GPU Compute Skinning (runs once per frame for all geometry passes)
    // =========================================================================
    if (skinningPass_) {
        skinningPass_->UploadAndDispatch(commands, preparedFrameSlot_, *resources_);
    }

    const nri::VertexBufferDesc staticVb{.buffer = resources_->VertexBuffer(), .offset = 0, .stride = sizeof(Vertex3D)};
    const nri::VertexBufferDesc skinnedVb{
        .buffer = skinningPass_ ? skinningPass_->OutputVertexBuffer(preparedFrameSlot_) : nullptr,
        .offset = 0,
        .stride = sizeof(Vertex3D),
    };
    nri::Buffer* ib = resources_->IndexBuffer();

    const auto drawBatches = [&](std::span<const InstanceBatch> batches, std::uint32_t cascadeIndex) {
        core.CmdSetIndexBuffer(commands, *ib, 0, nri::IndexType::UINT32);
        bool vbBound = false;
        bool currentSkinned = false;
        for (const InstanceBatch& batch : batches) {
            if (!vbBound || batch.isSkinned != currentSkinned) {
                const nri::VertexBufferDesc& vbDesc = batch.isSkinned ? skinnedVb : staticVb;
                core.CmdSetVertexBuffers(commands, 0, &vbDesc, 1);
                vbBound = true;
                currentSkinned = batch.isSkinned;
            }
            const DrawRootConstants rc{batch.baseInstance, cascadeIndex};
            core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rc, .size = sizeof(rc)});
            core.CmdDrawIndexed(commands, {
                .indexNum = batch.indexCount,
                .instanceNum = batch.instanceCount,
                .baseIndex = batch.baseIndex,
                .baseVertex = static_cast<std::int32_t>(batch.baseVertex),
            });
        }
    };

    // =========================================================================
    // Pass 1: 3-Cascade CSM + Cached Far Shadow Map (D16_UNORM Depth-Only)
    // =========================================================================
    if (shadowsEnabled && cascadeUpdateMask != 0u) {
        shadowMap_->BeginCascades(commands, cascadeUpdateMask);
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((cascadeUpdateMask & (1u << c)) == 0u) {
                continue;
            }
            shadowMap_->BeginCascadePass(commands, c);
            if (!cascadeBatches_[c].empty()) {
                core.CmdSetDescriptorPool(commands, *pool_);
                core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
                core.CmdSetPipeline(commands, *shadowPipeline_);
                core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = shadowSets_[preparedFrameSlot_]});
                drawBatches(cascadeBatches_[c], c);
            }
            shadowMap_->EndCascadePass(commands);
        }
        shadowMap_->EndCascades(commands, cascadeUpdateMask);
        ++shadowFrameIndex_;
    } else {
        shadowMap_->EnsureShaderReadState(commands);
    }

    const bool celActive = stylized_.IsCelShadingActive();
#ifndef NDEBUG
    const bool writeOutlines = stylized_.IsOutlineActive() && (debugView_ == DebugViewMode::Final);
#else
    const bool writeOutlines = stylized_.IsOutlineActive();
#endif
    if (writeOutlines) {
        postProcessPass_->EnsureStylizedNormalTarget();
    }

    // =========================================================================
    // Pass 2: 4x MSAA Depth (+ optional View-Normal) Pre-pass (Early-Z + SSAO/Outlines)
    // =========================================================================
    {
        postProcessPass_->TransitionDepthForPrepass(commands, writeOutlines);

        nri::AttachmentDesc normalColor{};
        normalColor.descriptor = postProcessPass_->NormalMsaaRtv();
        normalColor.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
        normalColor.loadOp = nri::LoadOp::CLEAR;
        normalColor.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc depthPass{};
        if (writeOutlines) {
            depthPass.colors = &normalColor;
            depthPass.colorNum = 1;
        }
        depthPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
        depthPass.depth.clearValue.depthStencil.depth = 1.0f;
        depthPass.depth.loadOp = nri::LoadOp::CLEAR;
        depthPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, depthPass);

        const nri::Viewport vp{
            .width = static_cast<float>(viewport.width),
            .height = static_cast<float>(viewport.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(viewport.width),
            .height = static_cast<nri::Dim_t>(viewport.height),
        };
        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);

        if (!cameraBatches_.empty()) {
            core.CmdSetDescriptorPool(commands, *pool_);
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
            core.CmdSetPipeline(commands, writeOutlines ? *depthNormalPrepassPipeline_ : *depthPrepassPipeline_);
            core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = shadowSets_[preparedFrameSlot_]});
            drawBatches(cameraBatches_, 0u);
        }

        core.CmdEndRendering(commands);
    }

    // =========================================================================
    // Pass 3: Half-Res SSAO + Separable Bilateral Blur (skipped when disabled)
    // =========================================================================
    postProcessPass_->ExecuteSsao(commands, preparedFrameSlot_, proj, invProj, ssao_);

    // =========================================================================
    // Pass 3b: Full-Res Screen-Space Temporal Shadow Filtering (Raw + Resolve)
    // =========================================================================
    if (shadowsEnabled) {
        postProcessPass_->EnsureDepthInShaderRead(commands);
        TemporalShadowInput tsInput{};
        tsInput.view = view;
        tsInput.invView = Mat4Inverse(view);
        tsInput.proj = proj;
        tsInput.viewProj = viewProj;
        tsInput.cascadeViewProj = cachedCascadeViewProj_;
        tsInput.cascadeSplits = {
            cascades.splits[0],
            cascades.splits[1],
            cascades.splits[2],
            0.0f,
        };
        tsInput.cascadeTexelSizes = {
            cachedCascadeTexelSizes_[0],
            cachedCascadeTexelSizes_[1],
            cachedCascadeTexelSizes_[2],
            0.0f,
        };
        tsInput.cascadeInvSizes = {
            1.0f / static_cast<float>(shadowSizes[0]),
            1.0f / static_cast<float>(shadowSizes[1]),
            1.0f / static_cast<float>(shadowSizes[2]),
            cascades.cascade0ZSpan,
        };
        tsInput.farShadowParams = {
            cachedCascadeTexelSizes_[FarShadowSlot],
            1.0f / static_cast<float>(shadowSizes[FarShadowSlot]),
            cascades.farMaxDistance,
            1.0f,
        };
        tsInput.toLightDir = toLightDir;
        tsInput.cameraPos = camera.position;
        tsInput.sunMoving = sunMoving;
        temporalShadowPass_->Execute(commands, preparedFrameSlot_, msaaSamples_ == 1, tsInput);
    } else {
        temporalShadowPass_->EnsureShaderReadState(commands);
    }

    // =========================================================================
    // Pass 4: HDR 4x MSAA PBR + LocalLights + SSAO + Skybox (+ Debug Wireframe)
    // =========================================================================
    {
        postProcessPass_->TransitionForHdrPass(commands);

        nri::AttachmentDesc hdrColor{};
        hdrColor.descriptor = postProcessPass_->HdrMsaaRtv();
        hdrColor.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
        hdrColor.loadOp = nri::LoadOp::CLEAR;
        hdrColor.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc hdrPass{};
        hdrPass.colors = &hdrColor;
        hdrPass.colorNum = 1;
        hdrPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
        hdrPass.depth.loadOp = nri::LoadOp::LOAD;
        hdrPass.depth.storeOp = nri::StoreOp::STORE;
        core.CmdBeginRendering(commands, hdrPass);

        const nri::Viewport vp{
            .width = static_cast<float>(viewport.width),
            .height = static_cast<float>(viewport.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(viewport.width),
            .height = static_cast<nri::Dim_t>(viewport.height),
        };
        core.CmdSetViewports(commands, &vp, 1);
        core.CmdSetScissors(commands, &scissor, 1);

        core.CmdSetDescriptorPool(commands, *pool_);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *mainLayout_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = mainSets_[preparedFrameSlot_]});
        core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = materialTextureSet_});

        if (!cameraBatches_.empty()) {
            core.CmdSetPipeline(commands, celActive ? *celPipeline_ : *mainPipeline_);
            drawBatches(cameraBatches_, 0u);
        }

        core.CmdSetPipeline(commands, *skyboxPipeline_);
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});

#ifndef NDEBUG
        if (debugWireframe_ && !cameraBatches_.empty()) {
            core.CmdSetPipeline(commands, *wireframePipeline_);
            drawBatches(cameraBatches_, 0u);
        }
#endif

        if (!customHdrPasses_.empty()) {
            for (IHdrRenderPass3D* pass : customHdrPasses_) {
                pass->DrawHdr(commands, hdrCtx);
            }
            core.CmdSetDescriptorPool(commands, *pool_);
        }
        particlePass_->Draw(commands, preparedFrameSlot_);

        core.CmdEndRendering(commands);
    }

    // =========================================================================
    // Pass 4b & 4c: Dedicated First-Person Viewmodel Depth Pre-pass + HDR Pass
    // =========================================================================
    if (!viewmodelBatches_.empty()) {
        const nri::Viewport vp{
            .width = static_cast<float>(viewport.width),
            .height = static_cast<float>(viewport.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(viewport.width),
            .height = static_cast<nri::Dim_t>(viewport.height),
        };

        // Pass 4b: Clear depth to 1.0 (preserving existing HDR color & world view-normals)
        {
            postProcessPass_->TransitionForViewmodelPrepass(commands);

            nri::AttachmentDesc normalColor{};
            normalColor.descriptor = postProcessPass_->NormalMsaaRtv();
            normalColor.loadOp = nri::LoadOp::LOAD;
            normalColor.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc vmDepthPass{};
            if (writeOutlines) {
                vmDepthPass.colors = &normalColor;
                vmDepthPass.colorNum = 1;
            }
            vmDepthPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
            vmDepthPass.depth.clearValue.depthStencil.depth = 1.0f;
            vmDepthPass.depth.loadOp = nri::LoadOp::CLEAR;
            vmDepthPass.depth.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, vmDepthPass);

            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetDescriptorPool(commands, *pool_);
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *shadowLayout_);
            core.CmdSetPipeline(commands, writeOutlines ? *depthNormalPrepassPipeline_ : *depthPrepassPipeline_);
            core.CmdSetDescriptorSet(commands,
                {.setIndex = 0, .descriptorSet = viewmodelShadowSets_[preparedFrameSlot_]});
            drawBatches(viewmodelBatches_, 0u);

            core.CmdEndRendering(commands);
        }

        // Pass 4c: Viewmodel HDR PBR / Cel-Shading (+ Debug Wireframe)
        {
            postProcessPass_->TransitionForViewmodelHdr(commands);

            nri::AttachmentDesc hdrColor{};
            hdrColor.descriptor = postProcessPass_->HdrMsaaRtv();
            hdrColor.loadOp = nri::LoadOp::LOAD;
            hdrColor.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc vmHdrPass{};
            vmHdrPass.colors = &hdrColor;
            vmHdrPass.colorNum = 1;
            vmHdrPass.depth.descriptor = postProcessPass_->HdrDepthMsaaDsv();
            vmHdrPass.depth.loadOp = nri::LoadOp::LOAD;
            vmHdrPass.depth.storeOp = nri::StoreOp::STORE;
            core.CmdBeginRendering(commands, vmHdrPass);

            core.CmdSetViewports(commands, &vp, 1);
            core.CmdSetScissors(commands, &scissor, 1);
            core.CmdSetDescriptorPool(commands, *pool_);
            core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *mainLayout_);
            core.CmdSetDescriptorSet(commands,
                {.setIndex = 0, .descriptorSet = viewmodelMainSets_[preparedFrameSlot_]});
            core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = materialTextureSet_});
            core.CmdSetPipeline(commands, celActive ? *celPipeline_ : *mainPipeline_);
            drawBatches(viewmodelBatches_, 0u);

#ifndef NDEBUG
            if (debugWireframe_) {
                core.CmdSetPipeline(commands, *wireframePipeline_);
                drawBatches(viewmodelBatches_, 0u);
            }
#endif

            if (!customHdrPasses_.empty()) {
                HdrPassContext vmHdrCtx = hdrCtx;
                vmHdrCtx.proj = vmProj;
                vmHdrCtx.viewProj = vmViewProj;
                for (IHdrRenderPass3D* pass : customHdrPasses_) {
                    pass->DrawViewmodelHdr(commands, vmHdrCtx);
                }
                core.CmdSetDescriptorPool(commands, *pool_);
            }
            viewmodelParticlePass_->Draw(commands, preparedFrameSlot_);

            core.CmdEndRendering(commands);
        }
    }

    // =========================================================================
    // Pass 5, 6, 7: Optional Karis Resolve + Bloom + ToneMap/Stylized Outlines
    // =========================================================================
    postProcessPass_->ExecuteResolveAndBloom(commands, preparedFrameSlot_, proj, atmosphere_, postProcess_, stylized_,
        writeOutlines);
    frameRendered_ = true;
}

void SceneRenderer3D::Draw(nri::CommandBuffer& commands, nri::Format colorFormat) {
    if (!frameRendered_) {
        return;
    }
    postProcessPass_->DrawComposite(commands, preparedFrameSlot_, colorFormat);
}

} // namespace gck
