#pragma once

#include "Export.hpp"

#include <cstddef>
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
        for (auto& slot : slots_) {
            if (slot.typeId == id) {
                slot.Emplace<Ext>(id, std::forward<Args>(args)...);
                return *static_cast<Ext*>(slot.Ptr());
            }
        }
        auto& slot = slots_.emplace_back();
        slot.Emplace<Ext>(id, std::forward<Args>(args)...);
        return *static_cast<Ext*>(slot.Ptr());
    }

    template <typename T>
    std::remove_cvref_t<T>* Get() noexcept {
        using Ext = std::remove_cvref_t<T>;
        const std::size_t id = detail::ExtensionTypeId<Ext>();
        for (auto& slot : slots_) {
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
        for (const auto& slot : slots_) {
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
        for (auto it = slots_.begin(); it != slots_.end(); ++it) {
            if (it->typeId == id) {
                slots_.erase(it);
                return true;
            }
        }
        return false;
    }

    std::size_t Size() const noexcept { return slots_.size(); }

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
                typeId = other.typeId;
                other.ops->copy(*this, other);
                ops = other.ops;
            }
        }

        Slot& operator=(const Slot& other) {
            if (this != &other) {
                Reset();
                if (other.ops) {
                    typeId = other.typeId;
                    other.ops->copy(*this, other);
                    ops = other.ops;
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
            typeId = newTypeId;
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

    std::vector<Slot> slots_;
};

} // namespace gck
