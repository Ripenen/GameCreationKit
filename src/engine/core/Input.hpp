#pragma once

#include <bitset>
#include <cstddef>
#include <cstdint>

namespace gck {

enum class Key : std::uint8_t {
    Escape,
    Enter,
    Space,
    Tab,
    Backspace,
    Delete,
    Up,
    Down,
    Left,
    Right,
    Shift,
    Control,
    Alt,
    Home,
    End,
    PageUp,
    PageDown,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Digit0, Digit1, Digit2, Digit3, Digit4, Digit5, Digit6, Digit7, Digit8, Digit9,
    Count,
};

enum class MouseButton : std::uint8_t {
    Left,
    Right,
    Middle,
    X1,
    X2,
    Count,
};

struct MousePosition {
    float x = 0.0f;
    float y = 0.0f;
};

struct SyntheticMouseEvent {
    bool hasDelta = false;
    float dx = 0.0f;
    float dy = 0.0f;
    bool hasPosition = false;
    float x = 0.0f;
    float y = 0.0f;
    bool hasButton = false;
    MouseButton button = MouseButton::Left;
    bool buttonDown = false;
    float wheel = 0.0f;
};

class InputState final {
public:
    void BeginFrame() noexcept {
        pressed_.reset();
        released_.reset();
        mousePressed_.reset();
        mouseReleased_.reset();
        mouseDelta_ = {};
        mouseWheelDelta_ = 0.0f;
    }

    void OnKeyDown(Key key, bool isRepeat) noexcept {
        const auto idx = static_cast<std::size_t>(key);
        if (idx < kKeyCount) {
            down_.set(idx);
            if (!isRepeat) {
                pressed_.set(idx);
            }
        }
    }

    void OnKeyUp(Key key) noexcept {
        const auto idx = static_cast<std::size_t>(key);
        if (idx < kKeyCount) {
            down_.reset(idx);
            released_.set(idx);
        }
    }

    void OnMouseButtonDown(MouseButton button) noexcept {
        const auto idx = static_cast<std::size_t>(button);
        if (idx < kMouseButtonCount) {
            if (!mouseDown_.test(idx)) {
                mousePressed_.set(idx);
            }
            mouseDown_.set(idx);
        }
    }

    void OnMouseButtonUp(MouseButton button) noexcept {
        const auto idx = static_cast<std::size_t>(button);
        if (idx < kMouseButtonCount) {
            mouseDown_.reset(idx);
            mouseReleased_.set(idx);
        }
    }

    void OnMouseMove(float x, float y) noexcept {
        mousePosition_ = {x, y};
    }

    void OnMouseRawDelta(float dx, float dy) noexcept {
        mouseDelta_.x += dx;
        mouseDelta_.y += dy;
    }

    void OnMouseWheel(float wheelNotches) noexcept {
        mouseWheelDelta_ += wheelNotches;
    }

    void ClearAll() noexcept {
        down_.reset();
        pressed_.reset();
        released_.reset();
        mouseDown_.reset();
        mousePressed_.reset();
        mouseReleased_.reset();
        mouseDelta_ = {};
        mouseWheelDelta_ = 0.0f;
    }

    bool IsDown(Key key) const noexcept {
        const auto idx = static_cast<std::size_t>(key);
        return idx < kKeyCount && down_[idx];
    }
    bool WasPressed(Key key) const noexcept {
        const auto idx = static_cast<std::size_t>(key);
        return idx < kKeyCount && pressed_[idx];
    }
    bool WasReleased(Key key) const noexcept {
        const auto idx = static_cast<std::size_t>(key);
        return idx < kKeyCount && released_[idx];
    }

    bool IsMouseDown(MouseButton button) const noexcept {
        const auto idx = static_cast<std::size_t>(button);
        return idx < kMouseButtonCount && mouseDown_[idx];
    }
    bool WasMousePressed(MouseButton button) const noexcept {
        const auto idx = static_cast<std::size_t>(button);
        return idx < kMouseButtonCount && mousePressed_[idx];
    }
    bool WasMouseReleased(MouseButton button) const noexcept {
        const auto idx = static_cast<std::size_t>(button);
        return idx < kMouseButtonCount && mouseReleased_[idx];
    }

    MousePosition CursorPosition() const noexcept { return mousePosition_; }
    MousePosition MouseDelta() const noexcept { return mouseDelta_; }
    float MouseWheelDelta() const noexcept { return mouseWheelDelta_; }

private:
    static constexpr std::size_t kKeyCount = static_cast<std::size_t>(Key::Count);
    static constexpr std::size_t kMouseButtonCount = static_cast<std::size_t>(MouseButton::Count);

    std::bitset<kKeyCount> down_;
    std::bitset<kKeyCount> pressed_;
    std::bitset<kKeyCount> released_;

    std::bitset<kMouseButtonCount> mouseDown_;
    std::bitset<kMouseButtonCount> mousePressed_;
    std::bitset<kMouseButtonCount> mouseReleased_;

    MousePosition mousePosition_{};
    MousePosition mouseDelta_{};
    float mouseWheelDelta_ = 0.0f;
};

} // namespace gck
