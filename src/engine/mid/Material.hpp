#pragma once

#include "core/ExtensionSet.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace gck {

struct Color3f {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;

    bool operator==(const Color3f&) const noexcept = default;
};

// Shared surface material holding rendering extensions (e.g. Illumination, Shadow).
// Assigned to one or more Object3D instances via std::shared_ptr<Material>.
class Material final {
public:
    explicit Material(std::string name = {}, Color3f baseColor = {1.0f, 1.0f, 1.0f})
        : name(std::move(name)), baseColor(baseColor) {}

    static std::shared_ptr<Material> Create(std::string name = {}, Color3f baseColor = {1.0f, 1.0f, 1.0f}) {
        return std::make_shared<Material>(std::move(name), baseColor);
    }

    template <typename T, typename... Args>
    std::remove_cvref_t<T>& AddExtension(Args&&... args) {
        return extensions_.Add<T>(std::forward<Args>(args)...);
    }

    template <typename T>
    std::remove_cvref_t<T>* GetExtension() noexcept {
        return extensions_.Get<T>();
    }

    template <typename T>
    const std::remove_cvref_t<T>* GetExtension() const noexcept {
        return extensions_.Get<T>();
    }

    template <typename T>
    bool HasExtension() const noexcept {
        return extensions_.Has<T>();
    }

    template <typename T>
    bool RemoveExtension() noexcept {
        return extensions_.Remove<T>();
    }

    std::size_t ExtensionCount() const noexcept { return extensions_.Size(); }

    std::string name;
    Color3f baseColor{1.0f, 1.0f, 1.0f};

private:
    ExtensionSet extensions_;
};

} // namespace gck
