#pragma once

#include "Export.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <typeinfo>
#include <type_traits>
#include <utility>
#include <vector>

namespace gck {
namespace detail {

GCK_ENGINE_API std::size_t ResolveExtensionTypeId(const char* rawTypeName) noexcept;

template <typename T>
std::size_t ExtensionTypeId() noexcept {
    static const std::size_t id = ResolveExtensionTypeId(typeid(T).raw_name());
    return id;
}

} // namespace detail

// Reusable type-safe extension container with inline small-buffer optimization
// (64 bytes inline -> zero heap allocation per slot for Shadow, Illumination, RigidBody).
class ExtensionSet final {
public:
    template <typename T, typename... Args>
    std::remove_cvref_t<T>& Add(Args&&... args) {
        using Ext = std::remove_cvref_t<T>;
        static_assert(std::is_copy_constructible_v<Ext> && std::is_move_constructible_v<Ext>,
            "Extensions must be copy- and move-constructible");

        const std::size_t id = detail::ExtensionTypeId<Ext>();
        if (id == 0) {
            throw std::bad_alloc();
        }
        for (std::size_t i = 0; i < inlineCount_; ++i) {
            if (inlineSlots_[i].typeId == id) {
                inlineSlots_[i].Emplace<Ext>(id, std::forward<Args>(args)...);
                return *static_cast<Ext*>(inlineSlots_[i].Ptr());
            }
        }
        for (auto& slot : overflowSlots_) {
            if (slot.typeId == id) {
                slot.Emplace<Ext>(id, std::forward<Args>(args)...);
                return *static_cast<Ext*>(slot.Ptr());
            }
        }
        Slot newSlot;
        newSlot.Emplace<Ext>(id, std::forward<Args>(args)...);
        if (inlineCount_ < InlineSlotCount) {
            inlineSlots_[inlineCount_] = std::move(newSlot);
            return *static_cast<Ext*>(inlineSlots_[inlineCount_++].Ptr());
        }
        overflowSlots_.push_back(std::move(newSlot));
        return *static_cast<Ext*>(overflowSlots_.back().Ptr());
    }

    template <typename T>
    std::remove_cvref_t<T>* Get() noexcept {
        using Ext = std::remove_cvref_t<T>;
        const std::size_t id = detail::ExtensionTypeId<Ext>();
        if (id == 0) {
            return nullptr;
        }
        for (std::size_t i = 0; i < inlineCount_; ++i) {
            if (inlineSlots_[i].typeId == id) {
                return static_cast<Ext*>(inlineSlots_[i].Ptr());
            }
        }
        for (auto& slot : overflowSlots_) {
            if (slot.typeId == id) {
                return static_cast<Ext*>(slot.Ptr());
            }
        }
        return nullptr;
    }

    template <typename T>
    const std::remove_cvref_t<T>* Get() const noexcept {
        using Ext = std::remove_cvref_t<T>;
        const std::size_t id = detail::ExtensionTypeId<Ext>();
        if (id == 0) {
            return nullptr;
        }
        for (std::size_t i = 0; i < inlineCount_; ++i) {
            if (inlineSlots_[i].typeId == id) {
                return static_cast<const Ext*>(inlineSlots_[i].Ptr());
            }
        }
        for (const auto& slot : overflowSlots_) {
            if (slot.typeId == id) {
                return static_cast<const Ext*>(slot.Ptr());
            }
        }
        return nullptr;
    }

    template <typename T>
    bool Has() const noexcept {
        return Get<T>() != nullptr;
    }

    template <typename T>
    bool Remove() noexcept {
        using Ext = std::remove_cvref_t<T>;
        const std::size_t id = detail::ExtensionTypeId<Ext>();
        if (id == 0) {
            return false;
        }
        for (std::size_t i = 0; i < inlineCount_; ++i) {
            if (inlineSlots_[i].typeId == id) {
                for (std::size_t j = i + 1; j < inlineCount_; ++j) {
                    inlineSlots_[j - 1] = std::move(inlineSlots_[j]);
                }
                inlineSlots_[--inlineCount_].Reset();
                if (!overflowSlots_.empty()) {
                    inlineSlots_[inlineCount_++] = std::move(overflowSlots_.back());
                    overflowSlots_.pop_back();
                }
                return true;
            }
        }
        for (auto it = overflowSlots_.begin(); it != overflowSlots_.end(); ++it) {
            if (it->typeId == id) {
                overflowSlots_.erase(it);
                return true;
            }
        }
        return false;
    }

    std::size_t Size() const noexcept { return inlineCount_ + overflowSlots_.size(); }

private:
    struct Slot final {
        static constexpr std::size_t InlineSize = 64;
        static constexpr std::size_t InlineAlign = alignof(std::max_align_t);

        struct Ops {
            void (*destroy)(Slot&) noexcept;
            void (*copy)(Slot& dst, const Slot& src);
            void (*move)(Slot& dst, Slot& src) noexcept;
            void* (*ptr)(Slot&) noexcept;
            const void* (*cptr)(const Slot&) noexcept;
        };

        Slot() = default;
        ~Slot() { Reset(); }

        Slot(const Slot& other) {
            if (other.ops) {
                other.ops->copy(*this, other);
                ops = other.ops;
                typeId = other.typeId;
            }
        }

        Slot& operator=(const Slot& other) {
            if (this != &other) {
                Reset();
                if (other.ops) {
                    other.ops->copy(*this, other);
                    ops = other.ops;
                    typeId = other.typeId;
                }
            }
            return *this;
        }

        Slot(Slot&& other) noexcept {
            if (other.ops) {
                typeId = other.typeId;
                other.ops->move(*this, other);
                ops = other.ops;
                other.Reset();
            }
        }

        Slot& operator=(Slot&& other) noexcept {
            if (this != &other) {
                Reset();
                if (other.ops) {
                    typeId = other.typeId;
                    other.ops->move(*this, other);
                    ops = other.ops;
                    other.Reset();
                }
            }
            return *this;
        }

        void Reset() noexcept {
            if (ops) {
                ops->destroy(*this);
                ops = nullptr;
                typeId = 0;
            }
        }

        template <typename T, typename... Args>
        void Emplace(std::size_t newTypeId, Args&&... args) {
            Reset();
            constexpr bool fitsInline = sizeof(T) <= InlineSize && alignof(T) <= InlineAlign &&
                std::is_nothrow_move_constructible_v<T>;
            if constexpr (fitsInline) {
                ::new (inlineStorage) T(std::forward<Args>(args)...);
                static constexpr Ops kOps{
                    [](Slot& self) noexcept {
                        std::destroy_at(std::launder(reinterpret_cast<T*>(self.inlineStorage)));
                    },
                    [](Slot& dst, const Slot& src) {
                        ::new (dst.inlineStorage) T(*std::launder(reinterpret_cast<const T*>(src.inlineStorage)));
                    },
                    [](Slot& dst, Slot& src) noexcept {
                        ::new (dst.inlineStorage) T(std::move(*std::launder(reinterpret_cast<T*>(src.inlineStorage))));
                    },
                    [](Slot& self) noexcept -> void* {
                        return std::launder(reinterpret_cast<T*>(self.inlineStorage));
                    },
                    [](const Slot& self) noexcept -> const void* {
                        return std::launder(reinterpret_cast<const T*>(self.inlineStorage));
                    },
                };
                ops = &kOps;
                typeId = newTypeId;
            } else {
                heapPtr = new T(std::forward<Args>(args)...);
                static constexpr Ops kOps{
                    [](Slot& self) noexcept {
                        delete static_cast<T*>(self.heapPtr);
                        self.heapPtr = nullptr;
                    },
                    [](Slot& dst, const Slot& src) {
                        dst.heapPtr = new T(*static_cast<const T*>(src.heapPtr));
                    },
                    [](Slot& dst, Slot& src) noexcept {
                        dst.heapPtr = src.heapPtr;
                        src.heapPtr = nullptr;
                    },
                    [](Slot& self) noexcept -> void* { return self.heapPtr; },
                    [](const Slot& self) noexcept -> const void* { return self.heapPtr; },
                };
                ops = &kOps;
                typeId = newTypeId;
            }
        }

        void* Ptr() noexcept { return ops ? ops->ptr(*this) : nullptr; }
        const void* Ptr() const noexcept { return ops ? ops->cptr(*this) : nullptr; }

        std::size_t typeId = 0;
        const Ops* ops = nullptr;
        union {
            alignas(InlineAlign) std::byte inlineStorage[InlineSize];
            void* heapPtr = nullptr;
        };
    };

    static constexpr std::size_t InlineSlotCount = 2;
    std::array<Slot, InlineSlotCount> inlineSlots_{};
    std::uint8_t inlineCount_ = 0;
    std::vector<Slot> overflowSlots_;
};

} // namespace gck
