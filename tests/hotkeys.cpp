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
    key(VK_CONTROL, true);
    check(key(VK_F2, true));
    check(key(VK_F2, true)); // repeat
    key(VK_CONTROL, false);
    check(!hotkeys.input.rebind(Command::toggle_freecam, VK_F4, 0));
    check(hotkeys.input.rebind(Command::toggle_freecam, VK_F9, 0));
    check(key(VK_F2, false)); // a held shortcut still owns its release
    key(VK_CONTROL, true); check(!key(VK_F2, true)); check(!key(VK_F2, false)); key(VK_CONTROL, false);
    press(VK_F9);
    check(services.seen.empty());
    check(hotkeys.dispatch(snapshot, services) == 0);
    using A = ui::Action;
    check(services.seen.size() == 4 && services.seen[0].action == A::toggleRecording &&
        services.seen[1].action == A::saveBuffer && services.seen[2].action == A::toggleFreecam &&
        services.seen[3].action == A::toggleFreecam);
    hotkeys.input.set_context({true, false});
    key(VK_CONTROL, true); key(VK_SHIFT, true);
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
    // In a Frozen Shot the key means that shot, never the clip opened before.
    const auto shots = services.seen.size();
    snapshot.frozen.active = true;
    snapshot.frozen.markerCount = 1;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == shots);
    // A clip of pictures whose free-camera keys are the path of that shot is meant.
    snapshot.activeProject = 0;
    snapshot.markers.resize(2);
    for (auto& marker : snapshot.markers) marker.camera = replay_editor::ui::Camera::free;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == shots + 1 && services.seen.back().action == A::exportClip);
    services.seen.pop_back();
    snapshot.clipHasSceneTrack = true;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == shots);
    snapshot.frozen.markerCount = 2;
    press('E');
    hotkeys.dispatch(snapshot, services);
    check(services.seen.back().action == A::frozenExportDolly);
    services.seen.pop_back();
    snapshot.frozen = {};
    key(VK_SHIFT, false); key(VK_CONTROL, false);
    for (unsigned i = 0; i < 260; ++i) press(VK_F9);
    check(hotkeys.dispatch(snapshot, services) == 4 && services.seen.size() == 262);
    press(VK_F9);
    check(hotkeys.dispatch(snapshot, services) == 0 && services.seen.size() == 263);

    // View + Y and View + X on the pad, once for each press, whatever else is polled.
    hotkeys.input.set_context({false, false});
    XiaohuPad pad{}, resting{};
    const auto poll = [&](unsigned buttons) {
        pad.buttons = buttons;
        XiaohuInput held{2, 0, 0, 0, 0, &pad}, other{2, 0, 0, 0, 0, &resting};
        const bool taken = callback(&held) != 0;
        callback(&other);
        return taken;
    };
    check(!hotkeys.input.pad_in_use());
    check(!poll(0x20) && !poll(0x2)); // neither button alone belongs to us
    check(hotkeys.input.pad_in_use());
    const auto before = services.seen.size();
    for (int i = 0; i < 5; ++i) check(poll(0x22));
    check(poll(0x2)); // still the rest of the chord
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == before + 1 && services.seen.back().action == A::toggleEditor);
    Sleep(450);
    check(!poll(0));
    check(poll(0x12));
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == before + 2 && services.seen.back().action == A::toggleRecording);
    Sleep(450);
    check(!poll(0) && !poll(0x23) && !poll(0xc22)); // View + Menu, LB + RB + View: the host's menu
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == before + 2);
    press(VK_F9);
    check(!hotkeys.input.pad_in_use());
    hotkeys.dispatch(snapshot, services);

    // A key for the settings page acts on nothing.
    hotkeys.input.set_context({true, false});
    const auto quiet = services.seen.size();
    hotkeys.input.begin_key_capture();
    check(hotkeys.input.take_captured_key() == 0);
    key(VK_CONTROL, true);
    check(hotkeys.input.capturing_key());
    check(key(VK_F2, true) && key(VK_F2, false));
    key(VK_CONTROL, false);
    check(!hotkeys.input.capturing_key());
    check(hotkeys.input.take_captured_key() == (0x10000u | 2u << 8 | VK_F2) && !hotkeys.input.take_captured_key());
    hotkeys.dispatch(snapshot, services);
    check(services.seen.size() == quiet);
}
