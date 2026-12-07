#pragma once

#include "Export.hpp"
#include "core/Input.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"
#include "mid/TextRenderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck {

struct UiRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct UiTheme {
    Color4f panelFill{0.055f, 0.075f, 0.115f, 0.86f};
    Color4f panelBorder{0.22f, 0.34f, 0.50f, 0.60f};
    Color4f headerFill{0.09f, 0.14f, 0.22f, 0.92f};
    Color4f textPrimary{0.93f, 0.96f, 0.99f, 0.98f};
    Color4f textSecondary{0.64f, 0.73f, 0.84f, 0.92f};
    Color4f accent{0.25f, 0.72f, 0.98f, 1.0f};
    Color4f buttonFill{0.11f, 0.16f, 0.24f, 0.92f};
    Color4f buttonHover{0.17f, 0.26f, 0.39f, 0.96f};
    Color4f buttonActive{0.12f, 0.38f, 0.56f, 0.98f};
    Color4f barTrack{0.10f, 0.14f, 0.20f, 0.90f};
    Color4f separator{0.24f, 0.34f, 0.48f, 0.45f};
};

// Lightweight immediate-mode 2D UI system in Engine.dll.
// Batches all rounded SDF panels/bars/buttons into a single instanced draw call + batched TextRenderer pass.
class UiContext final {
public:
    GCK_ENGINE_API static std::unique_ptr<UiContext> Create(GpuContext& gpu, TextRenderer& textRenderer,
        std::string defaultFont = "fonts/Roboto-Regular.ttf", std::uint32_t initialRectCapacity = 256);
    GCK_ENGINE_API ~UiContext();

    UiContext(const UiContext&) = delete;
    UiContext& operator=(const UiContext&) = delete;

    UiTheme& Theme() noexcept { return theme_; }
    const UiTheme& Theme() const noexcept { return theme_; }

    GCK_ENGINE_API void BeginFrame(WindowSize viewport, const InputState& input, bool interactive);
    GCK_ENGINE_API void SetBoldFont(std::string boldFont);

    bool WantsMouse() const noexcept { return wantsMouse_; }
    float LogicalWidth() const noexcept { return logicalWidth_; }
    float LogicalHeight() const noexcept { return logicalHeight_; }

    GCK_ENGINE_API void DrawRect(UiRect rect, Color4f fill, float cornerRadius = 0.0f,
        Color4f border = {}, float borderWidth = 0.0f);
    GCK_ENGINE_API void DrawChamferRect(UiRect rect, Color4f fill, float chamferSize = 4.0f,
        Color4f border = {}, float borderWidth = 0.0f, float dotStrength = 0.0f);
    GCK_ENGINE_API void DrawChevron(float centerX, float centerY, float width, float height,
        float angleRadians, Color4f fill, float thickness = 3.0f,
        Color4f border = {}, float borderWidth = 0.0f);
    GCK_ENGINE_API float MeasureTextWidth(std::string_view text, float fontSize, bool bold = false) const noexcept;
    GCK_ENGINE_API float MeasureTextWidthFont(std::string_view text, float fontSize,
        std::string_view fontResourceName) const noexcept;
    GCK_ENGINE_API void DrawText(float x, float y, std::string_view text, float fontSize,
        Color4f color, TextAlign align = TextAlign::Left, bool bold = false);
    GCK_ENGINE_API void DrawTextFont(float x, float y, std::string_view text, float fontSize,
        Color4f color, std::string_view fontResourceName, TextAlign align = TextAlign::Left);

    GCK_ENGINE_API void BeginPanel(UiRect rect, std::string_view title = {});
    GCK_ENGINE_API void EndPanel();
    GCK_ENGINE_API void Separator(float spacing = 6.0f);
    GCK_ENGINE_API void Label(std::string_view text, Color4f color, float fontSize = 15.0f);
    GCK_ENGINE_API void KeyValue(std::string_view label, std::string_view value, Color4f valueColor,
        float fontSize = 15.0f);
    GCK_ENGINE_API void ProgressBar(float fraction01, Color4f fillColor, float height = 7.0f);
    GCK_ENGINE_API void Sparkline(std::span<const float> values, float maxValue, Color4f barColor,
        float height = 28.0f);
    GCK_ENGINE_API bool Checkbox(std::string_view label, bool& value);
    GCK_ENGINE_API bool Button(std::string_view label);
    GCK_ENGINE_API bool Selector(std::string_view label, std::span<const std::string_view> options,
        std::size_t& selectedIndex);
    GCK_ENGINE_API bool Tabs(std::span<const std::string_view> labels, std::size_t& activeTab);

    GCK_ENGINE_API void Warmup(nri::Format colorFormat);
    GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, nri::Format colorFormat);

private:
    struct alignas(16) GpuUiRect {
        float rectPx[4];
        float fillColor[4];
        float borderColor[4];
        float style[4];
    };
    static_assert(sizeof(GpuUiRect) == 64, "GpuUiRect must match HLSL UiRectInstance");

    struct PanelState {
        UiRect rect{};
        float cursorY = 0.0f;
        float paddingX = 12.0f;
    };

    UiContext(GpuContext& gpu, TextRenderer& textRenderer, std::string defaultFont, std::uint32_t initialRectCapacity);
    void Initialize();
    void EnsureRectBufferCapacity(std::uint32_t requiredRects);
    void CreatePipeline(nri::Format colorFormat);
    bool IsHovered(UiRect rect) const noexcept;
    bool DrawButtonRect(UiRect rect, std::string_view label, float fontSize, float cornerRadius);

    GpuContext& gpu_;
    TextRenderer& textRenderer_;
    std::string defaultFont_;
    std::string boldFont_;
    std::uint32_t initialRectCapacity_;
    UiTheme theme_{};

    WindowSize viewport_{};
    float scale_ = 1.0f;
    float logicalWidth_ = 1920.0f;
    float logicalHeight_ = 1080.0f;
    MousePosition mouseLogical_{};
    bool interactive_ = false;
    bool mouseDown_ = false;
    bool mousePressed_ = false;
    bool wantsMouse_ = false;

    bool hasActivePanel_ = false;
    PanelState activePanel_{};

    std::vector<GpuUiRect> rects_;
    std::vector<Text> texts_;
    std::size_t textCount_ = 0;

    NriPipelineLayout layout_;
    NriDescriptorPool pool_;
    std::array<nri::DescriptorSet*, GpuContext::FramesInFlight> rectSets_{};
    NriPipeline pipeline_;
    nri::Format pipelineFormat_ = nri::Format::UNKNOWN;

    NriBuffer rectBuffer_;
    std::uint8_t* rectMapped_ = nullptr;
    std::uint32_t rectCapacity_ = 0;
    std::uint64_t rectFrameStride_ = 0;
    std::array<NriDescriptor, GpuContext::FramesInFlight> rectViews_{};
};

} // namespace gck
