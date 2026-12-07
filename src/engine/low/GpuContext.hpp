#pragma once

#include "Export.hpp"
#include "platform/Window.hpp"

#include <NRI.h>
#include <Extensions/NRIHelper.h>
#include <Extensions/NRISwapChain.h>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#ifdef GCK_ENABLE_MCP
#include <atomic>
#include <stop_token>
#endif

namespace gck {

GCK_ENGINE_API void CheckNri(nri::Result result, const char* operation);

constexpr std::uint64_t AlignUp(std::uint64_t value, std::uint64_t alignment) noexcept {
    return alignment <= 1 ? value : ((value + alignment - 1) / alignment) * alignment;
}

struct TextureUploadSlice {
    nri::Texture* dst = nullptr;
    const void* data = nullptr;
    std::uint32_t rowPitch = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t rowCount = 0; // 0 = auto (height for uncompressed, ceil(height / blockHeight) for BCn)
    std::uint16_t mipOffset = 0;
    std::uint16_t layerOffset = 0;
    nri::AccessLayoutStage after{
        nri::AccessBits::SHADER_RESOURCE,
        nri::Layout::SHADER_RESOURCE,
        nri::StageBits::FRAGMENT_SHADER,
    };
};

struct BufferUploadSlice {
    nri::Buffer* dst = nullptr;
    std::uint64_t dstOffset = 0;
    const void* data = nullptr;
    std::uint64_t size = 0;
    nri::AccessStage before{nri::AccessBits::NONE, nri::StageBits::NONE};
    nri::AccessStage after{
        nri::AccessBits::VERTEX_BUFFER | nri::AccessBits::INDEX_BUFFER,
        nri::StageBits::INDEX_INPUT | nri::StageBits::VERTEX_SHADER,
    };
};

#ifdef GCK_ENABLE_MCP
struct FramePixels {
    const std::uint8_t* rgba;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t rowPitch;
};
#endif

class GpuContext final {
public:
    using PrePassCommands = std::function<void(nri::CommandBuffer&, WindowSize)>;
    using DrawCommands = std::function<void(nri::CommandBuffer&, WindowSize, nri::Format)>;
    static constexpr std::uint32_t FramesInFlight = 2;
    static constexpr nri::Format DepthFormat = nri::Format::D32_SFLOAT;

    GCK_ENGINE_API static std::unique_ptr<GpuContext> Create(const Window& window);
    GCK_ENGINE_API ~GpuContext();

    GpuContext(const GpuContext&) = delete;
    GpuContext& operator=(const GpuContext&) = delete;

    const nri::CoreInterface& Core() const noexcept { return core_; }
    const nri::HelperInterface& Helper() const noexcept { return helper_; }
    nri::Device& Device() const noexcept { return *device_; }
    nri::Queue& GraphicsQueue() const noexcept { return *queue_; }
    std::uint32_t FrameSlot() const noexcept { return frameSlot_; }
    float LastGpuFrameTimeMs() const noexcept { return lastGpuFrameTimeMs_; }
    nri::Format ColorFormat() const noexcept { return colorFormat_; }

    GCK_ENGINE_API void EnsureSwapChain(WindowSize size);
    GCK_ENGINE_API void WaitIdle() const;
    GCK_ENGINE_API void UploadResources(std::span<const TextureUploadSlice> textures, std::span<const BufferUploadSlice> buffers);
    GCK_ENGINE_API void ExecuteImmediate(const std::function<void(nri::CommandBuffer&)>& record);
    GCK_ENGINE_API void CopyBufferRegion(nri::Buffer& dst, std::uint64_t dstOffset, const nri::Buffer& src, std::uint64_t srcOffset,
        std::uint64_t size, nri::AccessStage srcBefore, nri::AccessStage dstAfter);
    GCK_ENGINE_API void RenderAndPresent(WindowSize size, const DrawCommands& draw, const PrePassCommands& prePass = {},
        bool clearColor = true);
#ifdef GCK_ENABLE_MCP
    GCK_ENGINE_API void CaptureFrame(std::stop_token stop, const std::function<void(const FramePixels&)>& readPixels);
#endif

private:
    struct FrameResources {
        nri::CommandAllocator* allocator = nullptr;
        nri::CommandBuffer* commandBuffer = nullptr;
        bool hasTimestampResult = false;
    };

    explicit GpuContext(const Window& window);

    void Initialize();
    void CreateTargets(WindowSize size);
    void DestroyTargets();
    void EnsureUploadStagingCapacity(std::uint64_t requiredBytes);
    void RecordFrame(nri::CommandBuffer& commandBuffer, std::uint32_t imageIndex, const DrawCommands& draw,
        const PrePassCommands& prePass, bool clearColor);

    const Window& window_;
    nri::CoreInterface core_{};
    nri::HelperInterface helper_{};
    nri::SwapChainInterface swapChainApi_{};
    nri::Device* device_ = nullptr;
    nri::Queue* queue_ = nullptr;
    std::array<FrameResources, FramesInFlight> frames_{};
    std::uint32_t frameSlot_ = 0;
    nri::Fence* frameFence_ = nullptr;
    nri::Fence* swapChainSemaphore_ = nullptr;
    std::uint64_t submittedFrame_ = 0;

    nri::CommandAllocator* uploadAllocator_ = nullptr;
    nri::CommandBuffer* uploadCommandBuffer_ = nullptr;
    nri::Fence* uploadFence_ = nullptr;
    std::uint64_t uploadFenceValue_ = 0;
    nri::Buffer* uploadStaging_ = nullptr;
    std::uint64_t uploadStagingCapacity_ = 0;

    WindowSize size_{};
    nri::Format colorFormat_ = nri::Format::UNKNOWN;
    nri::SwapChain* swapChain_ = nullptr;
    nri::Texture* const* colors_ = nullptr;
    std::vector<nri::Descriptor*> colorViews_;

    nri::QueryPool* timestampPool_ = nullptr;
    nri::Buffer* timestampReadback_ = nullptr;
    const std::uint64_t* timestampMapped_ = nullptr;
    std::uint64_t timestampFrequencyHz_ = 0;
    float lastGpuFrameTimeMs_ = 0.0f;

#ifdef GCK_ENABLE_MCP
    void RecordCapture(nri::CommandBuffer& commandBuffer, nri::TextureBarrierDesc& colorBarrier);

    enum class CaptureState { Idle, Requested, Recording, Submitted, Failed };
    std::atomic<CaptureState> captureState_{CaptureState::Idle};
    nri::Buffer* readback_ = nullptr;
    std::uint32_t readbackCapacity_ = 0;
    std::uint32_t readbackBytes_ = 0;
    FramePixels capturedPixels_{};
    std::uint64_t capturedFence_ = 0;
    const char* captureError_ = nullptr;
#endif
};

} // namespace gck
