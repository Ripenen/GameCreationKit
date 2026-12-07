#include "mid/renderer3d/ShadowMap3D.hpp"

#include <algorithm>

namespace gck::detail3d {

ShadowMap3D::ShadowMap3D(GpuContext& gpu) : gpu_(gpu) {
    CreateTargets(sizes_);
}

bool ShadowMap3D::Resize(const std::array<std::uint32_t, ShadowMapCount>& newSizes) {
    std::array<std::uint32_t, ShadowMapCount> clamped{};
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        clamped[c] = std::clamp(newSizes[c], 256u, 4096u);
    }
    if (clamped == sizes_ && shadowTextures_[0]) {
        return false;
    }
    DestroyTargets();
    CreateTargets(clamped);
    return true;
}

void ShadowMap3D::DestroyTargets() noexcept {
    for (auto& srv : sliceSrvs_) {
        if (srv) gpu_.DeferRelease(std::move(srv));
    }
    for (auto& dsv : sliceDsvs_) {
        if (dsv) gpu_.DeferRelease(std::move(dsv));
    }
    for (auto& tex : shadowTextures_) {
        if (tex) gpu_.DeferRelease(std::move(tex));
    }
    sliceInShaderRead_.fill(false);
}

void ShadowMap3D::CreateTargets(const std::array<std::uint32_t, ShadowMapCount>& sizes) {
    const auto& core = gpu_.Core();
    sizes_ = sizes;

    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        const auto dim = static_cast<nri::Dim_t>(sizes_[c]);

        nri::TextureDesc depthDesc{};
        depthDesc.type = nri::TextureType::TEXTURE_2D;
        depthDesc.usage = nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
        depthDesc.format = ShadowFormat;
        depthDesc.width = dim;
        depthDesc.height = dim;
        depthDesc.mipNum = 1;
        depthDesc.layerNum = 1;
        depthDesc.sampleNum = 1;
        depthDesc.optimizedClearValue.depthStencil.depth = 1.0f;
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, depthDesc,
            shadowTextures_[c].Out(core)), "Create D16_UNORM shadow depth texture");

        CheckNri(core.CreateTextureView({
            .texture = shadowTextures_[c].Get(),
            .type = nri::TextureView::DEPTH_STENCIL_ATTACHMENT,
            .mipNum = 1,
            .layerOffset = 0,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        }, sliceDsvs_[c].Out(core)), "Create shadow DSV");

        CheckNri(core.CreateTextureView({
            .texture = shadowTextures_[c].Get(),
            .type = nri::TextureView::TEXTURE,
            .mipNum = 1,
            .layerOffset = 0,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        }, sliceSrvs_[c].Out(core)), "Create shadow SRV");
    }

    sliceInShaderRead_.fill(false);
}

void ShadowMap3D::EnsureShaderReadState(nri::CommandBuffer& commands) {
    std::array<nri::TextureBarrierDesc, ShadowMapCount> barriers{};
    std::uint32_t count = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        if (sliceInShaderRead_[c]) {
            continue;
        }
        barriers[count++] = {
            .texture = shadowTextures_[c].Get(),
            .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerOffset = 0,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        };
        sliceInShaderRead_[c] = true;
    }
    if (count > 0) {
        gpu_.Core().CmdBarrier(commands, {.textures = barriers.data(), .textureNum = count});
    }
}

void ShadowMap3D::BeginCascades(nri::CommandBuffer& commands, std::uint8_t updateMask) {
    std::array<nri::TextureBarrierDesc, ShadowMapCount> barriers{};
    std::uint32_t count = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        if ((updateMask & (1u << c)) != 0u) {
            barriers[count++] = {
                .texture = shadowTextures_[c].Get(),
                .before = sliceInShaderRead_[c]
                    ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                          nri::StageBits::FRAGMENT_SHADER}
                    : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
                    nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
                .mipNum = 1,
                .layerOffset = 0,
                .layerNum = 1,
                .planes = nri::PlaneBits::DEPTH,
            };
        } else if (!sliceInShaderRead_[c]) {
            barriers[count++] = {
                .texture = shadowTextures_[c].Get(),
                .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                    nri::StageBits::FRAGMENT_SHADER},
                .mipNum = 1,
                .layerOffset = 0,
                .layerNum = 1,
                .planes = nri::PlaneBits::DEPTH,
            };
            sliceInShaderRead_[c] = true;
        }
    }
    if (count > 0) {
        gpu_.Core().CmdBarrier(commands, {.textures = barriers.data(), .textureNum = count});
    }
}

void ShadowMap3D::BeginCascadePass(nri::CommandBuffer& commands, std::uint32_t slotIndex) {
    const auto& core = gpu_.Core();
    const std::uint32_t mapSize = sizes_[slotIndex];

    nri::RenderingDesc depthPass{};
    depthPass.depth.descriptor = sliceDsvs_[slotIndex].Get();
    depthPass.depth.clearValue.depthStencil.depth = 1.0f;
    depthPass.depth.loadOp = nri::LoadOp::CLEAR;
    depthPass.depth.storeOp = nri::StoreOp::STORE;
    core.CmdBeginRendering(commands, depthPass);

    const nri::Viewport vp{
        .width = static_cast<float>(mapSize),
        .height = static_cast<float>(mapSize),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(mapSize),
        .height = static_cast<nri::Dim_t>(mapSize),
    };
    core.CmdSetViewports(commands, &vp, 1);
    core.CmdSetScissors(commands, &scissor, 1);
}

void ShadowMap3D::EndCascadePass(nri::CommandBuffer& commands) {
    gpu_.Core().CmdEndRendering(commands);
}

void ShadowMap3D::EndCascades(nri::CommandBuffer& commands, std::uint8_t updateMask) {
    std::array<nri::TextureBarrierDesc, ShadowMapCount> barriers{};
    std::uint32_t count = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        if ((updateMask & (1u << c)) == 0u) {
            continue;
        }
        barriers[count++] = {
            .texture = shadowTextures_[c].Get(),
            .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
                nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                nri::StageBits::FRAGMENT_SHADER},
            .mipNum = 1,
            .layerOffset = 0,
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        };
        sliceInShaderRead_[c] = true;
    }
    if (count > 0) {
        gpu_.Core().CmdBarrier(commands, {.textures = barriers.data(), .textureNum = count});
    }
}

} // namespace gck::detail3d
