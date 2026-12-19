#include "platform/Window.hpp"

#include <windows.h>

#include <cstdlib>
#include <optional>
#include <system_error>

namespace gck {
namespace {

constexpr wchar_t WindowClassName[] = L"GameCreationKit.Window";

bool IsEnvFlagEnabled(const char* name) noexcept {
    char* raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw) {
        return false;
    }
    const bool enabled = (len > 1u) && (raw[0] != '0');
    std::free(raw);
    return enabled;
}

bool IsHeadlessWindowByEnvironment() noexcept {
    return IsEnvFlagEnabled("GCK_HEADLESS") || IsEnvFlagEnabled("GCK_MCP_SILENT");
}

[[noreturn]] void ThrowWin32Error(const char* operation) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

std::optional<Key> TranslateVirtualKey(WPARAM wParam) noexcept {
    if (wParam >= 'A' && wParam <= 'Z') {
        return static_cast<Key>(static_cast<std::uint8_t>(Key::A) + (wParam - 'A'));
    }
    if (wParam >= '0' && wParam <= '9') {
        return static_cast<Key>(static_cast<std::uint8_t>(Key::Digit0) + (wParam - '0'));
    }
    if (wParam >= VK_F1 && wParam <= VK_F12) {
        return static_cast<Key>(static_cast<std::uint8_t>(Key::F1) + (wParam - VK_F1));
    }
    switch (wParam) {
    case VK_ESCAPE: return Key::Escape;
    case VK_RETURN: return Key::Enter;
    case VK_SPACE: return Key::Space;
    case VK_TAB: return Key::Tab;
    case VK_BACK: return Key::Backspace;
    case VK_DELETE: return Key::Delete;
    case VK_UP: return Key::Up;
    case VK_DOWN: return Key::Down;
    case VK_LEFT: return Key::Left;
    case VK_RIGHT: return Key::Right;
    case VK_SHIFT: return Key::Shift;
    case VK_CONTROL: return Key::Control;
    case VK_MENU: return Key::Alt;
    case VK_HOME: return Key::Home;
    case VK_END: return Key::End;
    case VK_PRIOR: return Key::PageUp;
    case VK_NEXT: return Key::PageDown;
    default: return std::nullopt;
    }
}

class Win32Window final : public Window {
public:
    explicit Win32Window(const wchar_t* title) {
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor)) {
            ThrowWin32Error("GetMonitorInfoW");
        }

        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = HandleMessage;
        windowClass.hInstance = instance_;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.lpszClassName = WindowClassName;
        if (!RegisterClassW(&windowClass)) {
            ThrowWin32Error("RegisterClassW");
        }

        headless_ = IsHeadlessWindowByEnvironment();
        // Hidden windows run without an initial WM_SETFOCUS.
        inactive_ = !headless_;
        const auto& rect = monitor.rcMonitor;
        const DWORD exStyle = headless_ ? (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) : WS_EX_APPWINDOW;
        hwnd_ = CreateWindowExW(exStyle, WindowClassName, title, WS_POPUP,
            rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
            nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            const auto error = GetLastError();
            UnregisterClassW(WindowClassName, instance_);
            throw std::system_error(static_cast<int>(error), std::system_category(), "CreateWindowExW");
        }

        if (!headless_) {
            // Register Win32 Raw Input for lag-free, acceleration-free relative mouse deltas.
            RAWINPUTDEVICE rawMouse{};
            rawMouse.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
            rawMouse.usUsage = 0x02;     // HID_USAGE_GENERIC_MOUSE
            rawMouse.dwFlags = 0;
            rawMouse.hwndTarget = hwnd_;
            RegisterRawInputDevices(&rawMouse, 1, sizeof(rawMouse));

            ShowWindow(hwnd_, SW_SHOWNORMAL);
        }
    }

    ~Win32Window() override {
        ApplyCursorLock(false);
        DestroyWindow(hwnd_);
        UnregisterClassW(WindowClassName, instance_);
    }

    bool PollEvents() override {
        input_.BeginFrame();
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                return false;
            }

            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return !closeRequested_;
    }

    void WaitForEvents() override {
        if (!WaitMessage()) {
            ThrowWin32Error("WaitMessage");
        }
    }

    void RequestClose() override {
        closeRequested_ = true;
    }

    WindowSize ClientSize() const override {
        if (IsIconic(hwnd_)) {
            return {};
        }

        RECT rect{};
        if (!GetClientRect(hwnd_, &rect)) {
            ThrowWin32Error("GetClientRect");
        }
        return {static_cast<std::uint32_t>(rect.right), static_cast<std::uint32_t>(rect.bottom)};
    }

    bool IsInactive() const override {
        return inactive_;
    }

    void* NativeHandle() const override {
        return hwnd_;
    }

    const InputState& Input() const override {
        return input_;
    }

    void SetCursorLocked(bool locked) override {
        cursorLocked_ = locked;
        ApplyCursorLock(locked && GetForegroundWindow() == hwnd_);
    }

    bool IsCursorLocked() const override {
        return cursorLocked_;
    }

    void InjectKeyInput(Key key, bool down, bool isRepeat = false) override {
        if (down) {
            input_.OnKeyDown(key, isRepeat);
        } else {
            input_.OnKeyUp(key);
        }
    }

    void InjectMouseInput(const SyntheticMouseEvent& event) override {
        if (event.hasPosition) {
            input_.OnMouseMove(event.x, event.y);
        }
        if (event.hasDelta) {
            input_.OnMouseRawDelta(event.dx, event.dy);
        }
        if (event.hasButton) {
            if (event.buttonDown) {
                input_.OnMouseButtonDown(event.button);
            } else {
                input_.OnMouseButtonUp(event.button);
            }
        }
        if (event.wheel != 0.0f) {
            input_.OnMouseWheel(event.wheel);
        }
    }

private:
    void ApplyCursorLock(bool active) noexcept {
        if (headless_) {
            return;
        }
        if (active) {
            RECT client{};
            if (GetClientRect(hwnd_, &client)) {
                POINT tl{client.left, client.top};
                POINT br{client.right, client.bottom};
                ClientToScreen(hwnd_, &tl);
                ClientToScreen(hwnd_, &br);
                const RECT screenRect{tl.x, tl.y, br.x, br.y};
                ClipCursor(&screenRect);
                if (!cursorHidden_) {
                    SetCursorPos((tl.x + br.x) / 2, (tl.y + br.y) / 2);
                }
            }
            if (!cursorHidden_) {
                ShowCursor(FALSE);
                cursorHidden_ = true;
            }
        } else {
            ClipCursor(nullptr);
            if (cursorHidden_) {
                ShowCursor(TRUE);
                cursorHidden_ = false;
            }
        }
    }

    void HandleRawMouseInput(LPARAM lParam) noexcept {
        if (GetForegroundWindow() != hwnd_) {
            return;
        }
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) ==
            static_cast<UINT>(-1)) {
            return;
        }
        if (raw.header.dwType == RIM_TYPEMOUSE && (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
            input_.OnMouseRawDelta(static_cast<float>(raw.data.mouse.lLastX),
                static_cast<float>(raw.data.mouse.lLastY));
        }
    }

    static LRESULT CALLBACK HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }

        auto* window = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (window) {
            switch (message) {
            case WM_CLOSE:
                window->closeRequested_ = true;
                return 0;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
                if (const auto key = TranslateVirtualKey(wParam)) {
                    const bool isRepeat = (lParam & (1LL << 30)) != 0;
                    window->input_.OnKeyDown(*key, isRepeat);
                    if (message == WM_KEYDOWN || *key == Key::Alt) {
                        return 0;
                    }
                }
                break;
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (const auto key = TranslateVirtualKey(wParam)) {
                    window->input_.OnKeyUp(*key);
                    if (message == WM_KEYUP || *key == Key::Alt) {
                        return 0;
                    }
                }
                break;
            case WM_SYSCOMMAND:
                if ((wParam & 0xFFF0u) == SC_KEYMENU) {
                    return 0;
                }
                break;
            case WM_INPUT:
                window->HandleRawMouseInput(lParam);
                return 0;
            case WM_MOUSEMOVE: {
                const float x = static_cast<float>(static_cast<short>(LOWORD(lParam)));
                const float y = static_cast<float>(static_cast<short>(HIWORD(lParam)));
                window->input_.OnMouseMove(x, y);
                return 0;
            }
            case WM_LBUTTONDOWN:
                window->input_.OnMouseButtonDown(MouseButton::Left);
                return 0;
            case WM_LBUTTONUP:
                window->input_.OnMouseButtonUp(MouseButton::Left);
                return 0;
            case WM_RBUTTONDOWN:
                window->input_.OnMouseButtonDown(MouseButton::Right);
                return 0;
            case WM_RBUTTONUP:
                window->input_.OnMouseButtonUp(MouseButton::Right);
                return 0;
            case WM_MBUTTONDOWN:
                window->input_.OnMouseButtonDown(MouseButton::Middle);
                return 0;
            case WM_MBUTTONUP:
                window->input_.OnMouseButtonUp(MouseButton::Middle);
                return 0;
            case WM_XBUTTONDOWN:
                window->input_.OnMouseButtonDown(GET_XBUTTON_WPARAM(wParam) == XBUTTON1
                    ? MouseButton::X1 : MouseButton::X2);
                return TRUE;
            case WM_XBUTTONUP:
                window->input_.OnMouseButtonUp(GET_XBUTTON_WPARAM(wParam) == XBUTTON1
                    ? MouseButton::X1 : MouseButton::X2);
                return TRUE;
            case WM_MOUSEWHEEL: {
                const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) /
                    static_cast<float>(WHEEL_DELTA);
                window->input_.OnMouseWheel(delta);
                return 0;
            }
            case WM_SETFOCUS:
                window->inactive_ = false;
                if (window->cursorLocked_) {
                    window->ApplyCursorLock(true);
                }
                break;
            case WM_KILLFOCUS:
                window->inactive_ = true;
                window->input_.ClearAll();
                window->ApplyCursorLock(false);
                break;
            case WM_SIZE:
            case WM_MOVE:
                if (window->cursorLocked_ && GetForegroundWindow() == hwnd) {
                    window->ApplyCursorLock(true);
                }
                break;
            case WM_DPICHANGED: {
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (suggested) {
                    SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                        suggested->right - suggested->left, suggested->bottom - suggested->top,
                        SWP_NOZORDER | SWP_NOACTIVATE);
                }
                if (window->cursorLocked_ && GetForegroundWindow() == hwnd) {
                    window->ApplyCursorLock(true);
                }
                return 0;
            }
            default:
                break;
            }
        }

        if (message == WM_DISPLAYCHANGE) {
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &monitor)) {
                const auto& rect = monitor.rcMonitor;
                SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                if (window && window->cursorLocked_ && GetForegroundWindow() == hwnd) {
                    window->ApplyCursorLock(true);
                }
            }
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HINSTANCE instance_ = GetModuleHandleW(nullptr);
    HWND hwnd_ = nullptr;
    bool headless_ = false;
    bool inactive_ = true;
    bool closeRequested_ = false;
    bool cursorLocked_ = false;
    bool cursorHidden_ = false;
    InputState input_;
};

} // namespace

std::unique_ptr<Window> CreatePlatformWindow(const wchar_t* title) {
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        GetLastError() != ERROR_ACCESS_DENIED) {
        ThrowWin32Error("SetProcessDpiAwarenessContext");
    }
    return std::make_unique<Win32Window>(title);
}

} // namespace gck
