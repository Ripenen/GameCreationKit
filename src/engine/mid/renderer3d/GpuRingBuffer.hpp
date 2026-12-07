#pragma once

#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"

#include <NRI.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace gck::detail3d {

// Per-frame persistently mapped constant buffer ring with FramesInFlight frame slices
// and optional sub-slots per frame (e.g. world + viewmodel constants).
template <typename T, std::uint32_t SlotsPerFrame = 1>
class ConstantRingBuffer final {
public:
    ConstantRingBuffer() = default;
    ~ConstantRingBuffer() { Reset(nullptr); }

    ConstantRingBuffer(const ConstantRingBuffer&) = delete;
    ConstantRingBuffer& operator=(const ConstantRingBuffer&) = delete;

    void Init(GpuContext& gpu, const char* debugLabel = "ConstantRingBuffer") {
        gpu_ = &gpu;
        const auto& core = gpu.Core();
        const std::uint64_t cbAlign = std::max<std::uint64_t>(
            1, core.GetDeviceDesc(gpu.Device()).memoryAlignment.constantBufferOffset);
        slotStride_ = AlignUp(sizeof(T), cbAlign);
        const std::uint64_t totalSlots = static_cast<std::uint64_t>(GpuContext::FramesInFlight) * SlotsPerFrame;
        const std::uint64_t totalBytes = slotStride_ * totalSlots;

        NriBuffer newBuffer;
        CheckNri(core.CreateCommittedBuffer(gpu.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
            {
                .size = totalBytes,
                .usage = nri::BufferUsageBits::CONSTANT,
            }, newBuffer.Out(core)), debugLabel);

        auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
        if (!newMapped) {
            throw std::runtime_error("Could not persistently map constant ring buffer");
        }

        std::array<NriDescriptor, GpuContext::FramesInFlight * SlotsPerFrame> newViews{};
        try {
            for (std::uint32_t i = 0; i < totalSlots; ++i) {
                CheckNri(core.CreateBufferView({
                    .buffer = newBuffer.Get(),
                    .type = nri::BufferView::CONSTANT_BUFFER,
                    .offset = slotStride_ * i,
                    .size = slotStride_,
                }, newViews[i].Out(core)), debugLabel);
            }
        } catch (...) {
            core.UnmapBuffer(*newBuffer);
            throw;
        }

        if (mapped_ && buffer_) {
            core.UnmapBuffer(*buffer_);
            mapped_ = nullptr;
        }
        views_ = std::move(newViews);
        buffer_ = std::move(newBuffer);
        mapped_ = newMapped;
    }

    void Write(std::uint32_t frameSlot, const T& value, std::uint32_t subSlot = 0) noexcept {
        const std::uint32_t idx = frameSlot * SlotsPerFrame + subSlot;
        std::memcpy(mapped_ + slotStride_ * idx, &value, sizeof(T));
    }

    nri::Descriptor* View(std::uint32_t frameSlot, std::uint32_t subSlot = 0) const noexcept {
        return views_[frameSlot * SlotsPerFrame + subSlot].Get();
    }

    explicit operator bool() const noexcept { return static_cast<bool>(buffer_); }

private:
    void Reset(GpuContext*) noexcept {
        if (mapped_ && buffer_ && gpu_) {
            gpu_->Core().UnmapBuffer(*buffer_);
            mapped_ = nullptr;
        }
        gpu_ = nullptr;
    }

    GpuContext* gpu_ = nullptr;
    NriBuffer buffer_;
    std::uint8_t* mapped_ = nullptr;
    std::uint64_t slotStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight * SlotsPerFrame> views_{};
};

// Growable persistently mapped HOST_UPLOAD structured buffer ring (FramesInFlight slices).
// Defers release of retired buffers/views through GpuContext instead of stalling with WaitIdle().
template <typename T>
class MappedStructuredRingBuffer final {
public:
    MappedStructuredRingBuffer() = default;
    ~MappedStructuredRingBuffer() {
        if (mapped_ && buffer_ && gpu_) {
            gpu_->Core().UnmapBuffer(*buffer_);
            mapped_ = nullptr;
        }
    }

    MappedStructuredRingBuffer(const MappedStructuredRingBuffer&) = delete;
    MappedStructuredRingBuffer& operator=(const MappedStructuredRingBuffer&) = delete;

    // Ensures capacity for at least requiredCount elements per frame slot.
    // Returns true if a new buffer/views were allocated (caller must update descriptor sets).
    bool EnsureCapacity(GpuContext& gpu, std::uint32_t requiredCount, std::uint32_t initialMinCount = 64,
        const char* debugLabel = "StructuredRingBuffer") {
        gpu_ = &gpu;
        if (requiredCount <= capacity_ && buffer_) {
            return false;
        }

        std::uint32_t newCapacity = capacity_ ? capacity_ : std::max<std::uint32_t>(initialMinCount, 1u);
        while (newCapacity < requiredCount) {
            if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
                newCapacity = requiredCount;
                break;
            }
            newCapacity *= 2;
        }

        if (static_cast<std::uint64_t>(newCapacity) > std::numeric_limits<std::uint64_t>::max() / sizeof(T) / GpuContext::FramesInFlight) {
            throw std::overflow_error("MappedStructuredRingBuffer byte size overflow");
        }

        const auto& core = gpu.Core();
        const std::uint64_t srvAlign = std::max<std::uint64_t>(
            1, core.GetDeviceDesc(gpu.Device()).memoryAlignment.bufferShaderResourceOffset);
        const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(T), srvAlign);
        const std::uint64_t newFrameStride = AlignUp(static_cast<std::uint64_t>(newCapacity) * sizeof(T), frameAlign);
        const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

        NriBuffer newBuffer;
        CheckNri(core.CreateCommittedBuffer(gpu.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
            {
                .size = totalBytes,
                .structureStride = sizeof(T),
                .usage = nri::BufferUsageBits::SHADER_RESOURCE,
            }, newBuffer.Out(core)), debugLabel);

        auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
        if (!newMapped) {
            throw std::runtime_error("Could not persistently map structured ring buffer");
        }

        std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
        try {
            for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
                CheckNri(core.CreateBufferView({
                    .buffer = newBuffer.Get(),
                    .type = nri::BufferView::STRUCTURED_BUFFER,
                    .offset = newFrameStride * i,
                    .size = static_cast<std::uint64_t>(newCapacity) * sizeof(T),
                    .structureStride = sizeof(T),
                }, newViews[i].Out(core)), debugLabel);
            }
        } catch (...) {
            core.UnmapBuffer(*newBuffer);
            throw;
        }

        if (mapped_ && buffer_) {
            core.UnmapBuffer(*buffer_);
            mapped_ = nullptr;
        }
        for (auto& oldView : views_) {
            if (oldView) {
                gpu.DeferRelease(std::move(oldView));
            }
        }
        if (buffer_) {
            gpu.DeferRelease(std::move(buffer_));
        }

        views_ = std::move(newViews);
        buffer_ = std::move(newBuffer);
        mapped_ = newMapped;
        capacity_ = newCapacity;
        frameStride_ = newFrameStride;
        return true;
    }

    T* FramePtr(std::uint32_t frameSlot) noexcept {
        return reinterpret_cast<T*>(mapped_ + frameStride_ * frameSlot);
    }

    const T* FramePtr(std::uint32_t frameSlot) const noexcept {
        return reinterpret_cast<const T*>(mapped_ + frameStride_ * frameSlot);
    }

    nri::Descriptor* View(std::uint32_t frameSlot) const noexcept {
        return views_[frameSlot].Get();
    }

    std::uint32_t Capacity() const noexcept { return capacity_; }
    explicit operator bool() const noexcept { return static_cast<bool>(buffer_); }

private:
    GpuContext* gpu_ = nullptr;
    NriBuffer buffer_;
    std::uint8_t* mapped_ = nullptr;
    std::uint32_t capacity_ = 0;
    std::uint64_t frameStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> views_{};
};

} // namespace gck::detail3d
