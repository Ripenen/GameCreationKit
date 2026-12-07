#include "mid/Ui.hpp"

#include <UiPS.hpp>
#include <UiVS.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace gck {

UiContext::UiContext(GpuContext& gpu, TextRenderer& textRenderer, std::string defaultFont,
    std::uint32_t initialRectCapacity)
    : gpu_(gpu),
      textRenderer_(textRenderer),
      defaultFont_(std::move(defaultFont)),
      initialRectCapacity_(std::max<std::uint32_t>(initialRectCapacity, 64)) {}

std::unique_ptr<UiContext> UiContext::Create(GpuContext& gpu, TextRenderer& textRenderer,
    std::string defaultFont, std::uint32_t initialRectCapacity) {
    auto ctx = std::unique_ptr<UiContext>(
        new UiContext(gpu, textRenderer, std::move(defaultFont), initialRectCapacity));
    ctx->Initialize();
    return ctx;
}

UiContext::~UiContext() {
    gpu_.WaitIdle();
    if (rectMapped_ && rectBuffer_) {
        gpu_.Core().UnmapBuffer(*rectBuffer_);
        rectMapped_ = nullptr;
    }
}

void UiContext::Initialize() {
    const auto& core = gpu_.Core();

    rects_.reserve(initialRectCapacity_);
    texts_.reserve(64);

    const nri::DescriptorRangeDesc range{0, 1, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER};
    const nri::DescriptorSetDesc setDesc{0, &range, 1};
    const nri::RootConstantDesc rootConst{0, sizeof(float) * 2u, nri::StageBits::VERTEX_SHADER};
    const nri::PipelineLayoutDesc layoutDesc{
        .rootRegisterSpace = 1,
        .rootConstants = &rootConst,
        .rootConstantNum = 1,
        .descriptorSets = &setDesc,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, layout_.Out(core)), "Create UI pipeline layout");

    const nri::DescriptorPoolDesc poolDesc{
        .descriptorSetMaxNum = GpuContext::FramesInFlight,
        .structuredBufferMaxNum = GpuContext::FramesInFlight,
    };
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), poolDesc, pool_.Out(core)), "Create UI descriptor pool");
    CheckNri(core.AllocateDescriptorSets(*pool_, *layout_, 0, rectSets_.data(), GpuContext::FramesInFlight, 0),
        "Allocate UI descriptor sets");

    EnsureRectBufferCapacity(initialRectCapacity_);
}

void UiContext::EnsureRectBufferCapacity(std::uint32_t requiredRects) {
    if (requiredRects <= rectCapacity_) {
        return;
    }

    std::uint32_t newCapacity = rectCapacity_ ? rectCapacity_ : initialRectCapacity_;
    while (newCapacity < requiredRects) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredRects;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();

    const std::uint64_t srvAlign = std::max<std::uint64_t>(
        1, core.GetDeviceDesc(gpu_.Device()).memoryAlignment.bufferShaderResourceOffset);
    const std::uint64_t frameAlign = std::lcm<std::uint64_t>(sizeof(GpuUiRect), srvAlign);
    const std::uint64_t newFrameStride = AlignUp(static_cast<std::uint64_t>(newCapacity) * sizeof(GpuUiRect), frameAlign);
    const std::uint64_t totalBytes = newFrameStride * GpuContext::FramesInFlight;

    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = totalBytes,
            .structureStride = sizeof(GpuUiRect),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create UI rect structured buffer");

    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not map UI rect buffer");
    }

    std::array<NriDescriptor, GpuContext::FramesInFlight> newViews{};
    try {
        for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
            CheckNri(core.CreateBufferView({
                .buffer = newBuffer.Get(),
                .type = nri::BufferView::STRUCTURED_BUFFER,
                .offset = newFrameStride * i,
                .size = static_cast<std::uint64_t>(newCapacity) * sizeof(GpuUiRect),
                .structureStride = sizeof(GpuUiRect),
            }, newViews[i].Out(core)), "Create UI rect buffer view");
        }
    } catch (...) {
        core.UnmapBuffer(*newBuffer);
        throw;
    }

    if (rectMapped_ && rectBuffer_) {
        core.UnmapBuffer(*rectBuffer_);
        rectMapped_ = nullptr;
    }
    if (rectBuffer_) {
        gpu_.DeferRelease(std::move(rectBuffer_));
    }
    for (auto& oldView : rectViews_) {
        if (oldView) {
            gpu_.DeferRelease(std::move(oldView));
        }
    }
    rectViews_ = std::move(newViews);
    rectBuffer_ = std::move(newBuffer);
    rectMapped_ = newMapped;
    rectCapacity_ = newCapacity;
    rectFrameStride_ = newFrameStride;

    for (std::uint32_t i = 0; i < GpuContext::FramesInFlight; ++i) {
        const nri::Descriptor* view = rectViews_[i].Get();
        const nri::UpdateDescriptorRangeDesc update{
            .descriptorSet = rectSets_[i],
            .rangeIndex = 0,
            .descriptors = &view,
            .descriptorNum = 1,
        };
        core.UpdateDescriptorRanges(&update, 1);
    }
}

void UiContext::CreatePipeline(nri::Format colorFormat) {
    if (pipeline_ && colorFormat == pipelineFormat_) {
        return;
    }
    if (pipeline_) {
        gpu_.DeferRelease(std::move(pipeline_));
    }

    const auto& core = gpu_.Core();
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, UiVS, sizeof(UiVS)},
        {nri::StageBits::FRAGMENT_SHADER, UiPS, sizeof(UiPS)},
    };
    const nri::ColorAttachmentDesc colorAttachment{
        .format = colorFormat,
        .colorBlend = {nri::BlendFactor::SRC_ALPHA, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .alphaBlend = {nri::BlendFactor::ONE, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = true,
    };
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = layout_.Get(),
        .vertexInput = nullptr,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
        .outputMerger = {.colors = &colorAttachment, .colorNum = 1},
        .shaders = shaders,
        .shaderNum = 2,
    };
    CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, pipeline_.Out(core)), "Create UI graphics pipeline");
    pipelineFormat_ = colorFormat;
}

void UiContext::Warmup(nri::Format colorFormat) {
    if (colorFormat != nri::Format::UNKNOWN) {
        CreatePipeline(colorFormat);
        textRenderer_.Warmup(colorFormat);
    }
}

void UiContext::BeginFrame(WindowSize viewport, const InputState& input, bool interactive) {
    viewport_ = viewport;
    scale_ = viewport.height > 0 ? std::clamp(static_cast<float>(viewport.height) / 1080.0f, 0.75f, 2.0f) : 1.0f;
    logicalWidth_ = viewport.width > 0 ? static_cast<float>(viewport.width) / scale_ : 1920.0f;
    logicalHeight_ = viewport.height > 0 ? static_cast<float>(viewport.height) / scale_ : 1080.0f;

    const MousePosition rawCursor = input.CursorPosition();
    mouseLogical_ = {rawCursor.x / scale_, rawCursor.y / scale_};
    interactive_ = interactive;
    mouseDown_ = interactive && input.IsMouseDown(MouseButton::Left);
    mousePressed_ = interactive && input.WasMousePressed(MouseButton::Left);
    wantsMouse_ = false;
    hasActivePanel_ = false;

    rects_.clear();
    textCount_ = 0;
}

bool UiContext::IsHovered(UiRect rect) const noexcept {
    return interactive_ &&
        mouseLogical_.x >= rect.x && mouseLogical_.x <= rect.x + rect.width &&
        mouseLogical_.y >= rect.y && mouseLogical_.y <= rect.y + rect.height;
}

void UiContext::DrawRect(UiRect rect, Color4f fill, float cornerRadius, Color4f border, float borderWidth) {
    rects_.push_back({
        .rectPx = {rect.x * scale_, rect.y * scale_, rect.width * scale_, rect.height * scale_},
        .fillColor = {fill.r, fill.g, fill.b, fill.a},
        .borderColor = {border.r, border.g, border.b, border.a},
        .style = {cornerRadius * scale_, borderWidth * scale_, 0.0f, 0.0f},
    });
}

void UiContext::DrawChamferRect(UiRect rect, Color4f fill, float chamferSize, Color4f border,
    float borderWidth, float dotStrength) {
    rects_.push_back({
        .rectPx = {rect.x * scale_, rect.y * scale_, rect.width * scale_, rect.height * scale_},
        .fillColor = {fill.r, fill.g, fill.b, fill.a},
        .borderColor = {border.r, border.g, border.b, border.a},
        .style = {chamferSize * scale_, borderWidth * scale_, dotStrength, 2.0f},
    });
}

void UiContext::SetBoldFont(std::string boldFont) {
    boldFont_ = std::move(boldFont);
}

float UiContext::MeasureTextWidth(std::string_view text, float fontSize, bool bold) const noexcept {
    const std::string_view fontName = (bold && !boldFont_.empty())
        ? std::string_view{boldFont_}
        : std::string_view{defaultFont_};
    return MeasureTextWidthFont(text, fontSize, fontName);
}

float UiContext::MeasureTextWidthFont(std::string_view text, float fontSize,
    std::string_view fontResourceName) const noexcept {
    if (text.empty() || fontSize <= 0.0f || scale_ <= 0.0f) {
        return 0.0f;
    }
    const std::string_view fontName = fontResourceName.empty() ? std::string_view{defaultFont_} : fontResourceName;
    const float scaledSize = std::round(fontSize * scale_);
    return textRenderer_.MeasureTextWidth(fontName, text, scaledSize) / scale_;
}

void UiContext::DrawChevron(float centerX, float centerY, float width, float height,
    float angleRadians, Color4f fill, float thickness, Color4f border, float borderWidth) {
    if (width <= 0.0f || height <= 0.0f) {
        return;
    }
    rects_.push_back({
        .rectPx = {(centerX - width * 0.5f) * scale_, (centerY - height * 0.5f) * scale_,
                   width * scale_, height * scale_},
        .fillColor = {fill.r, fill.g, fill.b, fill.a},
        .borderColor = {border.r, border.g, border.b, border.a},
        .style = {thickness * scale_, borderWidth * scale_, angleRadians, 1.0f},
    });
}

void UiContext::DrawText(float x, float y, std::string_view text, float fontSize, Color4f color,
    TextAlign align, bool bold) {
    const std::string_view fontName = (bold && !boldFont_.empty())
        ? std::string_view{boldFont_}
        : std::string_view{defaultFont_};
    DrawTextFont(x, y, text, fontSize, color, fontName, align);
}

void UiContext::DrawTextFont(float x, float y, std::string_view text, float fontSize, Color4f color,
    std::string_view fontResourceName, TextAlign align) {
    if (text.empty() || viewport_.width == 0 || viewport_.height == 0) {
        return;
    }
    const std::string_view fontName = fontResourceName.empty() ? std::string_view{defaultFont_} : fontResourceName;
    const Position2D pos{
        std::round(x * scale_) / static_cast<float>(viewport_.width),
        std::round(y * scale_) / static_cast<float>(viewport_.height),
    };
    const float scaledSize = std::round(fontSize * scale_);
    if (textCount_ < texts_.size()) {
        Text& slot = texts_[textCount_++];
        slot.SetFontResourceName(fontName);
        slot.transform = {pos, std::nullopt, 0.0f};
        slot.color = color;
        slot.fontSizePixels = scaledSize;
        slot.align = align;
        slot.SetContent(text);
    } else {
        texts_.emplace_back(pos, std::string(fontName), std::string(text), scaledSize, color, align);
        ++textCount_;
    }
}

void UiContext::BeginPanel(UiRect rect, std::string_view title) {
    if (IsHovered(rect)) {
        wantsMouse_ = true;
    }

    DrawRect(rect, theme_.panelFill, 8.0f, theme_.panelBorder, 1.25f);
    activePanel_.rect = rect;
    activePanel_.paddingX = 14.0f;
    activePanel_.cursorY = rect.y + 10.0f;

    if (!title.empty()) {
        constexpr float HeaderHeight = 30.0f;
        DrawRect({rect.x + 1.0f, rect.y + 1.0f, rect.width - 2.0f, HeaderHeight}, theme_.headerFill, 7.0f);
        DrawRect({rect.x + 1.0f, rect.y + HeaderHeight - 1.0f, rect.width - 2.0f, 1.0f}, theme_.separator);
        DrawText(rect.x + activePanel_.paddingX, rect.y + 7.0f, title, 16.0f, theme_.textPrimary);
        activePanel_.cursorY = rect.y + HeaderHeight + 10.0f;
    }
    hasActivePanel_ = true;
}

void UiContext::EndPanel() {
    hasActivePanel_ = false;
}

void UiContext::Separator(float spacing) {
    if (!hasActivePanel_) {
        return;
    }
    activePanel_.cursorY += spacing * 0.5f;
    DrawRect({activePanel_.rect.x + activePanel_.paddingX, activePanel_.cursorY,
        activePanel_.rect.width - activePanel_.paddingX * 2.0f, 1.0f}, theme_.separator);
    activePanel_.cursorY += spacing * 0.5f + 2.0f;
}

void UiContext::Label(std::string_view text, Color4f color, float fontSize) {
    if (!hasActivePanel_) {
        return;
    }
    DrawText(activePanel_.rect.x + activePanel_.paddingX, activePanel_.cursorY, text, fontSize, color);
    activePanel_.cursorY += fontSize + 6.0f;
}

void UiContext::KeyValue(std::string_view label, std::string_view value, Color4f valueColor, float fontSize) {
    if (!hasActivePanel_) {
        return;
    }
    const float leftX = activePanel_.rect.x + activePanel_.paddingX;
    const float rightX = activePanel_.rect.x + activePanel_.rect.width - activePanel_.paddingX;
    DrawText(leftX, activePanel_.cursorY, label, fontSize, theme_.textSecondary);
    DrawText(rightX, activePanel_.cursorY, value, fontSize, valueColor, TextAlign::Right);
    activePanel_.cursorY += fontSize + 6.0f;
}

void UiContext::ProgressBar(float fraction01, Color4f fillColor, float height) {
    if (!hasActivePanel_) {
        return;
    }
    const float x = activePanel_.rect.x + activePanel_.paddingX;
    const float w = activePanel_.rect.width - activePanel_.paddingX * 2.0f;
    const float radius = height * 0.5f;
    DrawRect({x, activePanel_.cursorY, w, height}, theme_.barTrack, radius);

    const float clamped = std::clamp(fraction01, 0.0f, 1.0f);
    if (clamped > 0.005f) {
        const float fillW = std::max(w * clamped, height);
        DrawRect({x, activePanel_.cursorY, std::min(fillW, w), height}, fillColor, radius);
    }
    activePanel_.cursorY += height + 8.0f;
}

void UiContext::Sparkline(std::span<const float> values, float maxValue, Color4f barColor, float height) {
    if (!hasActivePanel_ || values.empty()) {
        return;
    }
    const float x = activePanel_.rect.x + activePanel_.paddingX;
    const float y = activePanel_.cursorY;
    const float w = activePanel_.rect.width - activePanel_.paddingX * 2.0f;

    DrawRect({x, y, w, height}, theme_.barTrack, 4.0f, theme_.separator, 1.0f);

    const float innerX = x + 3.0f;
    const float innerY = y + 3.0f;
    const float innerW = std::max(w - 6.0f, 1.0f);
    const float innerH = std::max(height - 6.0f, 1.0f);
    const float step = innerW / static_cast<float>(values.size());
    const float barW = std::max(step - 1.0f, 1.0f);
    const float safeMax = std::max(maxValue, 0.001f);

    for (std::size_t i = 0; i < values.size(); ++i) {
        const float frac = std::clamp(values[i] / safeMax, 0.04f, 1.0f);
        const float bh = innerH * frac;
        const float bx = innerX + static_cast<float>(i) * step;
        const float by = innerY + innerH - bh;
        Color4f col = barColor;
        if (frac > 0.78f) {
            col = {0.96f, 0.34f, 0.28f, 0.95f};
        } else if (frac > 0.52f) {
            col = {0.98f, 0.74f, 0.24f, 0.95f};
        }
        DrawRect({bx, by, barW, bh}, col, 1.0f);
    }

    activePanel_.cursorY += height + 8.0f;
}

bool UiContext::Checkbox(std::string_view label, bool& value) {
    if (!hasActivePanel_) {
        return false;
    }
    constexpr float RowH = 24.0f;
    constexpr float BoxSize = 16.0f;
    const UiRect rowRect{
        activePanel_.rect.x + activePanel_.paddingX - 4.0f,
        activePanel_.cursorY,
        activePanel_.rect.width - activePanel_.paddingX * 2.0f + 8.0f,
        RowH,
    };

    const bool hovered = IsHovered(rowRect);
    if (hovered) {
        wantsMouse_ = true;
        DrawRect(rowRect, {0.16f, 0.23f, 0.34f, 0.55f}, 4.0f);
    }

    const UiRect boxRect{
        activePanel_.rect.x + activePanel_.paddingX,
        activePanel_.cursorY + (RowH - BoxSize) * 0.5f,
        BoxSize,
        BoxSize,
    };
    DrawRect(boxRect, value ? theme_.accent : theme_.barTrack, 3.5f,
        hovered ? theme_.textPrimary : theme_.panelBorder, 1.2f);
    if (value) {
        DrawRect({boxRect.x + 4.0f, boxRect.y + 4.0f, BoxSize - 8.0f, BoxSize - 8.0f},
            {0.98f, 0.99f, 1.0f, 1.0f}, 1.5f);
    }

    DrawText(boxRect.x + BoxSize + 9.0f, activePanel_.cursorY + 4.0f, label, 15.0f, theme_.textPrimary);
    activePanel_.cursorY += RowH + 4.0f;

    if (hovered && mousePressed_) {
        value = !value;
        return true;
    }
    return false;
}

bool UiContext::DrawButtonRect(UiRect rect, std::string_view label, float fontSize, float cornerRadius) {
    const bool hovered = IsHovered(rect);
    const bool pressed = hovered && mouseDown_;
    if (hovered) {
        wantsMouse_ = true;
    }

    const Color4f fill = pressed ? theme_.buttonActive : (hovered ? theme_.buttonHover : theme_.buttonFill);
    const Color4f border = hovered ? theme_.accent : theme_.panelBorder;
    DrawRect(rect, fill, cornerRadius, border, 1.1f);
    DrawText(rect.x + rect.width * 0.5f, rect.y + std::round((rect.height - fontSize) * 0.5f) - 1.0f,
        label, fontSize, theme_.textPrimary, TextAlign::Center);
    return hovered && mousePressed_;
}

bool UiContext::Button(std::string_view label) {
    if (!hasActivePanel_) {
        return false;
    }
    constexpr float ButtonH = 28.0f;
    const UiRect btnRect{
        activePanel_.rect.x + activePanel_.paddingX,
        activePanel_.cursorY,
        activePanel_.rect.width - activePanel_.paddingX * 2.0f,
        ButtonH,
    };
    activePanel_.cursorY += ButtonH + 6.0f;
    return DrawButtonRect(btnRect, label, 15.0f, 5.0f);
}

bool UiContext::Selector(std::string_view label, std::span<const std::string_view> options,
    std::size_t& selectedIndex) {
    if (!hasActivePanel_ || options.empty()) {
        return false;
    }
    selectedIndex %= options.size();

    const float leftX = activePanel_.rect.x + activePanel_.paddingX;
    const float contentW = activePanel_.rect.width - activePanel_.paddingX * 2.0f;
    if (!label.empty()) {
        DrawText(leftX, activePanel_.cursorY, label, 14.0f, theme_.textSecondary);
        activePanel_.cursorY += 18.0f;
    }

    constexpr float RowH = 28.0f;
    constexpr float ArrowW = 28.0f;
    constexpr float Gap = 4.0f;
    const float valueW = std::max(contentW - (ArrowW + Gap) * 2.0f, 40.0f);

    const UiRect prevRect{leftX, activePanel_.cursorY, ArrowW, RowH};
    const UiRect valueRect{leftX + ArrowW + Gap, activePanel_.cursorY, valueW, RowH};
    const UiRect nextRect{valueRect.x + valueW + Gap, activePanel_.cursorY, ArrowW, RowH};
    activePanel_.cursorY += RowH + 8.0f;

    const bool prevClicked = DrawButtonRect(prevRect, "<", 15.0f, 5.0f);
    const bool valueHovered = IsHovered(valueRect);
    if (valueHovered) {
        wantsMouse_ = true;
    }
    const Color4f valueFill = valueHovered ? Color4f{0.13f, 0.19f, 0.28f, 0.94f} : theme_.barTrack;
    const Color4f valueBorder = valueHovered ? theme_.accent : theme_.panelBorder;
    DrawRect(valueRect, valueFill, 5.0f, valueBorder, 1.0f);
    DrawText(valueRect.x + valueRect.width * 0.5f, valueRect.y + std::round((RowH - 15.0f) * 0.5f) - 1.0f,
        options[selectedIndex], 15.0f, theme_.textPrimary, TextAlign::Center);

    const bool nextClicked = DrawButtonRect(nextRect, ">", 15.0f, 5.0f);
    if (prevClicked) {
        selectedIndex = (selectedIndex + options.size() - 1) % options.size();
        return true;
    }
    if (nextClicked || (valueHovered && mousePressed_)) {
        selectedIndex = (selectedIndex + 1) % options.size();
        return true;
    }
    return false;
}

bool UiContext::Tabs(std::span<const std::string_view> labels, std::size_t& activeTab) {
    if (!hasActivePanel_ || labels.empty()) {
        return false;
    }
    activeTab %= labels.size();

    constexpr float RowH = 26.0f;
    constexpr float Gap = 4.0f;
    const float leftX = activePanel_.rect.x + activePanel_.paddingX;
    const float contentW = activePanel_.rect.width - activePanel_.paddingX * 2.0f;
    const float tabW = (contentW - Gap * static_cast<float>(labels.size() - 1)) / static_cast<float>(labels.size());

    bool changed = false;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        const UiRect tabRect{leftX + static_cast<float>(i) * (tabW + Gap), activePanel_.cursorY, tabW, RowH};
        const bool hovered = IsHovered(tabRect);
        const bool selected = (i == activeTab);
        if (hovered) {
            wantsMouse_ = true;
        }
        const Color4f fill = selected
            ? Color4f{0.20f, 0.34f, 0.52f, 0.96f}
            : (hovered ? theme_.buttonHover : theme_.barTrack);
        const Color4f border = (selected || hovered) ? theme_.accent : theme_.panelBorder;
        DrawRect(tabRect, fill, 5.0f, border, selected ? 1.5f : 1.0f);
        DrawText(tabRect.x + tabRect.width * 0.5f, tabRect.y + std::round((RowH - 14.0f) * 0.5f) - 1.0f,
            labels[i], 14.0f, selected ? theme_.textPrimary : theme_.textSecondary, TextAlign::Center);
        if (hovered && mousePressed_ && !selected) {
            activeTab = i;
            changed = true;
        }
    }
    activePanel_.cursorY += RowH + 8.0f;
    return changed;
}

void UiContext::Draw(nri::CommandBuffer& commands, nri::Format colorFormat) {
    if (viewport_.width == 0 || viewport_.height == 0) {
        return;
    }

    if (!rects_.empty()) {
        CreatePipeline(colorFormat);
        EnsureRectBufferCapacity(static_cast<std::uint32_t>(rects_.size()));

        const std::uint32_t frameSlot = gpu_.FrameSlot();
        std::memcpy(rectMapped_ + rectFrameStride_ * frameSlot, rects_.data(), rects_.size() * sizeof(GpuUiRect));

        const float invViewport[2] = {
            1.0f / static_cast<float>(viewport_.width),
            1.0f / static_cast<float>(viewport_.height),
        };
        const auto& core = gpu_.Core();
        core.CmdSetDescriptorPool(commands, *pool_);
        core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *layout_);
        core.CmdSetPipeline(commands, *pipeline_);
        core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = rectSets_[frameSlot]});
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = invViewport, .size = sizeof(invViewport)});
        core.CmdDraw(commands, {.vertexNum = 6, .instanceNum = static_cast<std::uint32_t>(rects_.size())});
    }

    if (textCount_ > 0) {
        textRenderer_.Draw(commands, viewport_, colorFormat, std::span<const Text>(texts_.data(), textCount_));
    }
}

} // namespace gck
