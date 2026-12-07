#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"
#include "core/Transform3D.hpp"
#include "mid/Animation.hpp"
#include "mid/Material.hpp"
#include "mid/Object3D.hpp"
#include "mid/SceneRenderer3D.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck {

namespace ecs {
class EcsWorld;
}

struct ModelPart3D {
    MeshHandle mesh{};
    std::shared_ptr<Material> material;
    Transform3D localTransform{};
    std::string name;
    std::int32_t skinIndex = -1;
};

struct ModelLoadOptions {
    bool castShadows = true;
    bool receiveShadows = true;
};

// CPU-decoded .gmdl representation (meshes, LODs, skin weights, textures, skeletons, clips)
// prepared safely on a worker thread for subsequent fast CommitGpu() on the main thread.
struct PreparedModel3D final {
    GCK_ENGINE_API PreparedModel3D() noexcept;
    GCK_ENGINE_API ~PreparedModel3D();

    PreparedModel3D(const PreparedModel3D&) = delete;
    PreparedModel3D& operator=(const PreparedModel3D&) = delete;
    GCK_ENGINE_API PreparedModel3D(PreparedModel3D&& other) noexcept;
    GCK_ENGINE_API PreparedModel3D& operator=(PreparedModel3D&& other) noexcept;

    bool IsValid() const noexcept { return data_ != nullptr; }
    GCK_ENGINE_API const std::string& AssetPath() const noexcept;

    struct Data;
    std::unique_ptr<Data> data_;
};

class Model3D;

// Explicit RAII bank of pre-committed Model3D instances consumed transparently by Model3D::Load
// when bound via ScopedModelPreloadScope. Any unconsumed models are released cleanly on destruction.
class ModelPreloadBank final {
public:
    GCK_ENGINE_API ModelPreloadBank();
    GCK_ENGINE_API ~ModelPreloadBank();

    ModelPreloadBank(const ModelPreloadBank&) = delete;
    ModelPreloadBank& operator=(const ModelPreloadBank&) = delete;
    GCK_ENGINE_API ModelPreloadBank(ModelPreloadBank&&) noexcept;
    GCK_ENGINE_API ModelPreloadBank& operator=(ModelPreloadBank&&) noexcept;

    GCK_ENGINE_API void Insert(std::string_view assetPath, const ModelLoadOptions& options, Model3D&& model);
    GCK_ENGINE_API bool Take(std::string_view assetPath, const ModelLoadOptions& options, Model3D& outModel);
    GCK_ENGINE_API void Clear() noexcept;
    GCK_ENGINE_API std::size_t Count() const noexcept;

private:
    struct Entry;
    std::vector<Entry> entries_;
};

// Binds a ModelPreloadBank to the calling thread for the lifetime of the scope so nested
// subsystem constructors calling Model3D::Load(...) consume pre-committed GPU models seamlessly.
class ScopedModelPreloadScope final {
public:
    GCK_ENGINE_API explicit ScopedModelPreloadScope(ModelPreloadBank* bank) noexcept;
    GCK_ENGINE_API ~ScopedModelPreloadScope();

    ScopedModelPreloadScope(const ScopedModelPreloadScope&) = delete;
    ScopedModelPreloadScope& operator=(const ScopedModelPreloadScope&) = delete;
    ScopedModelPreloadScope(ScopedModelPreloadScope&&) = delete;
    ScopedModelPreloadScope& operator=(ScopedModelPreloadScope&&) = delete;

private:
    ModelPreloadBank* previous_ = nullptr;
};

// RAII 3D model asset loaded from cooked binary .gmdl files via the asset VFS
// (loose assets/ override or mounted assets.gpack). Registers pre-baked LOD meshes,
// batch-uploads referenced .gtex materials, and loads linked .gskel/.ganim assets.
class Model3D final {
public:
    Model3D() = default;
    GCK_ENGINE_API ~Model3D();

    Model3D(const Model3D&) = delete;
    Model3D& operator=(const Model3D&) = delete;
    GCK_ENGINE_API Model3D(Model3D&& other) noexcept;
    GCK_ENGINE_API Model3D& operator=(Model3D&& other) noexcept;

    // Decodes a cooked .gmdl + its .gtex/.gskel/.ganim dependencies purely on the CPU (thread-safe).
    GCK_ENGINE_API static PreparedModel3D PrepareCpu(std::string_view assetPath,
        const ModelLoadOptions& options = {});
    // Uploads CPU-prepared model textures/meshes to the GPU on the main thread.
    GCK_ENGINE_API static Model3D CommitGpu(SceneRenderer3D& renderer, PreparedModel3D&& prepared);

    // Loads a cooked .gmdl model (legacy .glb/.gltf/.fbx/.obj extensions are mapped to .gmdl).
    // Uses any active ScopedModelPreloadScope bank on this thread before falling back to PrepareCpu + CommitGpu.
    GCK_ENGINE_API static Model3D Load(SceneRenderer3D& renderer, std::string_view assetPath,
        const ModelLoadOptions& options = {});

    // Loads a standalone cooked .ganim animation clip validated against an existing SkeletonAsset.
    GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadAnimation(
        const SkeletonAsset& skeleton, std::string_view ganimPath);

    bool IsLoaded() const noexcept { return renderer_ != nullptr && !parts_.empty(); }
    GCK_ENGINE_API void Unload() noexcept;

    std::span<const ModelPart3D> Parts() const noexcept { return parts_; }
    std::span<const std::shared_ptr<Material>> Materials() const noexcept { return materials_; }
    bool HasSkeleton() const noexcept { return !skeletons_.empty(); }
    std::shared_ptr<SkeletonAsset> Skeleton(std::size_t index = 0) const noexcept {
        return index < skeletons_.size() ? skeletons_[index] : nullptr;
    }
    std::span<const std::shared_ptr<SkeletonAsset>> Skeletons() const noexcept { return skeletons_; }
    std::span<const std::shared_ptr<AnimationClipAsset>> Animations() const noexcept { return animations_; }
    GCK_ENGINE_API std::shared_ptr<AnimationClipAsset> FindAnimation(std::string_view name) const noexcept;

    Vec3 BoundsMin() const noexcept { return boundsMin_; }
    Vec3 BoundsMax() const noexcept { return boundsMax_; }
    Vec3 BoundsCenter() const noexcept { return (boundsMin_ + boundsMax_) * 0.5f; }
    Vec3 BoundsSize() const noexcept { return boundsMax_ - boundsMin_; }

    // Appends one Object3D per model part into outObjects and returns the starting index.
    GCK_ENGINE_API std::size_t AppendInstances(std::vector<Object3D>& outObjects, const Transform3D& rootTransform = {},
        Color3f colorTint = {1.0f, 1.0f, 1.0f}) const;

    // Updates transforms of previously appended instances starting at firstIndex (zero allocations).
    GCK_ENGINE_API void UpdateInstances(std::span<Object3D> objects, std::size_t firstIndex,
        const Transform3D& rootTransform) const noexcept;

    // Spawns a root Flecs entity and one child entity per ModelPart3D (ChildOf hierarchy).
    GCK_ENGINE_API std::uint64_t SpawnEntities(
        ecs::EcsWorld& world,
        const Transform3D& rootTransform = {},
        const char* name = nullptr,
        std::uint64_t parentEntityId = 0,
        Color3f colorTint = {1.0f, 1.0f, 1.0f},
        bool isViewmodel = false,
        std::vector<std::uint64_t>* outPartEntities = nullptr) const;

    GCK_ENGINE_API Animator CreateAnimator(std::size_t skeletonIndex = 0) const;
    GCK_ENGINE_API void BindAnimator(std::span<Object3D> objects, std::size_t firstIndex, const Animator& animator,
        std::int32_t skinIndex = 0, float boundsPadding = 0.5f) const noexcept;
    GCK_ENGINE_API void BindAnimatorEntities(
        ecs::EcsWorld& world,
        std::span<const std::uint64_t> partEntities,
        const Animator& animator,
        std::int32_t skinIndex = 0,
        float boundsPadding = 0.5f) const noexcept;

private:
    SceneRenderer3D* renderer_ = nullptr;
    std::vector<MeshHandle> ownedMeshes_;
    std::vector<TextureHandle> ownedTextures_;
    std::vector<std::shared_ptr<Material>> materials_;
    std::vector<ModelPart3D> parts_;
    std::vector<std::shared_ptr<SkeletonAsset>> skeletons_;
    std::vector<std::shared_ptr<AnimationClipAsset>> animations_;
    Vec3 boundsMin_{0.0f, 0.0f, 0.0f};
    Vec3 boundsMax_{0.0f, 0.0f, 0.0f};
};

} // namespace gck
