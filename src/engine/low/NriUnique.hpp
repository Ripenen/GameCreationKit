#pragma once

#include <NRI.h>

#include <utility>

namespace gck {
namespace detail {

inline void DestroyNriBuffer(const nri::CoreInterface& core, nri::Buffer* p) noexcept {
    core.DestroyBuffer(p);
}
inline void DestroyNriTexture(const nri::CoreInterface& core, nri::Texture* p) noexcept {
    core.DestroyTexture(p);
}
inline void DestroyNriDescriptor(const nri::CoreInterface& core, nri::Descriptor* p) noexcept {
    core.DestroyDescriptor(p);
}
inline void DestroyNriDescriptorPool(const nri::CoreInterface& core, nri::DescriptorPool* p) noexcept {
    core.DestroyDescriptorPool(p);
}
inline void DestroyNriPipeline(const nri::CoreInterface& core, nri::Pipeline* p) noexcept {
    core.DestroyPipeline(p);
}
inline void DestroyNriPipelineLayout(const nri::CoreInterface& core, nri::PipelineLayout* p) noexcept {
    core.DestroyPipelineLayout(p);
}
inline void DestroyNriCommandAllocator(const nri::CoreInterface& core, nri::CommandAllocator* p) noexcept {
    core.DestroyCommandAllocator(p);
}
inline void DestroyNriCommandBuffer(const nri::CoreInterface& core, nri::CommandBuffer* p) noexcept {
    core.DestroyCommandBuffer(p);
}
inline void DestroyNriFence(const nri::CoreInterface& core, nri::Fence* p) noexcept {
    core.DestroyFence(p);
}
inline void DestroyNriQueryPool(const nri::CoreInterface& core, nri::QueryPool* p) noexcept {
    core.DestroyQueryPool(p);
}

} // namespace detail

// Zero-overhead RAII owner for NRI objects.
template <typename T, void (*DestroyFn)(const nri::CoreInterface&, T*) noexcept>
class NriUnique final {
public:
    NriUnique() noexcept = default;
    NriUnique(const nri::CoreInterface& core, T* ptr) noexcept : core_(&core), ptr_(ptr) {}

    ~NriUnique() { Reset(); }

    NriUnique(const NriUnique&) = delete;
    NriUnique& operator=(const NriUnique&) = delete;

    NriUnique(NriUnique&& other) noexcept
        : core_(std::exchange(other.core_, nullptr)), ptr_(std::exchange(other.ptr_, nullptr)) {}

    NriUnique& operator=(NriUnique&& other) noexcept {
        if (this != &other) {
            Reset();
            core_ = std::exchange(other.core_, nullptr);
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }

    void Reset() noexcept {
        if (ptr_ && core_) {
            DestroyFn(*core_, ptr_);
        }
        ptr_ = nullptr;
    }

    void Reset(const nri::CoreInterface& core, T* ptr) noexcept {
        Reset();
        core_ = &core;
        ptr_ = ptr;
    }

    // Resets any existing object and returns a pointer reference for NRI Create* calls.
    T*& Out(const nri::CoreInterface& core) noexcept {
        Reset();
        core_ = &core;
        return ptr_;
    }

    T* Release() noexcept {
        core_ = nullptr;
        return std::exchange(ptr_, nullptr);
    }

    T* Get() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    const nri::CoreInterface* core_ = nullptr;
    T* ptr_ = nullptr;
};

using NriBuffer = NriUnique<nri::Buffer, detail::DestroyNriBuffer>;
using NriTexture = NriUnique<nri::Texture, detail::DestroyNriTexture>;
using NriDescriptor = NriUnique<nri::Descriptor, detail::DestroyNriDescriptor>;
using NriDescriptorPool = NriUnique<nri::DescriptorPool, detail::DestroyNriDescriptorPool>;
using NriPipeline = NriUnique<nri::Pipeline, detail::DestroyNriPipeline>;
using NriPipelineLayout = NriUnique<nri::PipelineLayout, detail::DestroyNriPipelineLayout>;
using NriCommandAllocator = NriUnique<nri::CommandAllocator, detail::DestroyNriCommandAllocator>;
using NriCommandBuffer = NriUnique<nri::CommandBuffer, detail::DestroyNriCommandBuffer>;
using NriFence = NriUnique<nri::Fence, detail::DestroyNriFence>;
using NriQueryPool = NriUnique<nri::QueryPool, detail::DestroyNriQueryPool>;

} // namespace gck
