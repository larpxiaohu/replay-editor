// SPDX-License-Identifier: GPL-3.0-only
#include "replay/hotkeys.hpp"
#include "xiaohu_mod_api.h"
#include <windows.h>
#include <cstdlib>
#include <vector>

using namespace replay::input;
namespace ui = replay_editor::ui;
namespace {
void check(bool condition) { if (!condition) std::abort(); }
XiaohuInputCallback callback;
int32_t subscribe(XiaohuInputCallback fn) { callback = fn; return 1; }
bool key(unsigned vk, bool down) {
    XiaohuInput event{1, unsigned(down ? WM_KEYDOWN : WM_KEYUP), 0, vk, 0, nullptr};
    return callback(&event) != 0;
}
void press(unsigned vk) { check(key(vk, true)); check(key(vk, false)); }
struct Services : ui::Services {
    std::vector<ui::Command> seen;
    void submit(const ui::Command& event) override { seen.push_back(event); }
};
}
int main() {
    static Hotkeys hotkeys;
    XiaohuModApi api{};
    api.size = sizeof(api);
    api.version = XIAOHU_MOD_API_VERSION;
    api.on_input = subscribe;
    check(hotkeys.attach(api));
    Services services;
    ui::Snapshot snapshot;
    press(VK_F4);
    key(VK_SHIFT, true);
    press(VK_F4);
    key(VK_SHIFT, false);
    check(key(VK_F11, true));
    check(key(VK_F11, true)); // repeat
    check(!hotkeys.input.rebind(Command::toggle_freecam, VK_F4, 0));
    check(hotkeys.input.rebind(Command::toggle_freecam, VK_F9, 0));
    check(key(VK_F11, false)); // a held shortcut still owns its release
    check(!key(VK_F11, true)); check(!key(VK_F11, false));
    press(VK_F9);
    check(services.seen.empty());
    check(hotkeys.dispatch(snapshot, services) == 0);
    using A = ui::Action;
    check(services.seen.size() == 4 && services.seen[0].action == A::toggleRecording &&
        services.seen[1].action == A::saveBuffer && services.seen[2].action == A::toggleFreecam &&
        services.seen[3].action == A::toggleFreecam);
    hotkeys.input.set_context({true, false});
    key(VK_CONTROL, true);
    press('E');
    check(hotkeys.dispatch(snapshot, services) == 0 && services.seen.size() == 4);
    snapshot.activeClip = 7;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.back().action == A::exportClip && services.seen.back().clip == 7);
    snapshot.activeProject = 9;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.back().action == A::exportProject && services.seen.back().project == 9);
    key(VK_CONTROL, false);
    for (unsigned i = 0; i < 260; ++i) press(VK_F9);
    check(hotkeys.dispatch(snapshot, services) == 4 && services.seen.size() == 262);
    press(VK_F9);
    check(hotkeys.dispatch(snapshot, services) == 0 && services.seen.size() == 263);
}
