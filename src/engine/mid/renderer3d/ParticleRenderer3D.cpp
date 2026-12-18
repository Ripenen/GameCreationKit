#include "mid/renderer3d/ParticleRenderer3D.hpp"

#include <ParticlePS.hpp>
#include <ParticleVS.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gck::detail3d {
namespace {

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
    constantRing_.Init(gpu_, "3D particle constant buffer");
    particleRing_.EnsureCapacity(gpu_, 512, 512, "Create 3D particle structured buffer");
    descriptorsDirty_.fill(true);
}

void ParticleRenderer3D::CreateLayouts(nri::DescriptorPool* sharedPool) {
    const auto& core = gpu_.Core();

    const nri::DescriptorRangeDesc set0Ranges[] = {
        {0, 1, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER},
        {0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER},
    };
    const nri::DescriptorRangeDesc set1Range{
        0, MaxMaterialTexturesLimit, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER,
        nri::DescriptorRangeBits::ARRAY | nri::DescriptorRangeBits::PARTIALLY_BOUND |
            nri::DescriptorRangeBits::VARIABLE_SIZED_ARRAY,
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
    if (alphaPipeline_) gpu_.DeferRelease(std::move(alphaPipeline_));
    if (additivePipeline_) gpu_.DeferRelease(std::move(additivePipeline_));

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

    if (particleRing_.EnsureCapacity(gpu_, total, 512, "Create 3D particle structured buffer")) {
        descriptorsDirty_.fill(true);
    }
    if (descriptorsDirty_[frameSlot]) {
        const nri::Descriptor* cbView = constantRing_.View(frameSlot);
        const nri::Descriptor* sbView = particleRing_.View(frameSlot);
        const nri::UpdateDescriptorRangeDesc updates[] = {
            {.descriptorSet = particleSets_[frameSlot], .rangeIndex = 0, .descriptors = &cbView, .descriptorNum = 1},
            {.descriptorSet = particleSets_[frameSlot], .rangeIndex = 1, .descriptors = &sbView, .descriptorNum = 1},
        };
        gpu_.Core().UpdateDescriptorRanges(updates, 2);
        descriptorsDirty_[frameSlot] = false;
    }

    GpuParticleData* mapped = particleRing_.FramePtr(frameSlot);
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
    const Vec3 linHorizon = SrgbToLinearVec3({
        atmosphere.skyHorizonColor.r, atmosphere.skyHorizonColor.g, atmosphere.skyHorizonColor.b});
    const Vec3 linFog = SrgbToLinearVec3({
        atmosphere.fogColor.r, atmosphere.fogColor.g, atmosphere.fogColor.b});
    const Vec3 blendedFog = LerpVec3(linHorizon, linFog, fogW);

    const GpuParticleConstants constants{
        .viewProj = viewProj,
        .cameraRightAndNear = {camRight.x, camRight.y, camRight.z, camera.nearPlane},
        .cameraUpAndFar = {camUp.x, camUp.y, camUp.z, camera.farPlane},
        .cameraPosAndFogStart = {camera.position.x, camera.position.y, camera.position.z, atmosphere.fogStart},
        .fogColorAndDensity = {blendedFog.x, blendedFog.y, blendedFog.z, atmosphere.fogDensity},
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
    constantRing_.Write(frameSlot, constants);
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
