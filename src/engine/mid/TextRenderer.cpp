#include "mid/TextRenderer.hpp"

#include <TextPS.hpp>
#include <TextVS.hpp>
#ifndef NDEBUG
#include <TextWireframePS.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace gck {
namespace {

struct TextVertex {
    float ndcX;
    float ndcY;
    float u;
    float v;
    float r;
    float g;
    float b;
    float a;
};

std::uint32_t DecodeUtf8(std::string_view text, std::size_t& pos) noexcept {
    const unsigned char b0 = static_cast<unsigned char>(text[pos++]);
    if (b0 < 0x80) {
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && pos < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos]);
        if ((b1 & 0xC0) == 0x80) {
            ++pos;
            return ((static_cast<std::uint32_t>(b0 & 0x1F) << 6) | static_cast<std::uint32_t>(b1 & 0x3F));
        }
    } else if ((b0 & 0xF0) == 0xE0 && pos + 1 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 1]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            pos += 2;
            return ((static_cast<std::uint32_t>(b0 & 0x0F) << 12) |
                (static_cast<std::uint32_t>(b1 & 0x3F) << 6) |
                static_cast<std::uint32_t>(b2 & 0x3F));
        }
    } else if ((b0 & 0xF8) == 0xF0 && pos + 2 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 1]);
        const unsigned char b3 = static_cast<unsigned char>(text[pos + 2]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            pos += 3;
            return ((static_cast<std::uint32_t>(b0 & 0x07) << 18) |
                (static_cast<std::uint32_t>(b1 & 0x3F) << 12) |
                (static_cast<std::uint32_t>(b2 & 0x3F) << 6) |
                static_cast<std::uint32_t>(b3 & 0x3F));
        }
    }
    return 0xFFFD;
}

float MeasureLineWidth(std::string_view line, const FontGlyphTable& table, float scaleX) noexcept {
    float width = 0.0f;
    std::size_t pos = 0;
    while (pos < line.size()) {
        const std::uint32_t cp = DecodeUtf8(line, pos);
        if (cp == '\r') {
            continue;
        }
        width += table.Lookup(cp).advance * scaleX;
    }
    return width;
}

} // namespace

TextRenderer::GpuFont::~GpuFont() {
    if (view) {
        core.DestroyDescriptor(view);
    }
    if (atlas) {
        core.DestroyTexture(atlas);
    }
}

const TextRenderer::GpuFont* TextRenderer::FontFamily::SelectVariant(float desiredPixelHeight) const noexcept {
    if (variants.empty()) {
        return nullptr;
    }
    for (const auto& variant : variants) {
        if (variant->pixelHeight >= desiredPixelHeight * 0.94f) {
            return variant.get();
        }
    }
    return variants.back().get();
}

std::unique_ptr<TextRenderer> TextRenderer::Create(GpuContext& gpu, std::uint32_t fontCapacity,
    std::uint32_t initialGlyphCapacity) {
    auto renderer = std::unique_ptr<TextRenderer>(new TextRenderer(gpu, fontCapacity, initialGlyphCapacity));
    renderer->Initialize();
    return renderer;
}

void TextRenderer::Initialize() {
    const auto& core = gpu_.Core();
    fonts_.reserve(fontCapacity_);
    batches_.reserve(16);

    nri::RootSamplerDesc sampler{};
    sampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;
    sampler.desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    // Compensate for 2x horizontal oversampling so 1:1 glyphs sample mip 0 cleanly while
    // minified text transitions smoothly through mips 1 and 2 without texel skipping.
    sampler.desc.mipBias = -1.0f;
    sampler.desc.mipMax = 16.0f;
    sampler.desc.addressModes = {nri::AddressMode::CLAMP_TO_EDGE, nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE};
    const nri::DescriptorRangeDesc texture{0, 1, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER};
    const nri::DescriptorSetDesc set{0, &texture, 1};
    const nri::PipelineLayoutDesc layout{
        .rootRegisterSpace = 1,
        .rootSamplers = &sampler,
        .rootSamplerNum = 1,
        .descriptorSets = &set,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layout, layout_), "Create text pipeline layout");

    const std::uint32_t maxAtlases = std::max<std::uint32_t>(fontCapacity_, 1u) * MaxVariantsPerFont;
    const nri::DescriptorPoolDesc pool{.descriptorSetMaxNum = maxAtlases, .textureMaxNum = maxAtlases};
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), pool, pool_), "Create text descriptor pool");

    EnsureGeometryCapacity(std::max<std::uint32_t>(initialGlyphCapacity_, 64));
}

TextRenderer::~TextRenderer() {
    const auto& core = gpu_.Core();
    gpu_.WaitIdle();
#ifndef NDEBUG
    if (wireframePipeline_) {
        core.DestroyPipeline(wireframePipeline_);
    }
#endif
    if (pipeline_) {
        core.DestroyPipeline(pipeline_);
    }
    if (vertexBuffer_) {
        if (vertexMapped_) {
            core.UnmapBuffer(*vertexBuffer_);
            vertexMapped_ = nullptr;
        }
        core.DestroyBuffer(vertexBuffer_);
    }
    if (indexBuffer_) {
        core.DestroyBuffer(indexBuffer_);
    }
    if (pool_) {
        core.DestroyDescriptorPool(pool_);
    }
    fonts_.clear();
    if (layout_) {
        core.DestroyPipelineLayout(layout_);
    }
}

nri::DescriptorSet* TextRenderer::AcquireDescriptorSet() {
    if (!freeDescriptorSets_.empty()) {
        nri::DescriptorSet* reused = freeDescriptorSets_.back();
        freeDescriptorSets_.pop_back();
        return reused;
    }
    nri::DescriptorSet* set = nullptr;
    CheckNri(gpu_.Core().AllocateDescriptorSets(*pool_, *layout_, 0, &set, 1, 0),
        "Allocate font descriptor set");
    return set;
}

void TextRenderer::EnsureGeometryCapacity(std::uint32_t requiredQuads) {
    if (requiredQuads <= quadCapacity_) {
        return;
    }

    std::uint32_t newCapacity = quadCapacity_ ? quadCapacity_ : 64;
    while (newCapacity < requiredQuads) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredQuads;
            break;
        }
        newCapacity *= 2;
    }

    if (vertexBuffer_ || indexBuffer_) {
        gpu_.WaitIdle();
    }

    const auto& core = gpu_.Core();
    const std::uint64_t vertexBytes = static_cast<std::uint64_t>(newCapacity) * GpuContext::FramesInFlight *
        4 * sizeof(TextVertex);
    const std::uint64_t indexBytes = static_cast<std::uint64_t>(newCapacity) * 6 * sizeof(std::uint32_t);

    nri::Buffer* newVertexBuffer = nullptr;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = vertexBytes, .usage = nri::BufferUsageBits::VERTEX}, newVertexBuffer),
        "Create text vertex buffer");

    auto* newVertexMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newVertexBuffer, 0, vertexBytes));
    if (!newVertexMapped) {
        core.DestroyBuffer(newVertexBuffer);
        throw std::runtime_error("Could not persistently map the text vertex buffer");
    }

    nri::Buffer* newIndexBuffer = nullptr;
    const nri::Result indexResult = core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
        {.size = indexBytes, .usage = nri::BufferUsageBits::INDEX}, newIndexBuffer);
    if (indexResult != nri::Result::SUCCESS) {
        core.UnmapBuffer(*newVertexBuffer);
        core.DestroyBuffer(newVertexBuffer);
        CheckNri(indexResult, "Create text index buffer");
    }

    std::vector<std::uint32_t> indices(static_cast<std::size_t>(newCapacity) * 6);
    for (std::uint32_t q = 0; q < newCapacity; ++q) {
        const std::uint32_t base = q * 4;
        indices[static_cast<std::size_t>(q) * 6 + 0] = base + 0;
        indices[static_cast<std::size_t>(q) * 6 + 1] = base + 1;
        indices[static_cast<std::size_t>(q) * 6 + 2] = base + 2;
        indices[static_cast<std::size_t>(q) * 6 + 3] = base + 2;
        indices[static_cast<std::size_t>(q) * 6 + 4] = base + 1;
        indices[static_cast<std::size_t>(q) * 6 + 5] = base + 3;
    }

    try {
        const BufferUploadSlice indexUpload{
            .dst = newIndexBuffer,
            .dstOffset = 0,
            .data = indices.data(),
            .size = indexBytes,
            .before = {nri::AccessBits::NONE, nri::StageBits::NONE},
            .after = {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
        };
        gpu_.UploadResources({}, std::span<const BufferUploadSlice>(&indexUpload, 1));
    } catch (...) {
        core.UnmapBuffer(*newVertexBuffer);
        core.DestroyBuffer(newVertexBuffer);
        core.DestroyBuffer(newIndexBuffer);
        throw;
    }

    if (vertexBuffer_) {
        if (vertexMapped_) {
            core.UnmapBuffer(*vertexBuffer_);
            vertexMapped_ = nullptr;
        }
        core.DestroyBuffer(vertexBuffer_);
    }
    if (indexBuffer_) {
        core.DestroyBuffer(indexBuffer_);
    }
    vertexBuffer_ = newVertexBuffer;
    vertexMapped_ = newVertexMapped;
    indexBuffer_ = newIndexBuffer;
    quadCapacity_ = newCapacity;
}

void TextRenderer::LoadFont(std::string_view resourceName, float bakedPixelHeight) {
    const float single[1] = {bakedPixelHeight};
    LoadFontSizes(resourceName, single);
}

void TextRenderer::LoadFontSizes(std::string_view resourceName, std::span<const float> bakedPixelHeights) {
    if (resourceName.empty()) {
        throw std::invalid_argument("Font resource name must not be empty");
    }
    if (bakedPixelHeights.empty()) {
        throw std::invalid_argument("At least one font pixel height must be provided");
    }

    auto existingIt = fonts_.find(resourceName);
    const bool isNewFamily = (existingIt == fonts_.end());
    if (isNewFamily && fonts_.size() >= fontCapacity_) {
        throw std::runtime_error("Text renderer font capacity exceeded");
    }

    std::vector<float> sizesToBake;
    sizesToBake.reserve(bakedPixelHeights.size());
    for (const float h : bakedPixelHeights) {
        if (h <= 0.0f) {
            throw std::invalid_argument("Font pixel height must be positive");
        }
        const bool alreadyInBatch = std::any_of(sizesToBake.begin(), sizesToBake.end(),
            [h](float v) noexcept { return std::abs(v - h) < 0.25f; });
        if (alreadyInBatch) {
            continue;
        }
        if (!isNewFamily) {
            const auto& variants = existingIt->second.variants;
            const bool alreadyLoaded = std::any_of(variants.begin(), variants.end(),
                [h](const std::unique_ptr<GpuFont>& f) noexcept { return std::abs(f->pixelHeight - h) < 0.25f; });
            if (alreadyLoaded) {
                continue;
            }
        }
        sizesToBake.push_back(h);
    }

    if (sizesToBake.empty()) {
        return;
    }

    const std::uint32_t maxAtlases = std::max<std::uint32_t>(fontCapacity_, 1u) * MaxVariantsPerFont;
    if (allocatedAtlases_ + sizesToBake.size() > maxAtlases) {
        throw std::runtime_error("Text renderer atlas capacity exceeded");
    }

    const std::vector<BakedFontAtlas> bakedList = BakeAssetFontSizes(resourceName, sizesToBake);
    const auto& core = gpu_.Core();

    std::vector<std::unique_ptr<GpuFont>> newVariants;
    newVariants.reserve(bakedList.size());
    std::vector<TextureUploadSlice> uploads;
    uploads.reserve(bakedList.size() * BakedFontAtlas::MipCount);

    for (const BakedFontAtlas& baked : bakedList) {
        auto font = std::make_unique<GpuFont>(core);
        font->pixelHeight = baked.pixelHeight;
        font->ascent = baked.ascent;
        font->descent = baked.descent;
        font->lineHeight = baked.lineHeight;
        font->glyphTable = baked.glyphTable;

        const nri::TextureDesc desc{
            .type = nri::TextureType::TEXTURE_2D,
            .usage = nri::TextureUsageBits::SHADER_RESOURCE,
            .format = nri::Format::R8_UNORM,
            .width = baked.atlasWidth,
            .height = baked.atlasHeight,
            .mipNum = static_cast<nri::Dim_t>(BakedFontAtlas::MipCount),
            .layerNum = 1,
            .sampleNum = 1,
        };
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc, font->atlas),
            "Create font atlas texture");

        uploads.push_back({
            .dst = font->atlas,
            .data = baked.r8Pixels.data(),
            .rowPitch = baked.atlasWidth,
            .width = baked.atlasWidth,
            .height = baked.atlasHeight,
            .mipOffset = 0,
        });
        std::uint16_t mipW = baked.atlasWidth;
        std::uint16_t mipH = baked.atlasHeight;
        for (std::uint32_t m = 1; m < BakedFontAtlas::MipCount; ++m) {
            mipW = std::max<std::uint16_t>(mipW / 2, 1);
            mipH = std::max<std::uint16_t>(mipH / 2, 1);
            uploads.push_back({
                .dst = font->atlas,
                .data = baked.mipPixels[m - 1].data(),
                .rowPitch = mipW,
                .width = mipW,
                .height = mipH,
                .mipOffset = static_cast<std::uint16_t>(m),
            });
        }

        const nri::TextureViewDesc view{
            .texture = font->atlas,
            .type = nri::TextureView::TEXTURE,
            .mipNum = static_cast<nri::Dim_t>(BakedFontAtlas::MipCount),
            .planes = nri::PlaneBits::COLOR,
        };
        CheckNri(core.CreateTextureView(view, font->view), "Create font atlas texture view");
        newVariants.push_back(std::move(font));
    }

    gpu_.UploadResources(uploads, {});

    std::vector<nri::UpdateDescriptorRangeDesc> updates;
    updates.reserve(newVariants.size());
    for (auto& variant : newVariants) {
        variant->set = AcquireDescriptorSet();
        updates.push_back({
            .descriptorSet = variant->set,
            .descriptors = &variant->view,
            .descriptorNum = 1,
        });
    }
    core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));
    allocatedAtlases_ += static_cast<std::uint32_t>(newVariants.size());

    FontFamily& family = isNewFamily ? fonts_[std::string(resourceName)] : existingIt->second;
    for (auto& variant : newVariants) {
        family.variants.push_back(std::move(variant));
    }
    std::sort(family.variants.begin(), family.variants.end(),
        [](const std::unique_ptr<GpuFont>& a, const std::unique_ptr<GpuFont>& b) noexcept {
            return a->pixelHeight < b->pixelHeight;
        });
}

bool TextRenderer::UnloadFont(std::string_view resourceName) {
    const auto it = fonts_.find(resourceName);
    if (it == fonts_.end()) {
        return false;
    }

    gpu_.WaitIdle();
    for (const auto& variant : it->second.variants) {
        if (variant->set) {
            freeDescriptorSets_.push_back(variant->set);
        }
    }
    allocatedAtlases_ -= static_cast<std::uint32_t>(it->second.variants.size());
    fonts_.erase(it);
    return true;
}

nri::Pipeline* TextRenderer::BuildPipeline(nri::Format format, bool wireframe) {
    const nri::VertexAttributeDesc attributes[] = {
        {.d3d = {"POSITION", 0}, .vk = {0}, .offset = static_cast<std::uint32_t>(offsetof(TextVertex, ndcX)),
            .format = nri::Format::RG32_SFLOAT, .streamIndex = 0},
        {.d3d = {"TEXCOORD", 0}, .vk = {1}, .offset = static_cast<std::uint32_t>(offsetof(TextVertex, u)),
            .format = nri::Format::RG32_SFLOAT, .streamIndex = 0},
        {.d3d = {"COLOR", 0}, .vk = {2}, .offset = static_cast<std::uint32_t>(offsetof(TextVertex, r)),
            .format = nri::Format::RGBA32_SFLOAT, .streamIndex = 0},
    };
    const nri::VertexStreamDesc stream{
        .bindingSlot = 0,
        .stepRate = nri::VertexStreamStepRate::PER_VERTEX,
        .stride = sizeof(TextVertex),
    };
    const nri::VertexInputDesc vertexInput{
        .attributes = attributes,
        .attributeNum = 3,
        .streams = &stream,
        .streamNum = 1,
    };

#ifndef NDEBUG
    const nri::ShaderDesc pixelShader = wireframe
        ? nri::ShaderDesc{nri::StageBits::FRAGMENT_SHADER, TextWireframePS, sizeof(TextWireframePS)}
        : nri::ShaderDesc{nri::StageBits::FRAGMENT_SHADER, TextPS, sizeof(TextPS)};
#else
    (void)wireframe;
    const nri::ShaderDesc pixelShader{nri::StageBits::FRAGMENT_SHADER, TextPS, sizeof(TextPS)};
#endif
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, TextVS, sizeof(TextVS)},
        pixelShader,
    };

    const nri::ColorAttachmentDesc color{
        .format = format,
        .colorBlend = {nri::BlendFactor::SRC_ALPHA, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .alphaBlend = {nri::BlendFactor::ONE, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = !wireframe,
    };
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = layout_,
        .vertexInput = &vertexInput,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {
            .fillMode = wireframe ? nri::FillMode::WIREFRAME : nri::FillMode::SOLID,
            .cullMode = nri::CullMode::NONE,
        },
        .outputMerger = {.colors = &color, .colorNum = 1},
        .shaders = shaders,
        .shaderNum = 2,
    };

    nri::Pipeline* result = nullptr;
    CheckNri(gpu_.Core().CreateGraphicsPipeline(gpu_.Device(), desc, result),
        wireframe ? "Create text wireframe pipeline" : "Create text pipeline");
    return result;
}

void TextRenderer::CreatePipeline(nri::Format format) {
    nri::Pipeline* replacement = BuildPipeline(format, false);
    if (pipeline_) {
        gpu_.WaitIdle();
        gpu_.Core().DestroyPipeline(pipeline_);
    }
    pipeline_ = replacement;
    pipelineFormat_ = format;
}

#ifndef NDEBUG
void TextRenderer::CreateWireframePipeline(nri::Format format) {
    nri::Pipeline* replacement = BuildPipeline(format, true);
    if (wireframePipeline_) {
        gpu_.WaitIdle();
        gpu_.Core().DestroyPipeline(wireframePipeline_);
    }
    wireframePipeline_ = replacement;
    wireframePipelineFormat_ = format;
}
#endif

void TextRenderer::Warmup(nri::Format format) {
    if (format != nri::Format::UNKNOWN && format != pipelineFormat_) {
        CreatePipeline(format);
    }
}

void TextRenderer::Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format,
    std::span<const Text> texts) {
    if (texts.empty()) {
        return;
    }

    // Upper bound in O(texts.size()): UTF-8 byte length is always >= visible glyph count.
    std::size_t maxQuads = 0;
    for (const Text& text : texts) {
        if (text.fontSizePixels > 0.0f) {
            maxQuads += text.Content().size();
        }
    }
    if (maxQuads == 0) {
        return;
    }
    if (maxQuads > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("Text glyph count exceeds 32-bit range");
    }

    if (format != pipelineFormat_) {
        CreatePipeline(format);
    }
    EnsureGeometryCapacity(static_cast<std::uint32_t>(maxQuads));

    const auto& core = gpu_.Core();
    const std::uint64_t frameOffsetBytes = static_cast<std::uint64_t>(gpu_.FrameSlot()) * quadCapacity_ *
        4 * sizeof(TextVertex);
    auto* vertices = reinterpret_cast<TextVertex*>(vertexMapped_ + frameOffsetBytes);

    const float viewW = static_cast<float>(viewport.width);
    const float viewH = static_cast<float>(viewport.height);
    const float invW = 1.0f / viewW;
    const float invH = 1.0f / viewH;

    batches_.clear();
    std::uint32_t writtenQuads = 0;
    const FontFamily* cachedFamily = nullptr;
    std::string_view cachedName;

    for (const Text& text : texts) {
        const std::string_view content = text.Content();
        if (content.empty() || text.fontSizePixels <= 0.0f) {
            continue;
        }
        const std::string_view fontName = text.FontResourceName();
        if (!cachedFamily || cachedName != fontName) {
            const auto it = fonts_.find(fontName);
            if (it == fonts_.end()) {
                throw std::runtime_error("Font is not loaded: " + std::string(fontName));
            }
            cachedFamily = &it->second;
            cachedName = it->first;
        }

        const float desiredHeight = text.fontSizePixels * (text.transform.size ? text.transform.size->height : 1.0f);
        const GpuFont* cachedFont = cachedFamily->SelectVariant(desiredHeight);
        if (!cachedFont) {
            continue;
        }

        const std::uint32_t batchStartQuad = writtenQuads;
        const float baseScale = text.fontSizePixels / cachedFont->pixelHeight;
        const float scaleX = baseScale * (text.transform.size ? text.transform.size->width : 1.0f);
        const float scaleY = baseScale * (text.transform.size ? text.transform.size->height : 1.0f);
        const bool rotated = text.transform.rotationRadians != 0.0f;
        const float rawAnchorX = text.transform.position.x * viewW;
        const float rawAnchorY = text.transform.position.y * viewH;
        const float anchorX = rotated ? rawAnchorX : std::round(rawAnchorX);
        const float anchorY = rotated ? rawAnchorY : std::round(rawAnchorY);
        const float sine = rotated ? std::sin(text.transform.rotationRadians) : 0.0f;
        const float cosine = rotated ? std::cos(text.transform.rotationRadians) : 1.0f;

        const auto emitPoint = [&](float lx, float ly, float u, float v) -> TextVertex {
            const float px = rotated ? (anchorX + lx * cosine - ly * sine) : (anchorX + lx);
            const float py = rotated ? (anchorY + lx * sine + ly * cosine) : (anchorY + ly);
            return {
                2.0f * px * invW - 1.0f,
                1.0f - 2.0f * py * invH,
                u,
                v,
                text.color.r,
                text.color.g,
                text.color.b,
                text.color.a,
            };
        };

        float baselineY = rotated ? (cachedFont->ascent * scaleY) : std::round(cachedFont->ascent * scaleY);
        const float lineStep = rotated ? (cachedFont->lineHeight * scaleY) : std::round(cachedFont->lineHeight * scaleY);
        const bool snapVerticalGlyph = !rotated && std::abs(scaleY - 1.0f) < 0.02f;
        std::size_t lineStart = 0;
        while (lineStart <= content.size()) {
            const std::size_t lineEnd = content.find('\n', lineStart);
            const std::string_view line = (lineEnd == std::string_view::npos)
                ? content.substr(lineStart)
                : content.substr(lineStart, lineEnd - lineStart);

            float penX = 0.0f;
            if (text.align != TextAlign::Left) {
                const float lineW = MeasureLineWidth(line, cachedFont->glyphTable, scaleX);
                penX = (text.align == TextAlign::Center) ? (-0.5f * lineW) : (-lineW);
                if (!rotated) {
                    penX = std::round(penX);
                }
            }

            std::size_t pos = 0;
            while (pos < line.size()) {
                const std::uint32_t cp = DecodeUtf8(line, pos);
                if (cp == '\r') {
                    continue;
                }
                const GlyphMetrics& g = cachedFont->glyphTable.Lookup(cp);
                if (g.x1 > g.x0 && g.y1 > g.y0) {
                    const float lx0 = penX + g.x0 * scaleX;
                    const float lx1 = penX + g.x1 * scaleX;
                    const float ly0 = snapVerticalGlyph ? std::round(baselineY + g.y0 * scaleY)
                                                        : (baselineY + g.y0 * scaleY);
                    const float ly1 = snapVerticalGlyph ? std::round(baselineY + g.y1 * scaleY)
                                                        : (baselineY + g.y1 * scaleY);

                    TextVertex* quad = vertices + static_cast<std::size_t>(writtenQuads) * 4;
                    quad[0] = emitPoint(lx0, ly0, g.u0, g.v0);
                    quad[1] = emitPoint(lx1, ly0, g.u1, g.v0);
                    quad[2] = emitPoint(lx0, ly1, g.u0, g.v1);
                    quad[3] = emitPoint(lx1, ly1, g.u1, g.v1);
                    ++writtenQuads;
                }
                penX += g.advance * scaleX;
            }

            if (lineEnd == std::string_view::npos) {
                break;
            }
            lineStart = lineEnd + 1;
            baselineY += lineStep;
        }

        const std::uint32_t addedQuads = writtenQuads - batchStartQuad;
        if (addedQuads > 0) {
            if (!batches_.empty() && batches_.back().font == cachedFont) {
                batches_.back().quadCount += addedQuads;
            } else {
                batches_.push_back({cachedFont, batchStartQuad, addedQuads});
            }
        }
    }

    if (batches_.empty()) {
        return;
    }

    const nri::VertexBufferDesc vertexBuffer{
        .buffer = vertexBuffer_,
        .offset = frameOffsetBytes,
        .stride = sizeof(TextVertex),
    };
    core.CmdSetDescriptorPool(commands, *pool_);
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *layout_);
    core.CmdSetPipeline(commands, *pipeline_);
    core.CmdSetVertexBuffers(commands, 0, &vertexBuffer, 1);
    core.CmdSetIndexBuffer(commands, *indexBuffer_, 0, nri::IndexType::UINT32);

    for (const DrawBatch& batch : batches_) {
        core.CmdSetDescriptorSet(commands, {.descriptorSet = batch.font->set});
        core.CmdDrawIndexed(commands, {
            .indexNum = batch.quadCount * 6,
            .instanceNum = 1,
            .baseIndex = batch.firstQuad * 6,
        });
    }

#ifndef NDEBUG
    if (debugWireframe_) {
        if (format != wireframePipelineFormat_) {
            CreateWireframePipeline(format);
        }
        core.CmdSetPipeline(commands, *wireframePipeline_);
        for (const DrawBatch& batch : batches_) {
            core.CmdDrawIndexed(commands, {
                .indexNum = batch.quadCount * 6,
                .instanceNum = 1,
                .baseIndex = batch.firstQuad * 6,
            });
        }
    }
#endif
}

float TextRenderer::MeasureTextWidth(std::string_view resourceName, std::string_view text,
    float fontSizePixels) const noexcept {
    if (text.empty() || fontSizePixels <= 0.0f) {
        return 0.0f;
    }
    const auto it = fonts_.find(resourceName);
    if (it == fonts_.end()) {
        return 0.0f;
    }
    const GpuFont* font = it->second.SelectVariant(fontSizePixels);
    if (!font || font->pixelHeight <= 0.0f) {
        return 0.0f;
    }
    const float scaleX = fontSizePixels / font->pixelHeight;
    float maxWidth = 0.0f;
    std::size_t lineStart = 0;
    while (lineStart <= text.size()) {
        const std::size_t lineEnd = text.find('\n', lineStart);
        const std::string_view line = (lineEnd == std::string_view::npos)
            ? text.substr(lineStart)
            : text.substr(lineStart, lineEnd - lineStart);
        maxWidth = std::max(maxWidth, MeasureLineWidth(line, font->glyphTable, scaleX));
        if (lineEnd == std::string_view::npos) {
            break;
        }
        lineStart = lineEnd + 1;
    }
    return maxWidth;
}

} // namespace gck
