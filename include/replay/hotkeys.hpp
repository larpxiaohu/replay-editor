// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "editor_input.hpp"
#include "replay_editor/editor_ui.hpp"

namespace replay::input {

// Own for the lifetime of the host registration. Only the window thread
// produces shortcuts. The service/controller thread drains them in order.
class Hotkeys {
public:
    EditorInput input;
    bool attach(const XiaohuModApi& host) {
        return register_host_input(host, input, enqueue, this);
    }

    // Returns the number dropped due to a full queue since the last drain.
    unsigned dispatch(const replay_editor::ui::Snapshot&, replay_editor::ui::Services&);

private:
    static void enqueue(void*, Command) noexcept;
    std::array<Command, 256> pending_{};
    std::atomic<unsigned> read_{0}, written_{0}, dropped_{0};
};
}
