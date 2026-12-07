#pragma once

#include "Export.hpp"
#include "core/StringHash.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/FontLoader.hpp"
#include "mid/Text.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gck {

class TextRenderer final {
public:
    GCK_ENGINE_API static std::unique_ptr<TextRenderer> Create(GpuContext& gpu, std::uint32_t fontCapacity,
        std::uint32_t initialGlyphCapacity = 1024);
    GCK_ENGINE_API ~TextRenderer();
    TextRenderer(const TextRenderer&) = delete;
    TextRenderer& operator=(const TextRenderer&) = delete;

    GCK_ENGINE_API void LoadFont(std::string_view resourceName, float bakedPixelHeight = 64.0f);
    GCK_ENGINE_API void LoadFontSizes(std::string_view resourceName, std::span<const float> bakedPixelHeights);
    GCK_ENGINE_API bool UnloadFont(std::string_view resourceName);
#ifndef NDEBUG
    void SetDebugWireframe(bool enabled) noexcept { debugWireframe_ = enabled; }
    bool DebugWireframe() const noexcept { return debugWireframe_; }
#endif
    GCK_ENGINE_API void Warmup(nri::Format format);
    GCK_ENGINE_API float MeasureTextWidth(std::string_view resourceName, std::string_view text,
        float fontSizePixels) const noexcept;
    GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format, std::span<const Text> texts);

private:
    struct GpuFont final {
        GpuFont() = default;

        float pixelHeight = 0.0f;
        float ascent = 0.0f;
        float descent = 0.0f;
        float lineHeight = 0.0f;
        FontGlyphTable glyphTable{};
        NriTexture atlas;
        NriDescriptor view;
        nri::DescriptorSet* set = nullptr;
    };

    struct RetiredDescriptorSet {
        std::uint64_t retireFrame = 0;
        nri::DescriptorSet* set = nullptr;
    };

    struct FontFamily {
        std::vector<std::unique_ptr<GpuFont>> variants; // sorted ascending by pixelHeight

        const GpuFont* SelectVariant(float desiredPixelHeight) const noexcept;
    };

    struct DrawBatch {
        const GpuFont* font;
        std::uint32_t firstQuad;
        std::uint32_t quadCount;
    };

    static constexpr std::uint32_t MaxVariantsPerFont = 6;

    TextRenderer(GpuContext& gpu, std::uint32_t fontCapacity, std::uint32_t initialGlyphCapacity)
        : gpu_(gpu), fontCapacity_(fontCapacity), initialGlyphCapacity_(initialGlyphCapacity) {}
    void Initialize();
    nri::DescriptorSet* AcquireDescriptorSet();
    void EnsureGeometryCapacity(std::uint32_t requiredQuads);
    NriPipeline BuildPipeline(nri::Format format, bool wireframe);
    void CreatePipeline(nri::Format format);
#ifndef NDEBUG
    void CreateWireframePipeline(nri::Format format);
#endif

    GpuContext& gpu_;
    std::uint32_t fontCapacity_;
    std::uint32_t initialGlyphCapacity_;
    std::uint32_t allocatedAtlases_ = 0;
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
    NriBuffer vertexBuffer_;
    std::uint8_t* vertexMapped_ = nullptr;
    NriBuffer indexBuffer_;
    std::uint32_t quadCapacity_ = 0;
    std::uint64_t lastDrawFrame_ = std::numeric_limits<std::uint64_t>::max();
    std::uint32_t frameQuadCursor_ = 0;
    std::vector<DrawBatch> batches_;
    std::unordered_map<std::string, FontFamily, TransparentStringHash, std::equal_to<>> fonts_;
};

} // namespace gck
