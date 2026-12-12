// SPDX-License-Identifier: GPL-3.0-only
#include "replay/fault_guard.hpp"
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include <windows.h>
#include <windowsx.h>
#include <cfloat>

namespace replay::input {

Route EditorInput::handle_host(const XiaohuInput& ev) {
    if (ev.kind == 2) {
        gamepad_.sample(ev.pad);
        return {context().editor_open, false};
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
    case WM_INPUT: return {context().editor_open, false};
    case WM_SETFOCUS: case WM_KILLFOCUS:
        return handle({Kind::focus, 0, message == WM_SETFOCUS});
    case WM_CHAR: case WM_SYSCHAR:
        return handle({Kind::utf16, static_cast<unsigned>(ev.wparam)});
    case WM_UNICHAR:
        if (ev.wparam == UNICODE_NOCHAR) return {context().editor_open, false};
        return handle({Kind::character, static_cast<unsigned>(ev.wparam)});
    case WM_MOUSEMOVE:
        return handle({Kind::position, 0, false, float(GET_X_LPARAM(ev.lparam)),
                                                 float(GET_Y_LPARAM(ev.lparam))});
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
        consumed = route.consume ? 1 : 0;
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
