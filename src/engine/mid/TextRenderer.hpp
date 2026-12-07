#pragma once

#include "Export.hpp"
#include "core/StringHash.hpp"
#include "low/GpuContext.hpp"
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
        explicit GpuFont(const nri::CoreInterface& core) : core(core) {}
        ~GpuFont();
        GpuFont(const GpuFont&) = delete;
        GpuFont& operator=(const GpuFont&) = delete;

        const nri::CoreInterface& core;
        float pixelHeight = 0.0f;
        float ascent = 0.0f;
        float descent = 0.0f;
        float lineHeight = 0.0f;
        FontGlyphTable glyphTable{};
        nri::Texture* atlas = nullptr;
        nri::Descriptor* view = nullptr;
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
    nri::Pipeline* BuildPipeline(nri::Format format, bool wireframe);
    void CreatePipeline(nri::Format format);
#ifndef NDEBUG
    void CreateWireframePipeline(nri::Format format);
#endif

    GpuContext& gpu_;
    std::uint32_t fontCapacity_;
    std::uint32_t initialGlyphCapacity_;
    std::uint32_t allocatedAtlases_ = 0;
    nri::PipelineLayout* layout_ = nullptr;
    nri::Pipeline* pipeline_ = nullptr;
    nri::Format pipelineFormat_ = nri::Format::UNKNOWN;
#ifndef NDEBUG
    nri::Pipeline* wireframePipeline_ = nullptr;
    nri::Format wireframePipelineFormat_ = nri::Format::UNKNOWN;
    bool debugWireframe_ = false;
#endif
    nri::DescriptorPool* pool_ = nullptr;
    std::vector<nri::DescriptorSet*> freeDescriptorSets_;
    nri::Buffer* vertexBuffer_ = nullptr;
    std::uint8_t* vertexMapped_ = nullptr;
    nri::Buffer* indexBuffer_ = nullptr;
    std::uint32_t quadCapacity_ = 0;
    std::vector<DrawBatch> batches_;
    std::unordered_map<std::string, FontFamily, TransparentStringHash, std::equal_to<>> fonts_;
};

} // namespace gck
