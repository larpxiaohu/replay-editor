// SPDX-License-Identifier: GPL-3.0-only
#include "replay/fault_guard.hpp"
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include <windows.h>
#include <windowsx.h>
#include <cfloat>

namespace replay::input {
namespace {
// The host's lock is a rectangle of one pixel.
bool pointer_locked() {
    RECT clip{};
    return GetClipCursor(&clip) && clip.right - clip.left <= 2 && clip.bottom - clip.top <= 2;
}
bool pointer_hidden() {
    CURSORINFO info{sizeof(info)};
    return GetCursorInfo(&info) && !(info.flags & CURSOR_SHOWING);
}
}

Route EditorInput::handle_host(const XiaohuInput& ev) {
    if (ev.kind == 2) {
        if (ev.pad) {
            const auto& p = *ev.pad;
            const auto moved = [](float v) { return v > .5f || v < -.5f; };
            if (p.buttons || moved(p.left_x) || moved(p.left_y) || moved(p.right_x) || moved(p.right_y) ||
                moved(p.left_trigger) || moved(p.right_trigger))
                padInUse_.store(true, std::memory_order_relaxed);
        }
        const bool chord = pad_chord(ev.pad);
        // The chord's buttons mean nothing else, neither to the editor nor to the title.
        const XiaohuPad rest{};
        const XiaohuPad* shown = chord ? &rest : ev.pad;
        gamepad_.sample(shown);
        sample_flight_pad(shown);
        return {context().editor_open || chord, false};
    }
    if (ev.kind != 1) return {};
    const auto message = ev.message;
    switch (message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        unsigned vk = static_cast<unsigned>(ev.wparam);
        bool extended = (ev.lparam & (1u << 24)) != 0;
        if (vk == VK_SHIFT) vk = ((ev.lparam >> 16) & 0xff) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        if (vk == VK_CONTROL) vk = extended ? VK_RCONTROL : VK_LCONTROL;
        if (vk == VK_MENU) vk = extended ? VK_RMENU : VK_LMENU;
        return handle({Kind::key, vk, message == WM_KEYDOWN || message == WM_SYSKEYDOWN});
    }
    case WM_INPUT: {
        const auto ctx = context();
        if (ev.lparam && (capture_.load() & 1) && pointer_locked()) {
            RAWINPUT raw{};
            UINT size = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(ev.lparam), RID_INPUT,
                                &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                pointer_.move(float(raw.data.mouse.lLastX), float(raw.data.mouse.lLastY),
                              float(surfaceW_.load()), float(surfaceH_.load()));
                drawPointer_.store(true);
                if (pointer_.x >= 0.f) handle({Kind::position, 0, false, pointer_.x, pointer_.y});
            }
            return {ctx.editor_open, false};
        }
        if (ev.lparam && flight_look_active()) {
            RAWINPUT raw{};
            UINT size = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(ev.lparam), RID_INPUT,
                                &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                raw.header.dwType == RIM_TYPEMOUSE &&
                (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 &&
                (raw.data.mouse.lLastX || raw.data.mouse.lLastY)) {
                accumulate_flight_mouse(float(raw.data.mouse.lLastX),
                                        float(raw.data.mouse.lLastY), true);
            }
        }
        return {ctx.editor_open, false};
    }
    case WM_SETFOCUS: case WM_KILLFOCUS:
        return handle({Kind::focus, 0, message == WM_SETFOCUS});
    case WM_CHAR: case WM_SYSCHAR:
        return handle({Kind::utf16, static_cast<unsigned>(ev.wparam)});
    case WM_UNICHAR:
        if (ev.wparam == UNICODE_NOCHAR) return {context().editor_open, false};
        return handle({Kind::character, static_cast<unsigned>(ev.wparam)});
    case WM_MOUSEMOVE: {
        float x = float(GET_X_LPARAM(ev.lparam)), y = float(GET_Y_LPARAM(ev.lparam));
        const bool window = (capture_.load() & 1) != 0;
        if (ev.hwnd && (window || flightAllowUiMouse_.load())) {
            if (window && pointer_locked()) return {true, false}; // always the same pixel
            // The picture may be drawn larger or smaller than the window.
            RECT client{};
            const float w = float(surfaceW_.load()), h = float(surfaceH_.load());
            if (w > 0.f && h > 0.f && GetClientRect(reinterpret_cast<HWND>(ev.hwnd), &client) &&
                client.right > 0 && client.bottom > 0) {
                x *= w / float(client.right);
                y *= h / float(client.bottom);
            }
            if (window) {
                pointer_.x = x;
                pointer_.y = y;
                drawPointer_.store(pointer_hidden());
            }
        }
        return handle({Kind::position, 0, false, x, y});
    }
    case WM_MOUSELEAVE:
        return handle({Kind::position, 0, false, -FLT_MAX, -FLT_MAX});
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        const float delta = float(GET_WHEEL_DELTA_WPARAM(ev.wparam)) / WHEEL_DELTA;
        return handle({Kind::wheel, 0, false, message == WM_MOUSEHWHEEL ? -delta : 0.f,
                                              message == WM_MOUSEWHEEL ? delta : 0.f});
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP:
        return handle({Kind::button, 0, message != WM_LBUTTONUP});
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_RBUTTONUP:
        return handle({Kind::button, 1, message != WM_RBUTTONUP});
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_MBUTTONUP:
        return handle({Kind::button, 2, message != WM_MBUTTONUP});
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: case WM_XBUTTONUP:
        return handle({Kind::button, GET_XBUTTON_WPARAM(ev.wparam) == XBUTTON1 ? 3u : 4u,
                       message != WM_XBUTTONUP});
    default: return {};
    }
}
namespace {
struct Registration {
    EditorInput* input;
    CommandSink sink;
    void* user;
};
Registration registration{};
std::atomic_flag claimed = ATOMIC_FLAG_INIT;
std::atomic<bool> ready{false};

int32_t host_callback(const XiaohuInput* ev) noexcept {
    if (!ready.load(std::memory_order_acquire) || !ev) return 0;
    int32_t consumed = 0;
    safety::guard([&] {
        const auto route = registration.input->handle_host(*ev);
        if (route.command != Command::none)
            registration.sink(registration.user, route.command);
        // 2: taken, and the Windows pointer may be let go. Hosts that know only
        // zero and nonzero read it as 1.
        consumed = !route.consume ? 0 : registration.input->window_open() ? 2 : 1;
    });
    return consumed;
}
}

bool register_host_input(const XiaohuModApi& api, EditorInput& input, CommandSink sink, void* user) {
    if (api.version != XIAOHU_MOD_API_VERSION ||
        api.size < offsetof(XiaohuModApi, on_input) + sizeof(api.on_input) ||
        !api.on_input || !sink || claimed.test_and_set()) return false;
    registration = {&input, sink, user};
    ready.store(true, std::memory_order_release);
    if (api.on_input(host_callback)) return true;
    ready.store(false, std::memory_order_release);
    claimed.clear();
    return false;
}
}
