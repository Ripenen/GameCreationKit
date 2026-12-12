#pragma once

#include "core/ExtensionSet.hpp"
#include "core/ResourceHandle.hpp"
#include "core/Transform3D.hpp"
#include "mid/Material.hpp"

#include <cstddef>
#include <memory>
#include <utility>

namespace gck {

#ifdef GCK_ENABLE_MCP
struct McpObjectSource {
    std::string name;
    std::string assetPath;
};

// Copies are new instances. Vector reallocation must preserve identity.
struct McpObjectId {
    GCK_ENGINE_API McpObjectId() noexcept;
    McpObjectId(const McpObjectId&) noexcept : McpObjectId() {}
    McpObjectId& operator=(const McpObjectId&) noexcept { return *this; }
    McpObjectId(McpObjectId&& other) noexcept : value(std::exchange(other.value, 0)) {}
    McpObjectId& operator=(McpObjectId&& other) noexcept {
        value = std::exchange(other.value, 0);
        return *this;
    }
    std::uint64_t value;
};
#endif

// Lightweight 3D scene object holding Transform3D, mesh handle, assigned Material
// (which carries surface extensions like Illumination and Shadow), optional per-instance
// color tint, and per-object extensions (such as RigidBody).
class Object3D final {
public:
    explicit Object3D(MeshHandle mesh = {}, Transform3D transform = {},
        std::shared_ptr<Material> material = nullptr, Color3f colorTint = {1.0f, 1.0f, 1.0f})
        : transform(transform),
          material(std::move(material)),
          colorTint(colorTint),
          mesh_(mesh) {}

    MeshHandle Mesh() const noexcept { return mesh_; }
    void SetMesh(MeshHandle mesh) noexcept { mesh_ = mesh; }

    void SetMaterial(std::shared_ptr<Material> newMaterial) noexcept { material = std::move(newMaterial); }
    const std::shared_ptr<Material>& GetMaterial() const noexcept { return material; }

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

#ifdef GCK_ENABLE_MCP
    McpObjectId mcpId;
    std::shared_ptr<const McpObjectSource> mcpSource;
#endif
    Transform3D transform{};
    std::shared_ptr<Material> material;
    Color3f colorTint{1.0f, 1.0f, 1.0f};

private:
    MeshHandle mesh_{};
    ExtensionSet extensions_;
};

} // namespace gck
