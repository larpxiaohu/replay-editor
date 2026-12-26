// SPDX-License-Identifier: GPL-3.0-only
#include "replay/input.hpp"
#include <cassert>

using namespace replay::input;

int main() {
    Router router;
    Context game{}, ui{true, false}, typing{true, true};
    auto f4 = router.key(0x73, true, game);
    assert(f4.consume && f4.command == Command::toggle_recording);
    assert(router.key(0x73, true, game).command == Command::none);
    assert(router.key(0x73, false, game).consume);
    assert(!router.key(0xa1, true, game).consume);
    assert(router.key(0x73, true, game).command == Command::save_buffer);
    router.key(0x73, false, game);
    assert(!router.key(0xa1, false, ui).consume);
    assert(router.key(0x71, true, game).command == Command::toggle_editor);
    assert(router.key(0x71, false, ui).consume);
    assert(!router.key(0x7a, true, game).consume); // F11 is the host's
    router.key(0x7a, false, game);
    assert(router.key(0xa2, true, ui).forward_to_ui);
    assert(router.key(0x71, true, ui).command == Command::toggle_freecam);
    router.key(0x71, false, ui);
    assert(router.key('E', true, ui).command == Command::none); // slowly upwards while flying
    router.key('E', false, ui);
    router.key(0xa0, true, ui);
    assert(router.key('E', true, ui).command == Command::export_project);
    router.key('E', false, ui);
    router.key(0xa0, false, ui);
    assert(router.key('E', true, typing).forward_to_ui);
    router.reset();
    assert(router.key(0x12, true, game).command == Command::none);
    assert(!router.key(0x73, true, game).consume); // Alt+F4 belongs to host
    router.reset();
    // With the editor open, too, Alt+F4 closes the game and Alt+Enter is the host's.
    router.key(0xa4, true, ui);
    assert(!router.key(0x73, true, ui).consume && !router.key(0x73, false, ui).consume);
    assert(!router.key(0x0d, true, ui).consume && !router.key(0x0d, false, ui).consume);
    router.reset();
    // Running, Shift is down. F2 still opens the editor; Shift+F4 keeps its own meaning.
    router.key(0xa0, true, game);
    assert(router.key(0x71, true, game).command == Command::toggle_editor);
    router.key(0x71, false, game);
    assert(router.key(0x73, true, game).command == Command::save_buffer);
    router.reset();
    assert(router.key('K', true, typing).forward_to_ui);
    assert(router.key('K', false, game).forward_to_ui);
    assert(router.key('K', true, ui).command == Command::play_pause);
    assert(!router.mouse_button(0, true, game).consume);
    assert(!router.mouse_button(0, false, ui).consume);
    assert(router.mouse_button(1, true, ui).forward_to_ui);
    assert(router.mouse_button(1, false, game).consume);
    assert(Router::other(ui).forward_to_ui);
    assert(!Router::other(game).consume);
}
