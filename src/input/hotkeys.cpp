// SPDX-License-Identifier: GPL-3.0-only
#include "replay/hotkeys.hpp"
#include <algorithm>

namespace replay::input {
namespace ui = replay_editor::ui;

static bool path_of_shot(const ui::Snapshot& s) {
    return s.activeClip && !s.activeProject && !s.activeSegment && !s.clipHasSceneTrack && !s.markers.empty() &&
        std::all_of(s.markers.begin(), s.markers.end(),
                    [](const ui::Marker& m) { return m.camera == ui::Camera::free; });
}

void Hotkeys::enqueue(void* user, Command command) noexcept {
    auto& self = *static_cast<Hotkeys*>(user);
    const unsigned end = self.written_.load(std::memory_order_relaxed);
    if (end - self.read_.load(std::memory_order_acquire) == self.pending_.size()) {
        self.dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    self.pending_[end % self.pending_.size()] = command;
    self.written_.store(end + 1, std::memory_order_release);
}

unsigned Hotkeys::dispatch(const ui::Snapshot& s, ui::Services& services) {
    using A = ui::Action;
    switch (input.take_pad_command()) {
    case Command::toggle_editor: { ui::Command c{}; c.action = A::toggleEditor; services.submit(c); break; }
    case Command::toggle_recording: { ui::Command c{}; c.action = A::toggleRecording; services.submit(c); break; }
    default: break;
    }
    const unsigned end = written_.load(std::memory_order_acquire);
    for (unsigned n = read_.load(std::memory_order_relaxed); n != end; ++n) {
        const Command key = pending_[n % pending_.size()];
        read_.store(n + 1, std::memory_order_release);
        ui::Command event{};
        switch (key) {
        case Command::none: continue;
        case Command::toggle_recording: event.action = A::toggleRecording; break;
        case Command::save_buffer: event.action = A::saveBuffer; break;
        case Command::toggle_freecam: event.action = A::toggleFreecam; break;
        case Command::export_project:
            // The shot on the screen counts, not a clip opened earlier, unless
            // that clip is only pictures and its free-camera keys are the path.
            if (s.frozen.active && (s.frozen.markerCount >= 2 || !path_of_shot(s))) {
                if (s.frozen.markerCount < 2) continue;
                event.action = A::frozenExportDolly;
            } else if (s.activeProject) {
                event.action = A::exportProject;
                event.project = s.activeProject;
            } else if (s.activeClip) {
                event.action = A::exportClip;
                event.clip = s.activeClip;
            } else continue;
            break;
        case Command::toggle_editor: event.action = A::toggleEditor; break;
        case Command::toggle_help: event.action = A::toggleHelp; break;
        case Command::hide_ui: event.action = A::hideUi; break;
        case Command::stop: event.action = A::stop; break;
        case Command::play_pause: event.action = A::togglePlayback; event.clip = s.activeClip; break;
        case Command::frame_back: case Command::frame_forward:
            event.action = A::stepFrame;
            event.clip = s.activeClip;
            event.value = key == Command::frame_forward ? 1 : -1;
            break;
        case Command::speed_down: case Command::speed_up:
            event.action = A::stepSpeed;
            event.clip = s.activeClip;
            event.value = key == Command::speed_up ? 1 : -1;
            break;
        case Command::save_still:
            if ((s.frozen.active && s.frozen.canSaveStill) || s.director.rehearsing) {
                event.action = A::captureStill;
            } else if (s.activeClip || s.activeProject) {
                event.action = A::saveStill;
                event.clip = s.activeClip;
                event.project = s.activeProject;
                event.segment = s.activeSegment;
            } else continue;
            break;
        }
        services.submit(event);
    }
    return dropped_.exchange(0);
}
}
