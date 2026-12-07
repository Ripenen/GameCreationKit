#pragma once

#include "Export.hpp"
#include "low/NriUnique.hpp"
#include "platform/Window.hpp"

#include <NRI.h>
#include <Extensions/NRIHelper.h>
#include <Extensions/NRISwapChain.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>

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
    nri::AccessLayoutStage before{
        nri::AccessBits::NONE,
        nri::Layout::UNDEFINED,
        nri::StageBits::NONE,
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

struct FramePixels {
    const std::uint8_t* rgba;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t rowPitch;
};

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

    GCK_ENGINE_API const nri::CoreInterface& Core() const noexcept;
    GCK_ENGINE_API const nri::HelperInterface& Helper() const noexcept;
    GCK_ENGINE_API nri::Device& Device() const noexcept;
    GCK_ENGINE_API nri::Queue& GraphicsQueue() const noexcept;
    GCK_ENGINE_API std::uint32_t FrameSlot() const noexcept;
    GCK_ENGINE_API std::uint64_t FrameIndex() const noexcept;
    GCK_ENGINE_API float LastGpuFrameTimeMs() const noexcept;
    GCK_ENGINE_API nri::Format ColorFormat() const noexcept;

    GCK_ENGINE_API void EnsureSwapChain(WindowSize size);
    GCK_ENGINE_API void WaitIdle() const;
    GCK_ENGINE_API void UploadResources(std::span<const TextureUploadSlice> textures, std::span<const BufferUploadSlice> buffers);
    GCK_ENGINE_API void ExecuteImmediate(const std::function<void(nri::CommandBuffer&)>& record);
    GCK_ENGINE_API void CopyBufferRegion(nri::Buffer& dst, std::uint64_t dstOffset, const nri::Buffer& src, std::uint64_t srcOffset,
        std::uint64_t size, nri::AccessStage srcBefore, nri::AccessStage dstAfter);
    GCK_ENGINE_API void RenderAndPresent(WindowSize size, const DrawCommands& draw, const PrePassCommands& prePass = {},
        bool clearColor = true);

    // Schedules NRI resources to be destroyed after all currently in-flight/recording frames complete.
    GCK_ENGINE_API void DeferRelease(NriBuffer&& buffer);
    GCK_ENGINE_API void DeferRelease(NriTexture&& texture);
    GCK_ENGINE_API void DeferRelease(NriDescriptor&& descriptor);
    GCK_ENGINE_API void DeferRelease(NriPipeline&& pipeline);

    GCK_ENGINE_API void CaptureFrame(std::stop_token stop, const std::function<void(const FramePixels&)>& readPixels);

private:
    struct Impl;
    explicit GpuContext(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace gck
