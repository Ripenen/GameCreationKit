#pragma once

#include "Export.hpp"
#include "core/RangeAllocator.hpp"
#include "core/StringHash.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/Sprite.hpp"
#include "mid/SpriteMesh.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gck {

enum class SpriteFilter : std::uint8_t {
    Nearest,
    Linear,
};

struct SpriteTextureLoadRequest {
    std::string_view resourceName;
    SpriteMeshOptions meshOptions{};
};

class SpriteRenderer final {
public:
    GCK_ENGINE_API static std::unique_ptr<SpriteRenderer> Create(GpuContext& gpu, std::uint32_t textureCapacity,
        SpriteFilter filter = SpriteFilter::Nearest, std::uint32_t initialInstanceCapacity = 256);
    GCK_ENGINE_API ~SpriteRenderer();
    SpriteRenderer(const SpriteRenderer&) = delete;
    SpriteRenderer& operator=(const SpriteRenderer&) = delete;

    GCK_ENGINE_API void LoadTexture(std::string_view resourceName, const SpriteMeshOptions& meshOptions = {});
    GCK_ENGINE_API void LoadTextures(std::span<const SpriteTextureLoadRequest> requests);
    GCK_ENGINE_API void CreateTexture(std::string_view resourceName, std::uint16_t width, std::uint16_t height,
        std::span<const std::uint8_t> rgba, const SpriteMeshOptions& meshOptions = {});
    GCK_ENGINE_API bool UnloadTexture(std::string_view resourceName);
    GCK_ENGINE_API SpriteMeshStats TextureMeshStats(std::string_view resourceName) const;
#ifndef NDEBUG
    void SetDebugWireframe(bool enabled) noexcept { debugWireframe_ = enabled; }
    bool DebugWireframe() const noexcept { return debugWireframe_; }
#endif
    GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format, std::span<const Sprite> sprites);

private:
    struct GpuTexture final {
        GpuTexture(std::uint16_t width, std::uint16_t height) : width(width), height(height) {}

        std::uint16_t width;
        std::uint16_t height;
        NriTexture texture;
        NriDescriptor view;
        nri::DescriptorSet* set = nullptr;
        std::uint32_t baseVertex = 0;
        std::uint32_t vertexCount = 0;
        std::uint32_t baseIndex = 0;
        std::uint32_t indexCount = 0;
    };

    struct RetiredDescriptorSet {
        std::uint64_t retireFrame = 0;
        nri::DescriptorSet* set = nullptr;
    };

    struct DrawBatch {
        const GpuTexture* texture;
        std::uint32_t firstInstance;
        std::uint32_t instanceCount;
    };

    SpriteRenderer(GpuContext& gpu, std::uint32_t textureCapacity, SpriteFilter filter,
        std::uint32_t initialInstanceCapacity)
        : gpu_(gpu),
          textureCapacity_(textureCapacity),
          filter_(filter),
          initialInstanceCapacity_(initialInstanceCapacity) {}
    void Initialize();
    nri::DescriptorSet* AcquireDescriptorSet();
    void EnsureMeshBufferCapacity(std::uint32_t requiredVertices, std::uint32_t requiredIndices);
    void EnsureInstanceCapacity(std::uint32_t requiredInstances);
    NriPipeline BuildPipeline(nri::Format format, bool wireframe);
    void CreatePipeline(nri::Format format);
#ifndef NDEBUG
    void CreateWireframePipeline(nri::Format format);
#endif

    GpuContext& gpu_;
    std::uint32_t textureCapacity_;
    SpriteFilter filter_;
    std::uint32_t initialInstanceCapacity_;
    NriPipelineLayout layout_;
    NriPipeline pipeline_;
    nri::Format pipelineFormat_ = nri::Format::UNKNOWN;
#ifndef NDEBUG
    NriPipeline wireframePipeline_;
    nri::Format wireframePipelineFormat_ = nri::Format::UNKNOWN;
    bool debugWireframe_ = false;
#endif
    NriDescriptorPool pool_;
    std::vector<nri::DescriptorSet*> freeDescriptorSets_;
    std::vector<RetiredDescriptorSet> retiredDescriptorSets_;

    NriBuffer meshVertexBuffer_;
    NriBuffer meshIndexBuffer_;
    std::uint32_t meshVertexCapacity_ = 0;
    std::uint32_t meshIndexCapacity_ = 0;
    RangeAllocator vertexAllocator_;
    RangeAllocator indexAllocator_;
    bool meshBuffersInitialized_ = false;

    NriBuffer instanceBuffer_;
    std::uint8_t* instanceMapped_ = nullptr;
    std::uint32_t instanceCapacity_ = 0;
    std::uint64_t lastDrawFrame_ = std::numeric_limits<std::uint64_t>::max();
    std::uint32_t frameInstanceCursor_ = 0;
    std::vector<DrawBatch> batches_;
    std::unordered_map<std::string, std::unique_ptr<GpuTexture>, TransparentStringHash, std::equal_to<>> textures_;
};

} // namespace gck
