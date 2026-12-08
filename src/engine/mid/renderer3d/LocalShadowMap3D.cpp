#include "mid/renderer3d/LocalShadowMap3D.hpp"

#include <algorithm>

namespace gck::detail3d {

LocalShadowMap3D::LocalShadowMap3D(GpuContext& gpu, std::uint32_t resolution) : gpu_(gpu) {
    CreateTarget(std::clamp(resolution, 128u, 1024u));
}

bool LocalShadowMap3D::Resize(std::uint32_t newResolution) {
    const std::uint32_t clamped = std::clamp(newResolution, 128u, 1024u);
    if (clamped == resolution_ && texture_) {
        return false;
    }
    DeferDestroyTarget();
    CreateTarget(clamped);
    return true;
}

void LocalShadowMap3D::DeferDestroyTarget() noexcept {
    for (NriDescriptor& dsv : sliceDsvs_) {
        if (dsv) {
            gpu_.DeferRelease(std::move(dsv));
        }
    }
    if (arraySrv_) {
        gpu_.DeferRelease(std::move(arraySrv_));
    }
    if (texture_) {
        gpu_.DeferRelease(std::move(texture_));
    }
    initialized_ = false;
}

void LocalShadowMap3D::CreateTarget(std::uint32_t resolution) {
    const auto& core = gpu_.Core();
    resolution_ = resolution;

    nri::TextureDesc desc{};
    desc.type = nri::TextureType::TEXTURE_2D;
    desc.usage = nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT | nri::TextureUsageBits::SHADER_RESOURCE;
    desc.format = ShadowFormat;
    desc.width = static_cast<nri::Dim_t>(resolution_);
    desc.height = static_cast<nri::Dim_t>(resolution_);
    desc.mipNum = 1;
    desc.layerNum = static_cast<nri::Dim_t>(MaxSlices);
    desc.sampleNum = 1;
    desc.optimizedClearValue.depthStencil.depth = 1.0f;

    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc, texture_.Out(core)),
        "Create local shadow map array texture");

    CheckNri(core.CreateTextureView({
        .texture = texture_.Get(),
        .type = nri::TextureView::TEXTURE_ARRAY,
        .format = ShadowFormat,
        .mipOffset = 0,
        .mipNum = 1,
        .layerOffset = 0,
        .layerNum = static_cast<nri::Dim_t>(MaxSlices),
        .planes = nri::PlaneBits::DEPTH,
    }, arraySrv_.Out(core)), "Create local shadow map array SRV");

    for (std::uint32_t i = 0; i < MaxSlices; ++i) {
        CheckNri(core.CreateTextureView({
            .texture = texture_.Get(),
            .type = nri::TextureView::DEPTH_STENCIL_ATTACHMENT,
            .format = ShadowFormat,
            .mipOffset = 0,
            .mipNum = 1,
            .layerOffset = static_cast<nri::Dim_t>(i),
            .layerNum = 1,
            .planes = nri::PlaneBits::DEPTH,
        }, sliceDsvs_[i].Out(core)), "Create local shadow map slice DSV");
    }

    initialized_ = false;
}

void LocalShadowMap3D::EnsureShaderReadState(nri::CommandBuffer& commands) {
    if (initialized_) {
        return;
    }
    const nri::TextureBarrierDesc barrier{
        .texture = texture_.Get(),
        .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
        .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
        .mipOffset = 0,
        .mipNum = 1,
        .layerOffset = 0,
        .layerNum = static_cast<nri::Dim_t>(MaxSlices),
        .planes = nri::PlaneBits::DEPTH,
    };
    gpu_.Core().CmdBarrier(commands, {.textures = &barrier, .textureNum = 1});
    initialized_ = true;
}

void LocalShadowMap3D::BeginSlices(nri::CommandBuffer& commands, std::uint32_t activeSliceCount) {
    const std::uint32_t count = std::min(activeSliceCount, MaxSlices);
    if (count == 0) {
        EnsureShaderReadState(commands);
        return;
    }

    nri::TextureBarrierDesc barriers[2]{};
    std::uint32_t barrierNum = 0;

    barriers[barrierNum++] = {
        .texture = texture_.Get(),
        .before = initialized_
            ? nri::AccessLayoutStage{nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                  nri::StageBits::FRAGMENT_SHADER}
            : nri::AccessLayoutStage{nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
        .after = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .mipOffset = 0,
        .mipNum = 1,
        .layerOffset = 0,
        .layerNum = static_cast<nri::Dim_t>(count),
        .planes = nri::PlaneBits::DEPTH,
    };

    if (!initialized_ && count < MaxSlices) {
        barriers[barrierNum++] = {
            .texture = texture_.Get(),
            .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
            .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE,
                nri::StageBits::FRAGMENT_SHADER},
            .mipOffset = 0,
            .mipNum = 1,
            .layerOffset = static_cast<nri::Dim_t>(count),
            .layerNum = static_cast<nri::Dim_t>(MaxSlices - count),
            .planes = nri::PlaneBits::DEPTH,
        };
    }

    gpu_.Core().CmdBarrier(commands, {.textures = barriers, .textureNum = barrierNum});
    initialized_ = true;
}

void LocalShadowMap3D::BeginSlicePass(nri::CommandBuffer& commands, std::uint32_t sliceIndex) {
    const auto& core = gpu_.Core();

    nri::RenderingDesc pass{};
    pass.depth.descriptor = sliceDsvs_[sliceIndex].Get();
    pass.depth.clearValue.depthStencil.depth = 1.0f;
    pass.depth.loadOp = nri::LoadOp::CLEAR;
    pass.depth.storeOp = nri::StoreOp::STORE;
    core.CmdBeginRendering(commands, pass);

    const nri::Viewport vp{
        .width = static_cast<float>(resolution_),
        .height = static_cast<float>(resolution_),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(resolution_),
        .height = static_cast<nri::Dim_t>(resolution_),
    };
    core.CmdSetViewports(commands, &vp, 1);
    core.CmdSetScissors(commands, &scissor, 1);
}

void LocalShadowMap3D::EndSlicePass(nri::CommandBuffer& commands) {
    gpu_.Core().CmdEndRendering(commands);
}

void LocalShadowMap3D::EndSlices(nri::CommandBuffer& commands, std::uint32_t activeSliceCount) {
    const std::uint32_t count = std::min(activeSliceCount, MaxSlices);
    if (count == 0) {
        return;
    }
    const nri::TextureBarrierDesc barrier{
        .texture = texture_.Get(),
        .before = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT,
            nri::StageBits::DEPTH_STENCIL_ATTACHMENT},
        .after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER},
        .mipOffset = 0,
        .mipNum = 1,
        .layerOffset = 0,
        .layerNum = static_cast<nri::Dim_t>(count),
        .planes = nri::PlaneBits::DEPTH,
    };
    gpu_.Core().CmdBarrier(commands, {.textures = &barrier, .textureNum = 1});
}

} // namespace gck::detail3d
