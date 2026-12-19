#pragma once

#include "Export.hpp"
#include "core/Input.hpp"

#include <cstdint>
#include <memory>

namespace gck {

struct WindowSize {
    std::uint32_t width;
    std::uint32_t height;

    bool operator==(const WindowSize&) const = default;
};

class Window {
public:
    virtual ~Window() = default;

    virtual bool PollEvents() = 0;
    virtual void WaitForEvents() = 0;
    virtual void RequestClose() = 0;
    virtual WindowSize ClientSize() const = 0;
    virtual bool IsInactive() const = 0;
    virtual void* NativeHandle() const = 0;
    virtual const InputState& Input() const = 0;

    virtual void SetCursorLocked(bool locked) = 0;
    virtual bool IsCursorLocked() const = 0;
    virtual void InjectKeyInput(Key /*key*/, bool /*down*/, bool /*isRepeat*/ = false) {}
    virtual void InjectMouseInput(const SyntheticMouseEvent& /*event*/) {}
};

GCK_ENGINE_API std::unique_ptr<Window> CreatePlatformWindow(const wchar_t* title);

} // namespace gck
