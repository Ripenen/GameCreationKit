#include "mid/renderer3d/ParticleRenderer3D.hpp"

#include <ParticlePS.hpp>
#include <ParticleVS.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace gck::detail3d {
namespace {

float SrgbToLinearFloat(float srgb) noexcept {
    const float c = std::max(srgb, 0.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

GpuParticleData PackParticle(const ParticleRenderData& p, const ResourceStore3D& resources) noexcept {
    const std::uint32_t textureSlot =
        p.texture.IsValid() ? resources.ResolveTextureSlot(p.texture, 0xFFFFFFFFu) : 0xFFFFFFFFu;
    return {
        .posAndSize = {p.position.x, p.position.y, p.position.z, p.size},
        .velAndRotation = {p.velocity.x, p.velocity.y, p.velocity.z, p.rotation},
        .color = {p.color.r, p.color.g, p.color.b, p.color.a},
        .visualParams = {
            p.velocityStretch,
            p.softness,
            p.normalizedAge,
            static_cast<float>(static_cast<std::uint32_t>(p.shape)),
        },
        .textureGrid = {
            textureSlot,
            std::max<std::uint32_t>(p.flipbookCols, 1u),
            std::max<std::uint32_t>(p.flipbookRows, 1u),
            static_cast<std::uint32_t>(p.blendMode),
        },
    };
}

} // namespace

ParticleRenderer3D::ParticleRenderer3D(GpuContext& gpu, nri::DescriptorPool* sharedPool,
    nri::DescriptorSet* materialTextureSet)
    : gpu_(gpu), materialTextureSet_(materialTextureSet) {
    alphaRefs_.reserve(512);
    additiveIndices_.reserve(512);
    CreateLayouts(sharedPool);
    CreatePipelines();
    CreateConstantBuffer();
    EnsureParticleBufferCapacity(512);
}

ParticleRenderer3D::~ParticleRenderer3D() {
    const auto& core = gpu_.Core();
    if (particleMapped_ && particleBuffer_) {
        core.UnmapBuffer(*particleBuffer_);
        particleMapped_ = nullptr;
    }
    if (constantMapped_ && constantBuffer_) {
        core.UnmapBuffer(*constantBuffer_);
        constantMapped_ = nullptr;
    }
}

void ParticleRenderer3D::CreateLayouts(nri::DescriptorPool* sharedPool) {
    const auto& core = gpu_.Core();

    const nri::DescriptorRangeDesc set0Ranges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
    };
    const nri::DescriptorRangeDesc set1Range{
        0, MaxMaterialTextures, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER,
        nri::DescriptorRangeBits::ARRAY,
    };
    const nri::DescriptorSetDesc setsDesc[] = {
        {0, set0Ranges, 2},
        {2, &set1Range, 1},
    };
    const nri::RootConstantDesc rootConst{0, sizeof(std::uint32_t), nri::StageBits::VERTEX_SHADER};

    nri::RootSamplerDesc linearClamp{};
    linearClamp.registerIndex = 0;
    linearClamp.shaderStages = nri::StageBits::FRAGMENT_SHADER;
    linearClamp.desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    linearClamp.desc.addressModes = {
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE,
    };
    linearClamp.desc.mipMax = 16.0f;

    const nri::PipelineLayoutDesc layoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &rootConst,
        .rootConstantNum = 1,
        .rootSamplers = &linearClamp,
        .rootSamplerNum = 1,
        .descriptorSets = setsDesc,
        .descriptorSetNum = 2,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, particleLayout_.Out(core)),
        "Create 3D particle pipeline layout");

    CheckNri(core.AllocateDescriptorSets(*sharedPool, *particleLayout_, 0, particleSets_.data(),
        GpuContext::FramesInFlight, 0), "Allocate 3D particle descriptor sets");
}

void ParticleRenderer3D::CreatePipelines() {
    const auto& core = gpu_.Core();
    alphaPipeline_.Reset();
    additivePipeline_.Reset();

    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, ParticleVS, sizeof(ParticleVS)},
        {nri::StageBits::FRAGMENT_SHADER, ParticlePS, sizeof(ParticlePS)},
    };
    const nri::MultisampleDesc multisample{.sampleMask = nri::ALL, .sampleNum = msaaSamples_};

    const auto createBlendPipeline = [&](nri::BlendDesc colorBlend, nri::BlendDesc alphaBlend,
        const char* label, NriPipeline& outPipeline) {
        const nri::ColorAttachmentDesc color{
            .format = HdrFormat,
            .colorBlend = colorBlend,
            .alphaBlend = alphaBlend,
            .colorWriteMask = nri::ColorWriteBits::RGBA,
            .blendEnabled = true,
        };
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = particleLayout_.Get(),
            .vertexInput = nullptr,
            .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
            .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
            .multisample = msaaSamples_ > 1 ? &multisample : nullptr,
            .outputMerger = {
                .colors = &color,
                .colorNum = 1,
                .depth = {.compareOp = nri::CompareOp::LESS_EQUAL, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, outPipeline.Out(core)), label);
    };

    createBlendPipeline(
        {nri::BlendFactor::SRC_ALPHA, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        {nri::BlendFactor::ONE, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        "Create 3D alpha particle pipeline", alphaPipeline_);
    createBlendPipeline(
        {nri::BlendFactor::SRC_ALPHA, nri::BlendFactor::ONE, nri::BlendOp::ADD},
        {nri::BlendFactor::ZERO, nri::BlendFactor::ONE, nri::BlendOp::ADD},
        "Create 3D additive particle pipeline", additivePipeline_);
}

void ParticleRenderer3D::SetMsaaSamples(std::uint8_t samples) {
    if (samples == msaaSamples_) {
        return;
    }
    msaaSamples_ = samples;
    CreatePipelines();
}

void ParticleRenderer3D::CreateConstantBuffer() {
    const auto& core = gpu_.Core();
    const auto cbAlign =
        std::max<std::uint64_t>(256, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.constantBufferOffset);
    constantStride_ = AlignUp(sizeof(GpuParticleConstants), cbAlign);
    const std::uint64_t totalBytes = constantStride_ * GpuContext::FramesInFlight;

    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = totalBytes, .usage = nri::BufferUsageBits::CONSTANT}, constantBuffer_.Out(core)),
        "Create 3D particle constant buffer");
    constantMapped_ = static_cast<std::uint8_t*>(core.MapBuffer(*constantBuffer_, 0, totalBytes));
    if (!constantMapped_) {
        throw std::runtime_error("Could not persistently map 3D particle constant buffer");
    }

    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        CheckNri(core.CreateBufferView({
            .buffer = constantBuffer_.Get(),
            .type = nri::BufferView::CONSTANT_BUFFER,
            .offset = constantStride_ * i,
            .size = constantStride_,
        }, constantViews_[i].Out(core)), "Create 3D particle constant buffer view");
    }
}

void ParticleRenderer3D::EnsureParticleBufferCapacity(std::uint32_t requiredParticles) {
    if (requiredParticles <= particleCapacity_) {
        return;
    }

    std::uint32_t newCapacity = particleCapacity_ ? particleCapacity_ : 512;
    while (newCapacity < requiredParticles) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredParticles;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    if (particleBuffer_) {
        gpu_.WaitIdle();
    }

    const std::uint64_t srvAlign = std::max<std::uint64_t>(
        1, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.bufferShaderResourceOffset);
    const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(GpuParticleData), srvAlign);
    const std::uint64_t newFrameStride = AlignUp(
        static_cast<std::uint64_t>(newCapacity) * sizeof(GpuParticleData), frameAlign);
    const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalBytes,
            .structureStride = sizeof(GpuParticleData),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create 3D particle structured buffer");

    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not persistently map 3D particle buffer");
    }

    std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
    try {
        for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
            CheckNri(core.CreateBufferView({
                .buffer = newBuffer.Get(),
                .type = nri::BufferView::STRUCTURED_BUFFER,
                .offset = newFrameStride * i,
                .size = static_cast<std::uint64_t>(newCapacity) * sizeof(GpuParticleData),
                .structureStride = sizeof(GpuParticleData),
            }, newViews[i].Out(core)), "Create 3D particle structured buffer view");
        }
    } catch (...) {
        core.UnmapBuffer(*newBuffer);
        throw;
    }

    if (particleMapped_ && particleBuffer_) {
        core.UnmapBuffer(*particleBuffer_);
        particleMapped_ = nullptr;
    }
    particleViews_ = std::move(newViews);
    particleBuffer_ = std::move(newBuffer);
    particleMapped_ = newMapped;
    particleCapacity_ = newCapacity;
    particleFrameStride_ = newFrameStride;
    UpdateDescriptors();
}

void ParticleRenderer3D::UpdateDescriptors() {
    if (!constantViews_[0] || !particleViews_[0]) {
        return;
    }
    const auto& core = gpu_.Core();
    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        const nri::Descriptor* cbView = constantViews_[i].Get();
        const nri::Descriptor* sbView = particleViews_[i].Get();
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = particleSets_[i], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
            {.descriptorSet = particleSets_[i], .rangeIndex = 1, .descriptors = &sbView, .descriptorNum = 1},
        };
        core.UpdateDescriptorRanges(updates, 2);
    }
}

void ParticleRenderer3D::PrepareFrame(std::uint32_t frameSlot, const Camera3D& camera, const Mat4& viewProj,
    const AtmosphereSettings& atmosphere, const ResourceStore3D& resources,
    std::span<const ParticleRenderData> particles) {
    alphaRefs_.clear();
    additiveIndices_.clear();
    alphaCount_ = 0;
    additiveCount_ = 0;

    if (particles.empty()) {
        return;
    }

    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(particles.size()); ++i) {
        const ParticleRenderData& p = particles[i];
        if (p.size <= 0.0f || p.color.a <= 0.0f) {
            continue;
        }
        if (p.blendMode == ParticleBlendMode::Alpha) {
            alphaRefs_.push_back({i, LengthSq(p.position - camera.position)});
        } else {
            additiveIndices_.push_back(i);
        }
    }

    const std::uint32_t total = static_cast<std::uint32_t>(alphaRefs_.size() + additiveIndices_.size());
    if (total == 0) {
        return;
    }

    std::sort(alphaRefs_.begin(), alphaRefs_.end(), [](const AlphaSortRef& a, const AlphaSortRef& b) noexcept {
        return a.distSq > b.distSq;
    });

    EnsureParticleBufferCapacity(total);
    auto* mapped = reinterpret_cast<GpuParticleData*>(particleMapped_ + particleFrameStride_ * frameSlot);

    std::uint32_t writeIdx = 0;
    for (const AlphaSortRef& ref : alphaRefs_) {
        mapped[writeIdx++] = PackParticle(particles[ref.index], resources);
    }
    alphaCount_ = static_cast<std::uint32_t>(alphaRefs_.size());

    for (std::uint32_t idx : additiveIndices_) {
        mapped[writeIdx++] = PackParticle(particles[idx], resources);
    }
    additiveCount_ = static_cast<std::uint32_t>(additiveIndices_.size());

    const Vec3 camRight = Normalize(camera.Right(), {1.0f, 0.0f, 0.0f});
    const Vec3 camUp = Normalize(camera.Up(), {0.0f, 1.0f, 0.0f});

    const float fogW = std::clamp(atmosphere.fogColorWeight, 0.0f, 1.0f);
    const float linHorizonR = SrgbToLinearFloat(atmosphere.skyHorizonColor.r);
    const float linHorizonG = SrgbToLinearFloat(atmosphere.skyHorizonColor.g);
    const float linHorizonB = SrgbToLinearFloat(atmosphere.skyHorizonColor.b);
    const float linFogR = SrgbToLinearFloat(atmosphere.fogColor.r);
    const float linFogG = SrgbToLinearFloat(atmosphere.fogColor.g);
    const float linFogB = SrgbToLinearFloat(atmosphere.fogColor.b);

    const GpuParticleConstants constants{
        .viewProj = viewProj,
        .cameraRightAndNear = {camRight.x, camRight.y, camRight.z, camera.nearPlane},
        .cameraUpAndFar = {camUp.x, camUp.y, camUp.z, camera.farPlane},
        .cameraPosAndFogStart = {camera.position.x, camera.position.y, camera.position.z, atmosphere.fogStart},
        .fogColorAndDensity = {
            linHorizonR + (linFogR - linHorizonR) * fogW,
            linHorizonG + (linFogG - linHorizonG) * fogW,
            linHorizonB + (linFogB - linHorizonB) * fogW,
            atmosphere.fogDensity,
        },
        .fogRangeAndOpacity = {
            atmosphere.fogEnd,
            atmosphere.fogMaxOpacity,
            atmosphere.fogHeightBase,
            atmosphere.fogHeightFalloff,
        },
        .fogHeightAndScatter = {
            atmosphere.fogHeightDensity,
            atmosphere.fogSunScatter,
            fogW,
            0.0f,
        },
    };
    std::memcpy(constantMapped_ + constantStride_ * frameSlot, &constants, sizeof(constants));
}

void ParticleRenderer3D::Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot) {
    if (alphaCount_ == 0 && additiveCount_ == 0) {
        return;
    }

    const auto& core = gpu_.Core();
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *particleLayout_);
    core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = particleSets_[frameSlot]});
    core.CmdSetDescriptorSet(commands, {.setIndex = 1, .descriptorSet = materialTextureSet_});

    if (alphaCount_ > 0) {
        const std::uint32_t base = 0u;
        core.CmdSetPipeline(commands, *alphaPipeline_);
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &base, .size = sizeof(base)});
        core.CmdDraw(commands, {.vertexNum = 6, .instanceNum = alphaCount_});
    }
    if (additiveCount_ > 0) {
        const std::uint32_t base = alphaCount_;
        core.CmdSetPipeline(commands, *additivePipeline_);
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &base, .size = sizeof(base)});
        core.CmdDraw(commands, {.vertexNum = 6, .instanceNum = additiveCount_});
    }
}

} // namespace gck::detail3d
