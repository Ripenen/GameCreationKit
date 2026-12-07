#include "low/GpuContext.hpp"

#include <Extensions/NRIDeviceCreation.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

#ifdef GCK_ENABLE_MCP
#include <chrono>
#include <thread>
#endif

namespace gck {
namespace {

constexpr nri::Color32f ClearColor{0.025f, 0.06f, 0.11f, 1.0f};

} // namespace

void CheckNri(nri::Result result, const char* operation) {
    if (result != nri::Result::SUCCESS) {
        throw std::runtime_error(std::string(operation) + " (NRI result " +
            std::to_string(static_cast<int>(result)) + ")");
    }
}

GpuContext::GpuContext(const Window& window) : window_(window) {}

std::unique_ptr<GpuContext> GpuContext::Create(const Window& window) {
    auto context = std::unique_ptr<GpuContext>(new GpuContext(window));
    context->Initialize();
    return context;
}

void GpuContext::Initialize() {
    nri::DeviceCreationDesc deviceDesc{};
    deviceDesc.graphicsAPI = nri::GraphicsAPI::D3D12;
#ifndef NDEBUG
    deviceDesc.enableNRIValidation = true;
#endif
    CheckNri(nri::nriCreateDevice(deviceDesc, device_), "Create D3D12 device");
    CheckNri(nri::nriGetInterface(*device_, NRI_INTERFACE(nri::CoreInterface), &core_), "Get NRI core interface");
    CheckNri(nri::nriGetInterface(*device_, NRI_INTERFACE(nri::HelperInterface), &helper_),
        "Get NRI helper interface");
    CheckNri(nri::nriGetInterface(*device_, NRI_INTERFACE(nri::SwapChainInterface), &swapChainApi_),
        "Get NRI swap chain interface");
    CheckNri(core_.GetQueue(*device_, nri::QueueType::GRAPHICS, 0, queue_), "Get graphics queue");

    for (auto& frame : frames_) {
        CheckNri(core_.CreateCommandAllocator(*queue_, frame.allocator), "Create frame command allocator");
        CheckNri(core_.CreateCommandBuffer(*frame.allocator, frame.commandBuffer), "Create frame command buffer");
    }
    CheckNri(core_.CreateFence(*device_, {}, frameFence_), "Create frame fence");
    CheckNri(core_.CreateFence(*device_, {nri::SWAPCHAIN_SEMAPHORE}, swapChainSemaphore_),
        "Create swap chain semaphore");

    CheckNri(core_.CreateCommandAllocator(*queue_, uploadAllocator_), "Create upload command allocator");
    CheckNri(core_.CreateCommandBuffer(*uploadAllocator_, uploadCommandBuffer_), "Create upload command buffer");
    CheckNri(core_.CreateFence(*device_, {}, uploadFence_), "Create upload fence");

    const auto& devDesc = core_.GetDeviceDesc(*device_);
    if (devDesc.features.timestamp && devDesc.other.timestampFrequencyHz > 0) {
        timestampFrequencyHz_ = devDesc.other.timestampFrequencyHz;
        const nri::QueryPoolDesc queryDesc{
            .queryType = nri::QueryType::TIMESTAMP,
            .capacity = FramesInFlight * 2,
        };
        CheckNri(core_.CreateQueryPool(*device_, queryDesc, timestampPool_), "Create GPU timestamp query pool");

        const std::uint64_t tsBytes = static_cast<std::uint64_t>(FramesInFlight) * 2u * sizeof(std::uint64_t);
        CheckNri(core_.CreateCommittedBuffer(*device_, nri::MemoryLocation::HOST_READBACK, 0.0f,
            {.size = tsBytes}, timestampReadback_), "Create GPU timestamp readback buffer");
        timestampMapped_ = static_cast<const std::uint64_t*>(core_.MapBuffer(*timestampReadback_, 0, tsBytes));
        if (!timestampMapped_) {
            throw std::runtime_error("Could not map GPU timestamp readback buffer");
        }
    }
}

GpuContext::~GpuContext() {
    if (queue_) {
        core_.QueueWaitIdle(queue_);
    }
    if (timestampMapped_ && timestampReadback_) {
        core_.UnmapBuffer(*timestampReadback_);
        timestampMapped_ = nullptr;
    }
    if (timestampReadback_) {
        core_.DestroyBuffer(timestampReadback_);
    }
    if (timestampPool_) {
        core_.DestroyQueryPool(timestampPool_);
    }
#ifdef GCK_ENABLE_MCP
    if (readback_) {
        core_.DestroyBuffer(readback_);
    }
#endif
    DestroyTargets();
    if (uploadStaging_) {
        core_.DestroyBuffer(uploadStaging_);
    }
    if (uploadFence_) {
        core_.DestroyFence(uploadFence_);
    }
    if (uploadCommandBuffer_) {
        core_.DestroyCommandBuffer(uploadCommandBuffer_);
    }
    if (uploadAllocator_) {
        core_.DestroyCommandAllocator(uploadAllocator_);
    }
    if (swapChainSemaphore_) {
        core_.DestroyFence(swapChainSemaphore_);
    }
    if (frameFence_) {
        core_.DestroyFence(frameFence_);
    }
    for (auto& frame : frames_) {
        if (frame.commandBuffer) {
            core_.DestroyCommandBuffer(frame.commandBuffer);
        }
        if (frame.allocator) {
            core_.DestroyCommandAllocator(frame.allocator);
        }
    }
    if (device_) {
        nri::nriDestroyDevice(device_);
    }
}

void GpuContext::WaitIdle() const {
    if (queue_) {
        CheckNri(core_.QueueWaitIdle(queue_), "Wait for graphics queue idle");
    }
}

void GpuContext::EnsureUploadStagingCapacity(std::uint64_t requiredBytes) {
    if (requiredBytes <= uploadStagingCapacity_) {
        return;
    }

    const std::uint64_t newCapacity = std::max<std::uint64_t>(requiredBytes, 256ull * 1024ull);
    nri::Buffer* buffer = nullptr;
    CheckNri(core_.CreateCommittedBuffer(*device_, nri::MemoryLocation::HOST_UPLOAD, 0.0f, {.size = newCapacity},
        buffer), "Create upload staging buffer");
    if (uploadStaging_) {
        core_.DestroyBuffer(uploadStaging_);
    }
    uploadStaging_ = buffer;
    uploadStagingCapacity_ = newCapacity;
}

void GpuContext::UploadResources(std::span<const TextureUploadSlice> textures,
    std::span<const BufferUploadSlice> buffers) {
    if (textures.empty() && buffers.empty()) {
        return;
    }

    const auto& alignment = core_.GetDeviceDesc(*device_).memoryAlignment;
    const std::uint64_t rowAlignment = std::max<std::uint64_t>(alignment.uploadBufferTextureRow, 256u);
    const std::uint64_t sliceAlignment = std::max<std::uint64_t>(alignment.uploadBufferTextureSlice, 512u);

    struct TextureStagingPlan {
        std::uint64_t offset;
        std::uint32_t srcRowPitch;
        std::uint32_t rowCount;
        std::uint32_t alignedRowPitch;
        std::uint32_t alignedSlicePitch;
        std::uint32_t regionWidth;
        std::uint32_t regionHeight;
    };
    std::vector<TextureStagingPlan> texPlans;
    texPlans.reserve(textures.size());
    std::vector<std::uint64_t> bufOffsets;
    bufOffsets.reserve(buffers.size());

    std::uint64_t totalStagingBytes = 0;
    for (const auto& tex : textures) {
        const nri::TextureDesc& texDesc = core_.GetTextureDesc(*tex.dst);
        const nri::FormatProps* formatProps = nri::nriGetFormatProps(texDesc.format);
        const bool isCompressed = formatProps && formatProps->isCompressed;
        const std::uint32_t blockWidth = (formatProps && formatProps->blockWidth > 1u) ? formatProps->blockWidth : 1u;
        const std::uint32_t blockHeight = (formatProps && formatProps->blockHeight > 1u) ? formatProps->blockHeight : 1u;

        const std::uint32_t rowCount = tex.rowCount > 0u
            ? tex.rowCount
            : (isCompressed ? std::max<std::uint32_t>((tex.height + blockHeight - 1u) / blockHeight, 1u) : tex.height);
        const std::uint32_t srcRowPitch = tex.rowPitch > 0u
            ? tex.rowPitch
            : (formatProps
                  ? ((tex.width + blockWidth - 1u) / blockWidth) * static_cast<std::uint32_t>(formatProps->stride)
                  : 0u);

        // D3D12 PlacedFootprint requires BCn region dimensions to be multiples of the block size (e.g. 4x4 for 2x2/1x1 mips).
        const std::uint32_t regionWidth = isCompressed
            ? static_cast<std::uint32_t>(AlignUp(tex.width, blockWidth))
            : tex.width;
        const std::uint32_t regionHeight = isCompressed
            ? static_cast<std::uint32_t>(AlignUp(tex.height, blockHeight))
            : tex.height;

        totalStagingBytes = AlignUp(totalStagingBytes, sliceAlignment);
        const std::uint64_t rowPitch = AlignUp(srcRowPitch, rowAlignment);
        const std::uint64_t slicePitch = AlignUp(rowPitch * rowCount, sliceAlignment);
        if (slicePitch > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("Texture upload slice exceeds 32-bit pitch range");
        }
        texPlans.push_back({
            totalStagingBytes,
            srcRowPitch,
            rowCount,
            static_cast<std::uint32_t>(rowPitch),
            static_cast<std::uint32_t>(slicePitch),
            regionWidth,
            regionHeight,
        });
        totalStagingBytes += slicePitch;
    }

    for (const auto& buf : buffers) {
        totalStagingBytes = AlignUp(totalStagingBytes, 16);
        bufOffsets.push_back(totalStagingBytes);
        totalStagingBytes += buf.size;
    }

    EnsureUploadStagingCapacity(totalStagingBytes);
    auto* mapped = static_cast<std::uint8_t*>(core_.MapBuffer(*uploadStaging_, 0, totalStagingBytes));
    if (!mapped) {
        throw std::runtime_error("Could not map upload staging buffer");
    }

    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& tex = textures[i];
        const auto& plan = texPlans[i];
        const auto* src = static_cast<const std::uint8_t*>(tex.data);
        auto* dst = mapped + plan.offset;
        if (plan.alignedRowPitch == plan.srcRowPitch) {
            std::memcpy(dst, src, static_cast<std::size_t>(plan.srcRowPitch) * plan.rowCount);
        } else {
            for (std::uint32_t y = 0; y < plan.rowCount; ++y) {
                std::memcpy(dst + static_cast<std::size_t>(y) * plan.alignedRowPitch,
                    src + static_cast<std::size_t>(y) * plan.srcRowPitch, plan.srcRowPitch);
            }
        }
    }
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        std::memcpy(mapped + bufOffsets[i], buffers[i].data, static_cast<std::size_t>(buffers[i].size));
    }
    core_.UnmapBuffer(*uploadStaging_);

    core_.ResetCommandAllocator(*uploadAllocator_);
    CheckNri(core_.BeginCommandBuffer(*uploadCommandBuffer_, nullptr), "Begin upload command buffer");

    constexpr nri::AccessLayoutStage texCopyDst{
        nri::AccessBits::COPY_DESTINATION, nri::Layout::COPY_DESTINATION, nri::StageBits::COPY};
    constexpr nri::AccessStage bufCopyDst{nri::AccessBits::COPY_DESTINATION, nri::StageBits::COPY};

    std::vector<nri::TextureBarrierDesc> preTexBarriers;
    preTexBarriers.reserve(textures.size());
    for (const auto& tex : textures) {
        if (!preTexBarriers.empty() && preTexBarriers.back().texture == tex.dst) {
            continue;
        }
        const bool alreadyAdded = std::any_of(preTexBarriers.begin(), preTexBarriers.end(),
            [&](const nri::TextureBarrierDesc& existing) { return existing.texture == tex.dst; });
        if (!alreadyAdded) {
            preTexBarriers.push_back({
                .texture = tex.dst,
                .before = {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                .after = texCopyDst,
                .mipNum = nri::REMAINING,
                .layerNum = nri::REMAINING,
                .planes = nri::PlaneBits::COLOR,
            });
        }
    }

    std::vector<nri::BufferBarrierDesc> preBufBarriers;
    preBufBarriers.reserve(buffers.size());
    for (const auto& buf : buffers) {
        if (buf.before.access == nri::AccessBits::NONE) {
            continue;
        }
        const bool alreadyAdded = std::any_of(preBufBarriers.begin(), preBufBarriers.end(),
            [&](const nri::BufferBarrierDesc& existing) { return existing.buffer == buf.dst; });
        if (!alreadyAdded) {
            preBufBarriers.push_back({
                .buffer = buf.dst,
                .before = buf.before,
                .after = bufCopyDst,
            });
        }
    }

    if (!preTexBarriers.empty() || !preBufBarriers.empty()) {
        core_.CmdBarrier(*uploadCommandBuffer_, {
            .buffers = preBufBarriers.empty() ? nullptr : preBufBarriers.data(),
            .bufferNum = static_cast<std::uint32_t>(preBufBarriers.size()),
            .textures = preTexBarriers.empty() ? nullptr : preTexBarriers.data(),
            .textureNum = static_cast<std::uint32_t>(preTexBarriers.size()),
        });
    }

    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& tex = textures[i];
        const auto& plan = texPlans[i];
        const nri::TextureRegionDesc region{
            .width = static_cast<nri::Dim_t>(plan.regionWidth),
            .height = static_cast<nri::Dim_t>(plan.regionHeight),
            .depth = 1,
            .mipOffset = static_cast<nri::Dim_t>(tex.mipOffset),
            .layerOffset = static_cast<nri::Dim_t>(tex.layerOffset),
            .planes = nri::PlaneBits::COLOR,
        };
        const nri::TextureDataLayoutDesc layout{plan.offset, plan.alignedRowPitch, plan.alignedSlicePitch};
        core_.CmdUploadBufferToTexture(*uploadCommandBuffer_, *tex.dst, region, *uploadStaging_, layout);
    }

    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto& buf = buffers[i];
        core_.CmdCopyBuffer(*uploadCommandBuffer_, *buf.dst, buf.dstOffset, *uploadStaging_, bufOffsets[i], buf.size);
    }

    std::vector<nri::TextureBarrierDesc> postTexBarriers;
    postTexBarriers.reserve(preTexBarriers.size());
    for (const auto& tex : textures) {
        if (!postTexBarriers.empty() && postTexBarriers.back().texture == tex.dst) {
            continue;
        }
        const bool alreadyAdded = std::any_of(postTexBarriers.begin(), postTexBarriers.end(),
            [&](const nri::TextureBarrierDesc& existing) { return existing.texture == tex.dst; });
        if (!alreadyAdded) {
            postTexBarriers.push_back({
                .texture = tex.dst,
                .before = texCopyDst,
                .after = tex.after,
                .mipNum = nri::REMAINING,
                .layerNum = nri::REMAINING,
                .planes = nri::PlaneBits::COLOR,
            });
        }
    }

    std::vector<nri::BufferBarrierDesc> postBufBarriers;
    postBufBarriers.reserve(buffers.size());
    for (const auto& buf : buffers) {
        const bool alreadyAdded = std::any_of(postBufBarriers.begin(), postBufBarriers.end(),
            [&](const nri::BufferBarrierDesc& existing) { return existing.buffer == buf.dst; });
        if (!alreadyAdded) {
            postBufBarriers.push_back({
                .buffer = buf.dst,
                .before = bufCopyDst,
                .after = buf.after,
            });
        }
    }

    core_.CmdBarrier(*uploadCommandBuffer_, {
        .buffers = postBufBarriers.empty() ? nullptr : postBufBarriers.data(),
        .bufferNum = static_cast<std::uint32_t>(postBufBarriers.size()),
        .textures = postTexBarriers.empty() ? nullptr : postTexBarriers.data(),
        .textureNum = static_cast<std::uint32_t>(postTexBarriers.size()),
    });

    CheckNri(core_.EndCommandBuffer(*uploadCommandBuffer_), "End upload command buffer");

    const nri::FenceSubmitDesc done{uploadFence_, uploadFenceValue_ + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &uploadCommandBuffer_,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core_.QueueSubmit(*queue_, submit), "Submit upload batch");
    ++uploadFenceValue_;
    core_.Wait(*uploadFence_, uploadFenceValue_);
}

void GpuContext::ExecuteImmediate(const std::function<void(nri::CommandBuffer&)>& record) {
    if (!record) {
        return;
    }
    core_.ResetCommandAllocator(*uploadAllocator_);
    CheckNri(core_.BeginCommandBuffer(*uploadCommandBuffer_, nullptr), "Begin immediate command buffer");
    record(*uploadCommandBuffer_);
    CheckNri(core_.EndCommandBuffer(*uploadCommandBuffer_), "End immediate command buffer");

    const nri::FenceSubmitDesc done{uploadFence_, uploadFenceValue_ + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &uploadCommandBuffer_,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core_.QueueSubmit(*queue_, submit), "Submit immediate commands");
    ++uploadFenceValue_;
    core_.Wait(*uploadFence_, uploadFenceValue_);
}

void GpuContext::CopyBufferRegion(nri::Buffer& dst, std::uint64_t dstOffset, const nri::Buffer& src,
    std::uint64_t srcOffset, std::uint64_t size, nri::AccessStage srcBefore, nri::AccessStage dstAfter) {
    if (size == 0) {
        return;
    }

    core_.ResetCommandAllocator(*uploadAllocator_);
    CheckNri(core_.BeginCommandBuffer(*uploadCommandBuffer_, nullptr), "Begin buffer copy command buffer");

    const nri::BufferBarrierDesc preBarrier{
        .buffer = const_cast<nri::Buffer*>(&src),
        .before = srcBefore,
        .after = {nri::AccessBits::COPY_SOURCE, nri::StageBits::COPY},
    };
    core_.CmdBarrier(*uploadCommandBuffer_, {.buffers = &preBarrier, .bufferNum = 1});

    core_.CmdCopyBuffer(*uploadCommandBuffer_, dst, dstOffset, src, srcOffset, size);

    const nri::BufferBarrierDesc postBarrier{
        .buffer = &dst,
        .before = {nri::AccessBits::COPY_DESTINATION, nri::StageBits::COPY},
        .after = dstAfter,
    };
    core_.CmdBarrier(*uploadCommandBuffer_, {.buffers = &postBarrier, .bufferNum = 1});

    CheckNri(core_.EndCommandBuffer(*uploadCommandBuffer_), "End buffer copy command buffer");

    const nri::FenceSubmitDesc done{uploadFence_, uploadFenceValue_ + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &uploadCommandBuffer_,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core_.QueueSubmit(*queue_, submit), "Submit buffer copy");
    ++uploadFenceValue_;
    core_.Wait(*uploadFence_, uploadFenceValue_);
}

void GpuContext::CreateTargets(WindowSize size) {
    if (size.width > std::numeric_limits<nri::Dim_t>::max() ||
        size.height > std::numeric_limits<nri::Dim_t>::max()) {
        throw std::runtime_error("Window dimensions exceed NRI's texture dimension range");
    }

    nri::SwapChainDesc swapChainDesc{};
    swapChainDesc.window.windows.hwnd = window_.NativeHandle();
    swapChainDesc.queue = queue_;
    swapChainDesc.width = static_cast<nri::Dim_t>(size.width);
    swapChainDesc.height = static_cast<nri::Dim_t>(size.height);
    // Triple-buffered DXGI Flip Model avoids DWM front-buffer hold stalls while FramesInFlight = 2 keeps input latency low.
    swapChainDesc.textureNum = FramesInFlight + 1;
    swapChainDesc.format = nri::SwapChainFormat::BT709_G22_8BIT;
    swapChainDesc.flags = nri::SwapChainBits::VSYNC;
    CheckNri(swapChainApi_.CreateSwapChain(*device_, swapChainDesc, swapChain_), "Create swap chain");

    std::uint32_t imageCount = 0;
    colors_ = swapChainApi_.GetSwapChainTextures(*swapChain_, imageCount);
    if (!colors_ || imageCount == 0) {
        throw std::runtime_error("Swap chain has no color textures");
    }
    colorFormat_ = core_.GetTextureDesc(*colors_[0]).format;

    colorViews_.resize(imageCount);
    for (std::uint32_t i = 0; i < imageCount; ++i) {
        nri::TextureViewDesc view{};
        view.texture = colors_[i];
        view.type = nri::TextureView::COLOR_ATTACHMENT;
        CheckNri(core_.CreateTextureView(view, colorViews_[i]), "Create color attachment view");
    }

    size_ = size;
}

void GpuContext::DestroyTargets() {
    for (auto* view : colorViews_) {
        if (view) {
            core_.DestroyDescriptor(view);
        }
    }
    colorViews_.clear();
    if (swapChain_) {
        swapChainApi_.DestroySwapChain(swapChain_);
        swapChain_ = nullptr;
    }
    colors_ = nullptr;
    size_ = {};
}

void GpuContext::RecordFrame(nri::CommandBuffer& commandBuffer, std::uint32_t imageIndex, const DrawCommands& draw,
    const PrePassCommands& prePass, bool clearColor) {
    if (timestampPool_) {
        core_.CmdResetQueries(commandBuffer, *timestampPool_, frameSlot_ * 2u, 2u);
        core_.CmdEndQuery(commandBuffer, *timestampPool_, frameSlot_ * 2u + 0u);
    }

    if (prePass) {
        prePass(commandBuffer, size_);
    }

    constexpr nri::AccessLayoutStage present{
        nri::AccessBits::NONE, nri::Layout::PRESENT, nri::StageBits::NONE};
    constexpr nri::AccessLayoutStage colorWrite{
        nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};

    nri::TextureBarrierDesc colorBarrier{};
    colorBarrier.texture = colors_[imageIndex];
    colorBarrier.before = present;
    colorBarrier.after = colorWrite;
    colorBarrier.mipNum = 1;
    colorBarrier.layerNum = 1;
    colorBarrier.planes = nri::PlaneBits::COLOR;

    nri::BarrierDesc transitions{};
    transitions.textures = &colorBarrier;
    transitions.textureNum = 1;
    core_.CmdBarrier(commandBuffer, transitions);

    nri::AttachmentDesc color{};
    color.descriptor = colorViews_[imageIndex];
    color.clearValue.color.f = ClearColor;
    color.loadOp = clearColor ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
    color.storeOp = nri::StoreOp::STORE;

    nri::RenderingDesc rendering{};
    rendering.colors = &color;
    rendering.colorNum = 1;
    core_.CmdBeginRendering(commandBuffer, rendering);

    const nri::Viewport viewport{
        .width = static_cast<float>(size_.width),
        .height = static_cast<float>(size_.height),
        .depthMax = 1.0f,
    };
    const nri::Rect scissor{
        .width = static_cast<nri::Dim_t>(size_.width),
        .height = static_cast<nri::Dim_t>(size_.height),
    };
    core_.CmdSetViewports(commandBuffer, &viewport, 1);
    core_.CmdSetScissors(commandBuffer, &scissor, 1);

    draw(commandBuffer, size_, colorFormat_);
    core_.CmdEndRendering(commandBuffer);

    colorBarrier.before = colorWrite;
#ifdef GCK_ENABLE_MCP
    if (captureState_.load(std::memory_order_relaxed) == CaptureState::Requested) {
        RecordCapture(commandBuffer, colorBarrier);
    }
#endif
    colorBarrier.after = present;
    core_.CmdBarrier(commandBuffer, transitions);

    if (timestampPool_) {
        core_.CmdEndQuery(commandBuffer, *timestampPool_, frameSlot_ * 2u + 1u);
        core_.CmdCopyQueries(commandBuffer, *timestampPool_, frameSlot_ * 2u, 2u, *timestampReadback_,
            static_cast<std::uint64_t>(frameSlot_) * 2u * sizeof(std::uint64_t));
        frames_[frameSlot_].hasTimestampResult = true;
    }
}

void GpuContext::EnsureSwapChain(WindowSize size) {
    if (size.width == 0 || size.height == 0) {
        return;
    }
    if (!swapChain_ || size != size_) {
        if (swapChain_) {
            WaitIdle();
            DestroyTargets();
        }
        CreateTargets(size);
    }
}

void GpuContext::RenderAndPresent(WindowSize size, const DrawCommands& draw, const PrePassCommands& prePass, bool clearColor) {
    EnsureSwapChain(size);

    if (submittedFrame_ >= FramesInFlight) {
        core_.Wait(*frameFence_, submittedFrame_ - (FramesInFlight - 1));
    }

    if (timestampMapped_ && frames_[frameSlot_].hasTimestampResult) {
        const std::uint64_t t0 = timestampMapped_[frameSlot_ * 2u + 0u];
        const std::uint64_t t1 = timestampMapped_[frameSlot_ * 2u + 1u];
        if (t1 > t0 && timestampFrequencyHz_ > 0) {
            lastGpuFrameTimeMs_ = static_cast<float>(
                static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(timestampFrequencyHz_));
        }
    }

    std::uint32_t imageIndex = 0;
    CheckNri(swapChainApi_.AcquireNextTexture(*swapChain_, *swapChainSemaphore_, imageIndex),
        "Acquire swap chain image");

    auto& frame = frames_[frameSlot_];
    core_.ResetCommandAllocator(*frame.allocator);
    CheckNri(core_.BeginCommandBuffer(*frame.commandBuffer, nullptr), "Begin command buffer");
    RecordFrame(*frame.commandBuffer, imageIndex, draw, prePass, clearColor);
    CheckNri(core_.EndCommandBuffer(*frame.commandBuffer), "End command buffer");

    // D3D12 uses the graphics queue's ordering for acquire and present.
    const nri::FenceSubmitDesc done{frameFence_, submittedFrame_ + 1, nri::StageBits::ALL};
    nri::QueueSubmitDesc submit{};
    submit.commandBuffers = &frame.commandBuffer;
    submit.commandBufferNum = 1;
    submit.signalFences = &done;
    submit.signalFenceNum = 1;
    CheckNri(core_.QueueSubmit(*queue_, submit), "Submit frame commands");
    ++submittedFrame_;
    frameSlot_ = (frameSlot_ + 1) % FramesInFlight;

#ifdef GCK_ENABLE_MCP
    if (captureState_.load(std::memory_order_relaxed) == CaptureState::Recording) {
        capturedFence_ = submittedFrame_;
        captureState_.store(CaptureState::Submitted, std::memory_order_release);
    }
#endif

    CheckNri(swapChainApi_.QueuePresent(*swapChain_, *swapChainSemaphore_, 0), "Present frame");
}

#ifdef GCK_ENABLE_MCP
void GpuContext::RecordCapture(nri::CommandBuffer& commandBuffer, nri::TextureBarrierDesc& colorBarrier) {
    auto requested = CaptureState::Requested;
    if (!captureState_.compare_exchange_strong(requested, CaptureState::Recording, std::memory_order_acquire)) {
        return;
    }

    const auto fail = [this](const char* message) {
        captureError_ = message;
        captureState_.store(CaptureState::Failed, std::memory_order_release);
    };

    const auto& color = core_.GetTextureDesc(*colorBarrier.texture);
    if (color.format != nri::Format::RGBA8_UNORM && color.format != nri::Format::RGBA8_SRGB) {
        fail("Frame capture requires an RGBA8 swap chain");
        return;
    }

    const auto& alignment = core_.GetDeviceDesc(*device_).memoryAlignment;
    const auto rowPitch = AlignUp(static_cast<std::uint64_t>(color.width) * 4u, alignment.uploadBufferTextureRow);
    const auto bytes = AlignUp(rowPitch * color.height, alignment.uploadBufferTextureSlice);
    if (bytes > std::numeric_limits<std::uint32_t>::max()) {
        fail("Frame is too large to capture");
        return;
    }

    if (bytes > readbackCapacity_) {
        nri::Buffer* buffer = nullptr;
        const nri::BufferDesc desc{.size = bytes};
        if (core_.CreateCommittedBuffer(*device_, nri::MemoryLocation::HOST_READBACK, 0.0f, desc, buffer) !=
            nri::Result::SUCCESS) {
            fail("Could not allocate the frame readback buffer");
            return;
        }
        if (readback_) {
            core_.DestroyBuffer(readback_);
        }
        readback_ = buffer;
        readbackCapacity_ = static_cast<std::uint32_t>(bytes);
    }

    constexpr nri::AccessLayoutStage copySource{
        nri::AccessBits::COPY_SOURCE, nri::Layout::COPY_SOURCE, nri::StageBits::COPY};
    colorBarrier.after = copySource;
    core_.CmdBarrier(commandBuffer, {.textures = &colorBarrier, .textureNum = 1});

    readbackBytes_ = static_cast<std::uint32_t>(bytes);
    capturedPixels_ = {nullptr, color.width, color.height, static_cast<std::uint32_t>(rowPitch)};
    const nri::TextureDataLayoutDesc layout{0, capturedPixels_.rowPitch, readbackBytes_};
    const nri::TextureRegionDesc region{.width = color.width, .height = color.height, .depth = 1,
        .planes = nri::PlaneBits::COLOR};
    core_.CmdReadbackTextureToBuffer(commandBuffer, *readback_, layout, *colorBarrier.texture, region);
    colorBarrier.before = copySource;
}

void GpuContext::CaptureFrame(std::stop_token stop, const std::function<void(const FramePixels&)>& readPixels) {
    using namespace std::chrono_literals;
    // The MCP worker is the only caller. A timed-out submission still owns the buffer until its fence completes.
    const auto previous = captureState_.load(std::memory_order_acquire);
    if (previous == CaptureState::Recording ||
        (previous == CaptureState::Submitted && core_.GetFenceValue(*frameFence_) < capturedFence_)) {
        throw std::runtime_error("A frame capture is still in progress");
    }

    captureState_.store(CaptureState::Requested, std::memory_order_release);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        const auto state = captureState_.load(std::memory_order_acquire);
        if (state == CaptureState::Failed) {
            captureState_.store(CaptureState::Idle, std::memory_order_release);
            throw std::runtime_error(captureError_);
        }
        if (state == CaptureState::Submitted) {
            const auto completed = core_.GetFenceValue(*frameFence_);
            if (completed == std::numeric_limits<std::uint64_t>::max()) {
                throw std::runtime_error("GPU device was lost during frame capture");
            }
            if (completed >= capturedFence_) {
                const auto unmap = [this](const std::uint8_t*) {
                    core_.UnmapBuffer(*readback_);
                    captureState_.store(CaptureState::Idle, std::memory_order_release);
                };
                const std::unique_ptr<const std::uint8_t, decltype(unmap)> pixels(
                    static_cast<const std::uint8_t*>(core_.MapBuffer(*readback_, 0, readbackBytes_)), unmap);
                if (!pixels) {
                    captureState_.store(CaptureState::Idle, std::memory_order_release);
                    throw std::runtime_error("Could not map the frame readback buffer");
                }
                auto view = capturedPixels_;
                view.rgba = pixels.get();
                readPixels(view);
                return;
            }
        }
        std::this_thread::sleep_for(2ms);
    }

    auto requested = CaptureState::Requested;
    captureState_.compare_exchange_strong(requested, CaptureState::Idle, std::memory_order_release);
    throw std::runtime_error(stop.stop_requested() ? "Frame capture cancelled" : "Timed out waiting for a frame");
}
#endif

} // namespace gck
