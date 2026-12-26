// SPDX-License-Identifier: GPL-3.0-only
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include "imgui_internal.h"
#include <windows.h>
#include <cassert>

using namespace replay::input;
namespace {
XiaohuInputCallback callback;
int32_t subscribe(XiaohuInputCallback fn) { callback = fn; return 1; }
void command(void* dst, Command action) noexcept { *static_cast<Command*>(dst) = action; }
int32_t send(UINT msg, WPARAM w = 0, LPARAM l = 0) {
    XiaohuInput ev{1, msg, 0, w, l, nullptr};
    return callback(&ev);
}
}

int main() {
    static EditorInput input;
    Command last{};
    XiaohuModApi host{};
    assert(!register_host_input(host, input, command, &last));
    host.size = sizeof(host);
    host.version = XIAOHU_MOD_API_VERSION;
    host.on_input = subscribe;
    assert(register_host_input(host, input, command, &last));
    assert(send(WM_KEYDOWN, VK_F2) && last == Command::toggle_editor);
    input.set_context({true, false});
    assert(send(WM_KEYUP, VK_F2));
    assert(send(WM_LBUTTONDOWN));
    assert(send(WM_MOUSEMOVE, 0, MAKELPARAM(-20, 50)));
    assert(send(WM_CHAR, 0xd83d) && send(WM_CHAR, 0xde00));
    auto* ctx = ImGui::CreateContext();
    EditorInput::drain(&input, ImGui::GetIO());
    bool mouse = false, button = false, unicode = false;
    for (const auto& ev : ctx->InputEventsQueue) {
        if (ev.Type == ImGuiInputEventType_MousePos)
            mouse |= ev.MousePos.PosX == -20 && ev.MousePos.PosY == 50;
        if (ev.Type == ImGuiInputEventType_MouseButton)
            button |= ev.MouseButton.Button == 0 && ev.MouseButton.Down;
        if (ev.Type == ImGuiInputEventType_Text) unicode = ev.Text.Char != 0;
    }
    assert(mouse && button && unicode);
    // The answer tells the host that a window is open, not only that it was taken.
    assert(send(WM_CHAR, 'a') == 2);
    OwnPointer pointer;
    pointer.move(5, 5, 0, 0);
    assert(pointer.x < 0); // no picture yet
    pointer.move(10, -20, 3440, 1440);
    assert(pointer.x == 1730 && pointer.y == 700); // from the middle
    pointer.move(9000, -9000, 3440, 1440);
    assert(pointer.x == 3439 && pointer.y == 0);
    pointer.move(-1, 0, 1280, 720); // the picture became smaller
    assert(pointer.x == 639 && pointer.y == 360);
    XiaohuInput pad{2, 0, 0, 0, 0, nullptr};
    assert(callback(&pad));
    input.set_context({false, false});
    assert(!callback(&pad) && send(WM_LBUTTONUP));
    assert(!send(WM_KILLFOCUS));
    ImGui::DestroyContext(ctx);
}
