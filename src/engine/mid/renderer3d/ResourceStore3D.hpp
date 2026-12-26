#pragma once

#include "core/Math3D.hpp"
#include "core/RangeAllocator.hpp"
#include "core/ResourceHandle.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/TextureLoader.hpp"
#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gck {
struct TextureCreateRequest3D;
struct MeshUploadRequest3D;
}

namespace gck::detail3d {

using TextureCreateRequest = gck::TextureCreateRequest3D;
using MeshUploadRequest = gck::MeshUploadRequest3D;

struct MeshLodRange {
    std::uint32_t baseIndex = 0;
    std::uint32_t indexCount = 0;
    float minScreenSize = 0.0f;
};

struct GpuMesh {
    std::uint32_t baseVertex = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t baseIndex = 0;       // LOD0 base index (also start of contiguous allocation)
    std::uint32_t indexCount = 0;      // LOD0 index count
    std::uint32_t totalIndexCount = 0; // Total contiguous indices across all LODs
    std::uint32_t lodCount = 1;
    std::array<MeshLodRange, MaxMeshLods> lods{};
    std::uint32_t baseSkinWeight = 0xFFFFFFFFu;
    bool hasSkinning = false;
    Vec3 boundingCenter{0.0f, 0.0f, 0.0f};
    float boundingRadius = 1.0f;
    Vec3 boundsMin{-0.5f, -0.5f, -0.5f};
    Vec3 boundsMax{0.5f, 0.5f, 0.5f};
};

// Manages shared 3D vertex/index GPU pools and the material texture descriptor array
// with O(1) generational handles (zero string hashing on the hot rendering path).
class ResourceStore3D final {
public:
    ResourceStore3D(GpuContext& gpu, nri::DescriptorSet* materialTextureSet,
        std::uint32_t maxMaterialTextures = DefaultMaxMaterialTextures);
    ~ResourceStore3D() = default;

    std::uint32_t MaxMaterialTextures() const noexcept { return maxMaterialTextures_; }

    ResourceStore3D(const ResourceStore3D&) = delete;
    ResourceStore3D& operator=(const ResourceStore3D&) = delete;

    MeshHandle RegisterMesh(const Mesh3DData& data, bool generateLods = false);
    MeshHandle RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
        float baseMinScreenSize = 0.0f);
    MeshHandle RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
        bool generateLods = false);
    MeshHandle RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh, std::span<const SkinVertexWeights> weights,
        std::span<const MeshLodLevel> extraLods, float baseMinScreenSize = 0.0f);
    std::vector<MeshHandle> RegisterMeshesWithLods(std::span<const MeshUploadRequest> requests);
    bool UnregisterMesh(MeshHandle handle);
    std::uint32_t UnregisterMeshes(std::span<const MeshHandle> handles);
    const GpuMesh* FindMesh(MeshHandle handle) const noexcept;

    // Loads cooked .gtex textures via AssetPath VFS (loose or .gpack) with canonical-path deduplication
    // and ref-counting. Batch LoadTextures uploads all uncached textures and their pre-baked mips in one submit.
    TextureHandle LoadTexture(std::string_view assetPath, bool srgb = true);
    std::vector<TextureHandle> LoadTextures(std::span<const std::string_view> assetPaths);
    // Uploads CPU-decoded .gtex textures prepared off the main thread using the same cache/dedup pipeline.
    std::vector<TextureHandle> UploadPreparedTextures(std::span<const PreparedTextureUpload> items);

    // Creates single-mip RGBA8 procedural/fallback textures directly from CPU pixel data.
    TextureHandle CreateTexture(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba,
        bool srgb = true);
    std::vector<TextureHandle> CreateTextures(std::span<const TextureCreateRequest> requests);
    bool UnloadTexture(TextureHandle handle);
    std::uint32_t UnloadTextures(std::span<const TextureHandle> handles);

    // O(1) array lookup returning the GPU shader slot index or fallbackSlot if invalid/unloaded.
    std::uint32_t ResolveTextureSlot(TextureHandle handle, std::uint32_t fallbackSlot) const noexcept;

    nri::Buffer* VertexBuffer() const noexcept { return vertexBuffer_.Get(); }
    nri::Buffer* IndexBuffer() const noexcept { return indexBuffer_.Get(); }
    nri::Descriptor* IndexBufferSrv() const noexcept { return indexBufferSrv_.Get(); }
    nri::Descriptor* VertexBufferSrv() const noexcept { return vertexBufferSrv_.Get(); }
    nri::Descriptor* SkinWeightBufferSrv() const noexcept { return skinWeightSrv_.Get(); }
    std::uint64_t BufferRevision() const noexcept { return bufferRevision_; }
    nri::Descriptor* DefaultWhiteLinearSrv() const noexcept { return textureSlots_[DefaultOrmSlot].srv.Get(); }

private:
    struct TransparentStringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
        std::size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    struct MeshSlot {
        GpuMesh mesh{};
        std::uint32_t generation = 1;
        bool occupied = false;
    };

    struct TextureSlot {
        NriTexture texture;
        NriDescriptor srv;
        std::string canonicalPath;
        std::uint32_t refCount = 0;
        std::uint32_t generation = 1;
        bool occupied = false;
    };

    struct PendingGtexUpload {
        std::string canonicalPath;
        const LoadedGtex* gtex = nullptr;
        std::uint32_t refCount = 0;
        std::vector<std::size_t> outputIndices;
    };

    struct PendingMeshFree {
        std::uint64_t readyFrame = 0;
        std::uint32_t baseVertex = 0;
        std::uint32_t vertexCount = 0;
        std::uint32_t baseIndex = 0;
        std::uint32_t totalIndexCount = 0;
        std::uint32_t baseSkinWeight = 0xFFFFFFFFu;
        bool hasSkinning = false;
    };

    struct PendingTextureSlotFree {
        std::uint64_t readyFrame = 0;
        std::uint32_t slotIndex = 0;
    };

    void ProcessDeferredFrees(bool forceAll = false) noexcept;
    void CommitGtexUploadBatch(std::span<const PendingGtexUpload> pending,
        std::span<const std::uint32_t> incrementedCachedSlots, std::vector<TextureHandle>& results);
    void CreateDefaultTextures();
    void EnsureMeshBufferCapacity(std::uint32_t requiredVertices, std::uint32_t requiredIndices);
    void EnsureSkinWeightCapacity(std::uint32_t requiredSkinVertices);
    std::uint32_t AcquireTextureSlot();

    GpuContext& gpu_;
    nri::DescriptorSet* materialTextureSet_ = nullptr;

    // Shared 3D geometry buffers
    NriBuffer vertexBuffer_;
    NriDescriptor vertexBufferSrv_;
    NriBuffer indexBuffer_;
    NriDescriptor indexBufferSrv_;
    std::uint32_t vertexCapacity_ = 0;
    std::uint32_t indexCapacity_ = 0;
    RangeAllocator vertexAllocator_;
    RangeAllocator indexAllocator_;
    bool meshBuffersInitialized_ = false;

    // Optional skinning weight pool (lazily created when skinned meshes are registered)
    NriBuffer skinWeightBuffer_;
    NriDescriptor skinWeightSrv_;
    std::uint32_t skinWeightCapacity_ = 0;
    RangeAllocator skinWeightAllocator_;
    bool skinWeightsInitialized_ = false;
    std::uint64_t bufferRevision_ = 1;

    std::vector<MeshSlot> meshSlots_;
    std::vector<std::uint32_t> freeMeshIndices_;
    std::vector<PendingMeshFree> pendingMeshFrees_;

    // Material texture array (slots 0..2 reserved for built-in neutral defaults)
    std::uint32_t maxMaterialTextures_ = DefaultMaxMaterialTextures;
    std::vector<TextureSlot> textureSlots_;
    std::uint32_t nextTextureSlot_ = 3;
    std::vector<std::uint32_t> freeTextureSlots_;
    std::vector<PendingTextureSlotFree> pendingTextureSlotFrees_;
    std::unordered_map<std::string, std::uint32_t, TransparentStringHash, std::equal_to<>> textureCache_;
};

} // namespace gck::detail3d
