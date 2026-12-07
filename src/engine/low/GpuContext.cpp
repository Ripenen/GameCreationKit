#include "low/GpuContext.hpp"

#include <Extensions/NRIDeviceCreation.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace gck {
namespace {

constexpr nri::Color32f ClearColor{0.025f, 0.06f, 0.11f, 1.0f};

struct TextureStagingPlan {
    std::uint32_t sliceIndex = 0;
    std::uint64_t offset = 0;
    std::uint32_t srcRowPitch = 0;
    std::uint32_t rowCount = 0;
    std::uint32_t alignedRowPitch = 0;
    std::uint32_t alignedSlicePitch = 0;
    std::uint32_t regionWidth = 0;
    std::uint32_t regionHeight = 0;
};

struct BufferStagingPlan {
    std::uint32_t sliceIndex = 0;
    std::uint64_t offset = 0;
};

struct FrameResources {
    NriCommandAllocator allocator;
    NriCommandBuffer commandBuffer;
    bool hasTimestampResult = false;
};

struct DeferredReleaseBatch {
    std::uint64_t retireFence = 0;
    std::vector<NriBuffer> buffers;
    std::vector<NriTexture> textures;
    std::vector<NriDescriptor> descriptors;
    std::vector<NriPipeline> pipelines;
};

} // namespace

void CheckNri(nri::Result result, const char* operation) {
    if (result != nri::Result::SUCCESS) {
        throw std::runtime_error(std::string(operation) + " (NRI result " +
            std::to_string(static_cast<int>(result)) + ")");
    }
}

struct GpuContext::Impl final {
    explicit Impl(const Window& win) : window(win) {
        nri::DeviceCreationDesc deviceDesc{};
        deviceDesc.graphicsAPI = nri::GraphicsAPI::D3D12;
#ifndef NDEBUG
        deviceDesc.enableNRIValidation = true;
#endif
        CheckNri(nri::nriCreateDevice(deviceDesc, device), "Create D3D12 device");
        CheckNri(nri::nriGetInterface(*device, NRI_INTERFACE(nri::CoreInterface), &core), "Get NRI core interface");
        CheckNri(nri::nriGetInterface(*device, NRI_INTERFACE(nri::HelperInterface), &helper),
            "Get NRI helper interface");
        CheckNri(nri::nriGetInterface(*device, NRI_INTERFACE(nri::SwapChainInterface), &swapChainApi),
            "Get NRI swap chain interface");
        CheckNri(core.GetQueue(*device, nri::QueueType::GRAPHICS, 0, queue), "Get graphics queue");

        for (auto& frame : frames) {
            CheckNri(core.CreateCommandAllocator(*queue, frame.allocator.Out(core)), "Create frame command allocator");
            CheckNri(core.CreateCommandBuffer(*frame.allocator, frame.commandBuffer.Out(core)),
                "Create frame command buffer");
        }
        CheckNri(core.CreateFence(*device, {}, frameFence.Out(core)), "Create frame fence");
        CheckNri(core.CreateFence(*device, {nri::SWAPCHAIN_SEMAPHORE}, swapChainSemaphore.Out(core)),
            "Create swap chain semaphore");

        CheckNri(core.CreateCommandAllocator(*queue, uploadAllocator.Out(core)), "Create upload command allocator");
        CheckNri(core.CreateCommandBuffer(*uploadAllocator, uploadCommandBuffer.Out(core)),
            "Create upload command buffer");
        CheckNri(core.CreateFence(*device, {}, uploadFence.Out(core)), "Create upload fence");

        const auto& devDesc = core.GetDeviceDesc(*device);
        if (devDesc.features.timestamp && devDesc.other.timestampFrequencyHz > 0) {
            timestampFrequencyHz = devDesc.other.timestampFrequencyHz;
            const nri::QueryPoolDesc queryDesc{
                .queryType = nri::QueryType::TIMESTAMP,
                .capacity = FramesInFlight * 2,
            };
            CheckNri(core.CreateQueryPool(*device, queryDesc, timestampPool.Out(core)),
                "Create GPU timestamp query pool");

            const std::uint64_t tsBytes = static_cast<std::uint64_t>(FramesInFlight) * 2u * sizeof(std::uint64_t);
            CheckNri(core.CreateCommittedBuffer(*device, nri::MemoryLocation::HOST_READBACK, 0.0f,
                {.size = tsBytes}, timestampReadback.Out(core)), "Create GPU timestamp readback buffer");
            timestampMapped = static_cast<const std::uint64_t*>(core.MapBuffer(*timestampReadback, 0, tsBytes));
            if (!timestampMapped) {
                throw std::runtime_error("Could not map GPU timestamp readback buffer");
            }
        }
    }

    ~Impl() {
        if (queue) {
            core.QueueWaitIdle(queue);
        }
        {
            std::lock_guard<std::mutex> lock(deferredMutex);
            deferredQueue.clear();
        }
        if (timestampMapped && timestampReadback) {
            core.UnmapBuffer(*timestampReadback);
            timestampMapped = nullptr;
        }
        timestampReadback.Reset();
        timestampPool.Reset();
        readback.Reset();
        DestroyTargets();
        uploadStaging.Reset();
        uploadFence.Reset();
        uploadCommandBuffer.Reset();
        uploadAllocator.Reset();
        swapChainSemaphore.Reset();
        frameFence.Reset();
        for (auto& frame : frames) {
            frame.commandBuffer.Reset();
            frame.allocator.Reset();
        }
        if (device) {
            nri::nriDestroyDevice(device);
            device = nullptr;
        }
    }

    void WaitIdle() {
        if (queue) {
            CheckNri(core.QueueWaitIdle(queue), "Wait for graphics queue idle");
        }
        std::vector<DeferredReleaseBatch> toDestroy;
        {
            std::lock_guard<std::mutex> lock(deferredMutex);
            toDestroy.swap(deferredQueue);
        }
        toDestroy.clear();
    }

    void CollectRetired(std::uint64_t completedFence) {
        std::vector<DeferredReleaseBatch> ready;
        {
            std::lock_guard<std::mutex> lock(deferredMutex);
            auto it = deferredQueue.begin();
            while (it != deferredQueue.end()) {
                if (it->retireFence <= completedFence) {
                    ready.push_back(std::move(*it));
                    it = deferredQueue.erase(it);
                } else {
                    ++it;
                }
            }
        }
        ready.clear();
    }

    DeferredReleaseBatch& AcquireRetireBatchLocked(std::uint64_t retireFence) {
        if (!deferredQueue.empty() && deferredQueue.back().retireFence == retireFence) {
            return deferredQueue.back();
        }
        DeferredReleaseBatch batch{};
        batch.retireFence = retireFence;
        deferredQueue.push_back(std::move(batch));
        return deferredQueue.back();
    }

    void EnsureUploadStagingCapacity(std::uint64_t requiredBytes) {
        if (requiredBytes <= uploadStagingCapacity) {
            return;
        }
        const std::uint64_t newCapacity = std::max<std::uint64_t>(requiredBytes, 256ull * 1024ull);
        NriBuffer buffer;
        CheckNri(core.CreateCommittedBuffer(*device, nri::MemoryLocation::HOST_UPLOAD, 0.0f, {.size = newCapacity},
            buffer.Out(core)), "Create upload staging buffer");
        uploadStaging = std::move(buffer);
        uploadStagingCapacity = newCapacity;
    }

    void CreateTargets(WindowSize newSize) {
        if (newSize.width > std::numeric_limits<nri::Dim_t>::max() ||
            newSize.height > std::numeric_limits<nri::Dim_t>::max()) {
            throw std::runtime_error("Window dimensions exceed NRI's texture dimension range");
        }

        nri::SwapChainDesc swapChainDesc{};
        swapChainDesc.window.windows.hwnd = window.NativeHandle();
        swapChainDesc.queue = queue;
        swapChainDesc.width = static_cast<nri::Dim_t>(newSize.width);
        swapChainDesc.height = static_cast<nri::Dim_t>(newSize.height);
        swapChainDesc.textureNum = FramesInFlight + 1;
        swapChainDesc.format = nri::SwapChainFormat::BT709_G22_8BIT;
        swapChainDesc.flags = nri::SwapChainBits::VSYNC;
        CheckNri(swapChainApi.CreateSwapChain(*device, swapChainDesc, swapChain), "Create swap chain");

        std::uint32_t imageCount = 0;
        colors = swapChainApi.GetSwapChainTextures(*swapChain, imageCount);
        if (!colors || imageCount == 0) {
            throw std::runtime_error("Swap chain has no color textures");
        }
        colorFormat = core.GetTextureDesc(*colors[0]).format;

        colorViews.resize(imageCount);
        for (std::uint32_t i = 0; i < imageCount; ++i) {
            nri::TextureViewDesc view{};
            view.texture = colors[i];
            view.type = nri::TextureView::COLOR_ATTACHMENT;
            CheckNri(core.CreateTextureView(view, colorViews[i].Out(core)), "Create color attachment view");
        }

        size = newSize;
    }

    void DestroyTargets() {
        colorViews.clear();
        if (swapChain) {
            swapChainApi.DestroySwapChain(swapChain);
            swapChain = nullptr;
        }
        colors = nullptr;
        size = {};
    }

    void RecreateSwapChain(WindowSize newSize) {
        WaitIdle();
        DestroyTargets();
        if (newSize.width > 0 && newSize.height > 0) {
            CreateTargets(newSize);
        }
    }

    void RecordFrame(nri::CommandBuffer& commandBuffer, std::uint32_t imageIndex, const DrawCommands& draw,
        const PrePassCommands& prePass, bool clearColor) {
        if (timestampPool) {
            core.CmdResetQueries(commandBuffer, *timestampPool, frameSlot * 2u, 2u);
            core.CmdEndQuery(commandBuffer, *timestampPool, frameSlot * 2u + 0u);
        }

        if (prePass) {
            prePass(commandBuffer, size);
        }

        constexpr nri::AccessLayoutStage present{
            nri::AccessBits::NONE, nri::Layout::PRESENT, nri::StageBits::NONE};
        constexpr nri::AccessLayoutStage colorWrite{
            nri::AccessBits::COLOR_ATTACHMENT_WRITE, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};

        nri::TextureBarrierDesc colorBarrier{};
        colorBarrier.texture = colors[imageIndex];
        colorBarrier.before = present;
        colorBarrier.after = colorWrite;
        colorBarrier.mipNum = 1;
        colorBarrier.layerNum = 1;
        colorBarrier.planes = nri::PlaneBits::COLOR;

        nri::BarrierDesc transitions{};
        transitions.textures = &colorBarrier;
        transitions.textureNum = 1;
        core.CmdBarrier(commandBuffer, transitions);

        nri::AttachmentDesc color{};
        color.descriptor = colorViews[imageIndex].Get();
        color.clearValue.color.f = ClearColor;
        color.loadOp = clearColor ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        color.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc rendering{};
        rendering.colors = &color;
        rendering.colorNum = 1;
        core.CmdBeginRendering(commandBuffer, rendering);

        const nri::Viewport viewport{
            .width = static_cast<float>(size.width),
            .height = static_cast<float>(size.height),
            .depthMax = 1.0f,
        };
        const nri::Rect scissor{
            .width = static_cast<nri::Dim_t>(size.width),
            .height = static_cast<nri::Dim_t>(size.height),
        };
        core.CmdSetViewports(commandBuffer, &viewport, 1);
        core.CmdSetScissors(commandBuffer, &scissor, 1);

        draw(commandBuffer, size, colorFormat);
        core.CmdEndRendering(commandBuffer);

        colorBarrier.before = colorWrite;
#ifdef GCK_ENABLE_MCP
        if (captureState.load(std::memory_order_relaxed) == CaptureState::Requested) {
            RecordCapture(commandBuffer, colorBarrier);
        }
#endif
        colorBarrier.after = present;
        core.CmdBarrier(commandBuffer, transitions);

        if (timestampPool) {
            core.CmdEndQuery(commandBuffer, *timestampPool, frameSlot * 2u + 1u);
            core.CmdCopyQueries(commandBuffer, *timestampPool, frameSlot * 2u, 2u, *timestampReadback,
                static_cast<std::uint64_t>(frameSlot) * 2u * sizeof(std::uint64_t));
            frames[frameSlot].hasTimestampResult = true;
        }
    }

#ifdef GCK_ENABLE_MCP
    void RecordCapture(nri::CommandBuffer& commandBuffer, nri::TextureBarrierDesc& colorBarrier) {
        auto requested = CaptureState::Requested;
        if (!captureState.compare_exchange_strong(requested, CaptureState::Recording, std::memory_order_acquire)) {
            return;
        }

        const auto fail = [this](const char* message) {
            captureError = message;
            captureState.store(CaptureState::Failed, std::memory_order_release);
        };

        const auto& color = core.GetTextureDesc(*colorBarrier.texture);
        if (color.format != nri::Format::RGBA8_UNORM && color.format != nri::Format::RGBA8_SRGB) {
            fail("Frame capture requires an RGBA8 swap chain");
            return;
        }

        const auto& alignment = core.GetDeviceDesc(*device).memoryAlignment;
        const auto rowPitch = AlignUp(static_cast<std::uint64_t>(color.width) * 4u, alignment.uploadBufferTextureRow);
        const auto bytes = AlignUp(rowPitch * color.height, alignment.uploadBufferTextureSlice);
        if (bytes > std::numeric_limits<std::uint32_t>::max()) {
            fail("Frame is too large to capture");
            return;
        }

        if (bytes > readbackCapacity) {
            NriBuffer buffer;
            const nri::BufferDesc desc{.size = bytes};
            if (core.CreateCommittedBuffer(*device, nri::MemoryLocation::HOST_READBACK, 0.0f, desc, buffer.Out(core)) !=
                nri::Result::SUCCESS) {
                fail("Could not allocate the frame readback buffer");
                return;
            }
            readback = std::move(buffer);
            readbackCapacity = static_cast<std::uint32_t>(bytes);
        }

        constexpr nri::AccessLayoutStage copySource{
            nri::AccessBits::COPY_SOURCE, nri::Layout::COPY_SOURCE, nri::StageBits::COPY};
        colorBarrier.after = copySource;
        core.CmdBarrier(commandBuffer, {.textures = &colorBarrier, .textureNum = 1});

        readbackBytes = static_cast<std::uint32_t>(bytes);
        capturedPixels = {nullptr, color.width, color.height, static_cast<std::uint32_t>(rowPitch)};
        const nri::TextureDataLayoutDesc layout{0, capturedPixels.rowPitch, readbackBytes};
        const nri::TextureRegionDesc region{.width = color.width, .height = color.height, .depth = 1,
            .planes = nri::PlaneBits::COLOR};
        core.CmdReadbackTextureToBuffer(commandBuffer, *readback, layout, *colorBarrier.texture, region);
        colorBarrier.before = copySource;
    }
#endif

    const Window& window;
    nri::CoreInterface core{};
    nri::HelperInterface helper{};
    nri::SwapChainInterface swapChainApi{};
    nri::Device* device = nullptr;
    nri::Queue* queue = nullptr;
    std::array<FrameResources, FramesInFlight> frames{};
    std::uint32_t frameSlot = 0;
    NriFence frameFence;
    NriFence swapChainSemaphore;
    std::uint64_t submittedFrame = 0;

    NriCommandAllocator uploadAllocator;
    NriCommandBuffer uploadCommandBuffer;
    NriFence uploadFence;
    std::uint64_t uploadFenceValue = 0;
    NriBuffer uploadStaging;
    std::uint64_t uploadStagingCapacity = 0;

    WindowSize size{};
    nri::Format colorFormat = nri::Format::UNKNOWN;
    nri::SwapChain* swapChain = nullptr;
    nri::Texture* const* colors = nullptr;
    std::vector<NriDescriptor> colorViews;

    NriQueryPool timestampPool;
    NriBuffer timestampReadback;
    const std::uint64_t* timestampMapped = nullptr;
    std::uint64_t timestampFrequencyHz = 0;
    float lastGpuFrameTimeMs = 0.0f;

    std::mutex deferredMutex;
    std::vector<DeferredReleaseBatch> deferredQueue;

    // Reusable scratch vectors for UploadResources (zero per-call heap churn).
    std::vector<TextureStagingPlan> texPlansScratch;
    std::vector<BufferStagingPlan> bufPlansScratch;
    std::vector<nri::TextureBarrierDesc> preTexBarriersScratch;
    std::vector<nri::BufferBarrierDesc> preBufBarriersScratch;
    std::vector<nri::TextureBarrierDesc> postTexBarriersScratch;
    std::vector<nri::BufferBarrierDesc> postBufBarriersScratch;

    enum class CaptureState { Idle, Requested, Recording, Submitted, Failed };
    std::atomic<CaptureState> captureState{CaptureState::Idle};
    NriBuffer readback;
    std::uint32_t readbackCapacity = 0;
    std::uint32_t readbackBytes = 0;
    FramePixels capturedPixels{};
    std::uint64_t capturedFence = 0;
    const char* captureError = nullptr;
};

GpuContext::GpuContext(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

GpuContext::~GpuContext() = default;

std::unique_ptr<GpuContext> GpuContext::Create(const Window& window) {
    return std::unique_ptr<GpuContext>(new GpuContext(std::make_unique<Impl>(window)));
}

const nri::CoreInterface& GpuContext::Core() const noexcept { return impl_->core; }
const nri::HelperInterface& GpuContext::Helper() const noexcept { return impl_->helper; }
nri::Device& GpuContext::Device() const noexcept { return *impl_->device; }
nri::Queue& GpuContext::GraphicsQueue() const noexcept { return *impl_->queue; }
std::uint32_t GpuContext::FrameSlot() const noexcept { return impl_->frameSlot; }
std::uint64_t GpuContext::FrameIndex() const noexcept { return impl_->submittedFrame; }
float GpuContext::LastGpuFrameTimeMs() const noexcept { return impl_->lastGpuFrameTimeMs; }
nri::Format GpuContext::ColorFormat() const noexcept { return impl_->colorFormat; }

void GpuContext::WaitIdle() const {
    impl_->WaitIdle();
}

void GpuContext::DeferRelease(NriBuffer&& buffer) {
    if (!buffer) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->deferredMutex);
    impl_->AcquireRetireBatchLocked(impl_->submittedFrame + 1u).buffers.push_back(std::move(buffer));
}

void GpuContext::DeferRelease(NriTexture&& texture) {
    if (!texture) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->deferredMutex);
    impl_->AcquireRetireBatchLocked(impl_->submittedFrame + 1u).textures.push_back(std::move(texture));
}

void GpuContext::DeferRelease(NriDescriptor&& descriptor) {
    if (!descriptor) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->deferredMutex);
    impl_->AcquireRetireBatchLocked(impl_->submittedFrame + 1u).descriptors.push_back(std::move(descriptor));
}

void GpuContext::DeferRelease(NriPipeline&& pipeline) {
    if (!pipeline) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->deferredMutex);
    impl_->AcquireRetireBatchLocked(impl_->submittedFrame + 1u).pipelines.push_back(std::move(pipeline));
}

void GpuContext::UploadResources(std::span<const TextureUploadSlice> textures,
    std::span<const BufferUploadSlice> buffers) {
    if (textures.empty() && buffers.empty()) {
        return;
    }

    auto& core = impl_->core;
    const auto& alignment = core.GetDeviceDesc(*impl_->device).memoryAlignment;
    const std::uint64_t rowAlignment = std::max<std::uint64_t>(alignment.uploadBufferTextureRow, 256u);
    const std::uint64_t sliceAlignment = std::max<std::uint64_t>(alignment.uploadBufferTextureSlice, 512u);

    auto& texPlans = impl_->texPlansScratch;
    auto& bufPlans = impl_->bufPlansScratch;
    texPlans.clear();
    bufPlans.clear();

    std::uint64_t totalStagingBytes = 0;
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& tex = textures[i];
        if (!tex.dst || tex.width == 0 || tex.height == 0) {
            continue;
        }
        if (!tex.data) {
            throw std::invalid_argument("TextureUploadSlice has null data with non-zero dimensions");
        }

        const nri::TextureDesc& texDesc = core.GetTextureDesc(*tex.dst);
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
        if (rowCount == 0 || srcRowPitch == 0) {
            continue;
        }

        // D3D12 PlacedFootprint requires BCn region dimensions to be multiples of the block size.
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
            static_cast<std::uint32_t>(i),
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

    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto& buf = buffers[i];
        if (!buf.dst || buf.size == 0) {
            continue;
        }
        if (!buf.data) {
            throw std::invalid_argument("BufferUploadSlice has null data with non-zero size");
        }
        totalStagingBytes = AlignUp(totalStagingBytes, 16);
        bufPlans.push_back({static_cast<std::uint32_t>(i), totalStagingBytes});
        totalStagingBytes += buf.size;
    }

    if (totalStagingBytes == 0 || (texPlans.empty() && bufPlans.empty())) {
        return;
    }

    impl_->EnsureUploadStagingCapacity(totalStagingBytes);
    auto* mapped = static_cast<std::uint8_t*>(core.MapBuffer(*impl_->uploadStaging, 0, totalStagingBytes));
    if (!mapped) {
        throw std::runtime_error("Could not map upload staging buffer");
    }

    for (const auto& plan : texPlans) {
        const auto& tex = textures[plan.sliceIndex];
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
    for (const auto& plan : bufPlans) {
        const auto& buf = buffers[plan.sliceIndex];
        std::memcpy(mapped + plan.offset, buf.data, static_cast<std::size_t>(buf.size));
    }
    core.UnmapBuffer(*impl_->uploadStaging);

    core.ResetCommandAllocator(*impl_->uploadAllocator);
    CheckNri(core.BeginCommandBuffer(*impl_->uploadCommandBuffer, nullptr), "Begin upload command buffer");

    constexpr nri::AccessLayoutStage texCopyDst{
        nri::AccessBits::COPY_DESTINATION, nri::Layout::COPY_DESTINATION, nri::StageBits::COPY};
    constexpr nri::AccessStage bufCopyDst{nri::AccessBits::COPY_DESTINATION, nri::StageBits::COPY};

    auto& preTexBarriers = impl_->preTexBarriersScratch;
    auto& preBufBarriers = impl_->preBufBarriersScratch;
    auto& postTexBarriers = impl_->postTexBarriersScratch;
    auto& postBufBarriers = impl_->postBufBarriersScratch;
    preTexBarriers.clear();
    preBufBarriers.clear();
    postTexBarriers.clear();
    postBufBarriers.clear();

    const auto mergeAccessStage = [](nri::AccessStage& dst, const nri::AccessStage& src) noexcept {
        dst.access = static_cast<nri::AccessBits>(
            static_cast<std::uint32_t>(dst.access) | static_cast<std::uint32_t>(src.access));
        dst.stages = static_cast<nri::StageBits>(
            static_cast<std::uint32_t>(dst.stages) | static_cast<std::uint32_t>(src.stages));
    };

    for (const auto& plan : texPlans) {
        const auto& tex = textures[plan.sliceIndex];
        const auto it = std::find_if(preTexBarriers.begin(), preTexBarriers.end(),
            [&](const nri::TextureBarrierDesc& existing) {
                return existing.texture == tex.dst &&
                    existing.mipOffset == static_cast<nri::Dim_t>(tex.mipOffset) &&
                    existing.layerOffset == static_cast<nri::Dim_t>(tex.layerOffset);
            });
        if (it == preTexBarriers.end()) {
            preTexBarriers.push_back({
                .texture = tex.dst,
                .before = tex.before,
                .after = texCopyDst,
                .mipOffset = static_cast<nri::Dim_t>(tex.mipOffset),
                .mipNum = 1,
                .layerOffset = static_cast<nri::Dim_t>(tex.layerOffset),
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            });
        }
    }

    for (const auto& plan : bufPlans) {
        const auto& buf = buffers[plan.sliceIndex];
        if (buf.before.access == nri::AccessBits::NONE && buf.before.stages == nri::StageBits::NONE) {
            continue;
        }
        const auto it = std::find_if(preBufBarriers.begin(), preBufBarriers.end(),
            [&](const nri::BufferBarrierDesc& existing) { return existing.buffer == buf.dst; });
        if (it == preBufBarriers.end()) {
            preBufBarriers.push_back({
                .buffer = buf.dst,
                .before = buf.before,
                .after = bufCopyDst,
            });
        } else {
            mergeAccessStage(it->before, buf.before);
        }
    }

    if (!preTexBarriers.empty() || !preBufBarriers.empty()) {
        core.CmdBarrier(*impl_->uploadCommandBuffer, {
            .buffers = preBufBarriers.empty() ? nullptr : preBufBarriers.data(),
            .bufferNum = static_cast<std::uint32_t>(preBufBarriers.size()),
            .textures = preTexBarriers.empty() ? nullptr : preTexBarriers.data(),
            .textureNum = static_cast<std::uint32_t>(preTexBarriers.size()),
        });
    }

    for (const auto& plan : texPlans) {
        const auto& tex = textures[plan.sliceIndex];
        const nri::TextureRegionDesc region{
            .width = static_cast<nri::Dim_t>(plan.regionWidth),
            .height = static_cast<nri::Dim_t>(plan.regionHeight),
            .depth = 1,
            .mipOffset = static_cast<nri::Dim_t>(tex.mipOffset),
            .layerOffset = static_cast<nri::Dim_t>(tex.layerOffset),
            .planes = nri::PlaneBits::COLOR,
        };
        const nri::TextureDataLayoutDesc layout{plan.offset, plan.alignedRowPitch, plan.alignedSlicePitch};
        core.CmdUploadBufferToTexture(*impl_->uploadCommandBuffer, *tex.dst, region, *impl_->uploadStaging, layout);
    }

    for (const auto& plan : bufPlans) {
        const auto& buf = buffers[plan.sliceIndex];
        core.CmdCopyBuffer(*impl_->uploadCommandBuffer, *buf.dst, buf.dstOffset, *impl_->uploadStaging,
            plan.offset, buf.size);
    }

    for (const auto& plan : texPlans) {
        const auto& tex = textures[plan.sliceIndex];
        const auto it = std::find_if(postTexBarriers.begin(), postTexBarriers.end(),
            [&](const nri::TextureBarrierDesc& existing) {
                return existing.texture == tex.dst &&
                    existing.mipOffset == static_cast<nri::Dim_t>(tex.mipOffset) &&
                    existing.layerOffset == static_cast<nri::Dim_t>(tex.layerOffset);
            });
        if (it == postTexBarriers.end()) {
            postTexBarriers.push_back({
                .texture = tex.dst,
                .before = texCopyDst,
                .after = tex.after,
                .mipOffset = static_cast<nri::Dim_t>(tex.mipOffset),
                .mipNum = 1,
                .layerOffset = static_cast<nri::Dim_t>(tex.layerOffset),
                .layerNum = 1,
                .planes = nri::PlaneBits::COLOR,
            });
        }
    }

    for (const auto& plan : bufPlans) {
        const auto& buf = buffers[plan.sliceIndex];
        const auto it = std::find_if(postBufBarriers.begin(), postBufBarriers.end(),
            [&](const nri::BufferBarrierDesc& existing) { return existing.buffer == buf.dst; });
        if (it == postBufBarriers.end()) {
            postBufBarriers.push_back({
                .buffer = buf.dst,
                .before = bufCopyDst,
                .after = buf.after,
            });
        } else {
            mergeAccessStage(it->after, buf.after);
        }
    }

    core.CmdBarrier(*impl_->uploadCommandBuffer, {
        .buffers = postBufBarriers.empty() ? nullptr : postBufBarriers.data(),
        .bufferNum = static_cast<std::uint32_t>(postBufBarriers.size()),
        .textures = postTexBarriers.empty() ? nullptr : postTexBarriers.data(),
        .textureNum = static_cast<std::uint32_t>(postTexBarriers.size()),
    });

    CheckNri(core.EndCommandBuffer(*impl_->uploadCommandBuffer), "End upload command buffer");

    nri::CommandBuffer* cmdBuf = impl_->uploadCommandBuffer.Get();
    const nri::FenceSubmitDesc done{impl_->uploadFence.Get(), impl_->uploadFenceValue + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &cmdBuf,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core.QueueSubmit(*impl_->queue, submit), "Submit upload batch");
    ++impl_->uploadFenceValue;
    core.Wait(*impl_->uploadFence, impl_->uploadFenceValue);
}

void GpuContext::ExecuteImmediate(const std::function<void(nri::CommandBuffer&)>& record) {
    if (!record) {
        return;
    }
    auto& core = impl_->core;
    core.ResetCommandAllocator(*impl_->uploadAllocator);
    CheckNri(core.BeginCommandBuffer(*impl_->uploadCommandBuffer, nullptr), "Begin immediate command buffer");
    record(*impl_->uploadCommandBuffer);
    CheckNri(core.EndCommandBuffer(*impl_->uploadCommandBuffer), "End immediate command buffer");

    nri::CommandBuffer* cmdBuf = impl_->uploadCommandBuffer.Get();
    const nri::FenceSubmitDesc done{impl_->uploadFence.Get(), impl_->uploadFenceValue + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &cmdBuf,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core.QueueSubmit(*impl_->queue, submit), "Submit immediate commands");
    ++impl_->uploadFenceValue;
    core.Wait(*impl_->uploadFence, impl_->uploadFenceValue);
}

void GpuContext::CopyBufferRegion(nri::Buffer& dst, std::uint64_t dstOffset, const nri::Buffer& src,
    std::uint64_t srcOffset, std::uint64_t size, nri::AccessStage srcBefore, nri::AccessStage dstAfter) {
    if (size == 0) {
        return;
    }

    auto& core = impl_->core;
    core.ResetCommandAllocator(*impl_->uploadAllocator);
    CheckNri(core.BeginCommandBuffer(*impl_->uploadCommandBuffer, nullptr), "Begin buffer copy command buffer");

    const nri::BufferBarrierDesc preBarrier{
        .buffer = const_cast<nri::Buffer*>(&src),
        .before = srcBefore,
        .after = {nri::AccessBits::COPY_SOURCE, nri::StageBits::COPY},
    };
    core.CmdBarrier(*impl_->uploadCommandBuffer, {.buffers = &preBarrier, .bufferNum = 1});

    core.CmdCopyBuffer(*impl_->uploadCommandBuffer, dst, dstOffset, src, srcOffset, size);

    const nri::BufferBarrierDesc postBarrier{
        .buffer = &dst,
        .before = {nri::AccessBits::COPY_DESTINATION, nri::StageBits::COPY},
        .after = dstAfter,
    };
    core.CmdBarrier(*impl_->uploadCommandBuffer, {.buffers = &postBarrier, .bufferNum = 1});

    CheckNri(core.EndCommandBuffer(*impl_->uploadCommandBuffer), "End buffer copy command buffer");

    nri::CommandBuffer* cmdBuf = impl_->uploadCommandBuffer.Get();
    const nri::FenceSubmitDesc done{impl_->uploadFence.Get(), impl_->uploadFenceValue + 1, nri::StageBits::ALL};
    const nri::QueueSubmitDesc submit{
        .commandBuffers = &cmdBuf,
        .commandBufferNum = 1,
        .signalFences = &done,
        .signalFenceNum = 1,
    };
    CheckNri(core.QueueSubmit(*impl_->queue, submit), "Submit buffer copy");
    ++impl_->uploadFenceValue;
    core.Wait(*impl_->uploadFence, impl_->uploadFenceValue);
}

void GpuContext::EnsureSwapChain(WindowSize size) {
    if (size.width == 0 || size.height == 0) {
        return;
    }
    if (!impl_->swapChain || size != impl_->size) {
        if (impl_->swapChain) {
            impl_->RecreateSwapChain(size);
        } else {
            impl_->CreateTargets(size);
        }
    }
}

void GpuContext::RenderAndPresent(WindowSize size, const DrawCommands& draw, const PrePassCommands& prePass,
    bool clearColor) {
    if (size.width == 0 || size.height == 0) {
        return;
    }
    EnsureSwapChain(size);
    if (!impl_->swapChain) {
        return;
    }

    auto& core = impl_->core;
    if (impl_->submittedFrame >= FramesInFlight) {
        const std::uint64_t waitValue = impl_->submittedFrame - (FramesInFlight - 1);
        core.Wait(*impl_->frameFence, waitValue);
        impl_->CollectRetired(waitValue);
    }

    if (impl_->timestampMapped && impl_->frames[impl_->frameSlot].hasTimestampResult) {
        const std::uint64_t t0 = impl_->timestampMapped[impl_->frameSlot * 2u + 0u];
        const std::uint64_t t1 = impl_->timestampMapped[impl_->frameSlot * 2u + 1u];
        if (t1 > t0 && impl_->timestampFrequencyHz > 0) {
            impl_->lastGpuFrameTimeMs = static_cast<float>(
                static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(impl_->timestampFrequencyHz));
        }
    }

    std::uint32_t imageIndex = 0;
    nri::Result acqResult = impl_->swapChainApi.AcquireNextTexture(
        *impl_->swapChain, *impl_->swapChainSemaphore, imageIndex);
    if (acqResult == nri::Result::OUT_OF_DATE) {
        impl_->RecreateSwapChain(size);
        if (!impl_->swapChain) {
            return;
        }
        acqResult = impl_->swapChainApi.AcquireNextTexture(
            *impl_->swapChain, *impl_->swapChainSemaphore, imageIndex);
    }
    CheckNri(acqResult, "Acquire swap chain image");

    auto& frame = impl_->frames[impl_->frameSlot];
    core.ResetCommandAllocator(*frame.allocator);
    CheckNri(core.BeginCommandBuffer(*frame.commandBuffer, nullptr), "Begin command buffer");
    impl_->RecordFrame(*frame.commandBuffer, imageIndex, draw, prePass, clearColor);
    CheckNri(core.EndCommandBuffer(*frame.commandBuffer), "End command buffer");

    nri::CommandBuffer* cmdBuf = frame.commandBuffer.Get();
    const nri::FenceSubmitDesc done{impl_->frameFence.Get(), impl_->submittedFrame + 1, nri::StageBits::ALL};
    nri::QueueSubmitDesc submit{};
    submit.commandBuffers = &cmdBuf;
    submit.commandBufferNum = 1;
    submit.signalFences = &done;
    submit.signalFenceNum = 1;
    CheckNri(core.QueueSubmit(*impl_->queue, submit), "Submit frame commands");
    ++impl_->submittedFrame;
    impl_->frameSlot = (impl_->frameSlot + 1) % FramesInFlight;

#ifdef GCK_ENABLE_MCP
    if (impl_->captureState.load(std::memory_order_relaxed) == Impl::CaptureState::Recording) {
        impl_->capturedFence = impl_->submittedFrame;
        impl_->captureState.store(Impl::CaptureState::Submitted, std::memory_order_release);
    }
#endif

    const nri::Result presentResult = impl_->swapChainApi.QueuePresent(
        *impl_->swapChain, *impl_->swapChainSemaphore, 0);
    if (presentResult == nri::Result::OUT_OF_DATE) {
        impl_->RecreateSwapChain(size);
        return;
    }
    CheckNri(presentResult, "Present frame");
}

void GpuContext::CaptureFrame(std::stop_token stop, const std::function<void(const FramePixels&)>& readPixels) {
#ifdef GCK_ENABLE_MCP
    using namespace std::chrono_literals;
    auto& core = impl_->core;
    const auto previous = impl_->captureState.load(std::memory_order_acquire);
    if (previous == Impl::CaptureState::Recording ||
        (previous == Impl::CaptureState::Submitted && core.GetFenceValue(*impl_->frameFence) < impl_->capturedFence)) {
        throw std::runtime_error("A frame capture is still in progress");
    }

    impl_->captureState.store(Impl::CaptureState::Requested, std::memory_order_release);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        const auto state = impl_->captureState.load(std::memory_order_acquire);
        if (state == Impl::CaptureState::Failed) {
            impl_->captureState.store(Impl::CaptureState::Idle, std::memory_order_release);
            throw std::runtime_error(impl_->captureError);
        }
        if (state == Impl::CaptureState::Submitted) {
            const auto completed = core.GetFenceValue(*impl_->frameFence);
            if (completed == std::numeric_limits<std::uint64_t>::max()) {
                throw std::runtime_error("GPU device was lost during frame capture");
            }
            if (completed >= impl_->capturedFence) {
                const auto unmap = [this](const std::uint8_t*) {
                    impl_->core.UnmapBuffer(*impl_->readback);
                    impl_->captureState.store(Impl::CaptureState::Idle, std::memory_order_release);
                };
                const std::unique_ptr<const std::uint8_t, decltype(unmap)> pixels(
                    static_cast<const std::uint8_t*>(core.MapBuffer(*impl_->readback, 0, impl_->readbackBytes)), unmap);
                if (!pixels) {
                    impl_->captureState.store(Impl::CaptureState::Idle, std::memory_order_release);
                    throw std::runtime_error("Could not map the frame readback buffer");
                }
                auto view = impl_->capturedPixels;
                view.rgba = pixels.get();
                readPixels(view);
                return;
            }
        }
        std::this_thread::sleep_for(2ms);
    }

    auto requested = Impl::CaptureState::Requested;
    impl_->captureState.compare_exchange_strong(requested, Impl::CaptureState::Idle, std::memory_order_release);
    throw std::runtime_error(stop.stop_requested() ? "Frame capture cancelled" : "Timed out waiting for a frame");
#else
    (void)stop;
    (void)readPixels;
    throw std::runtime_error("Frame capture requires GCK_ENABLE_MCP");
#endif
}

} // namespace gck
