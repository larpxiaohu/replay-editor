// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace replay::input {

enum class Command {
    none, toggle_editor, toggle_help, toggle_recording, save_buffer, toggle_freecam,
    export_project, play_pause, frame_back, frame_forward, speed_down, speed_up,
    hide_ui, stop, save_still
};

// The caller enqueues the command or forwards the original event to the UI and
// returns consume to the host synchronously. Dispatch commands once on press.
struct Route {
    bool consume{};
    bool forward_to_ui{};
    Command command{};
};

struct Context {
    bool editor_open{};
    bool editing_text{};
};

enum Modifier : unsigned { no_mod = 0, shift = 1, ctrl = 2, alt = 4, super = 8 };

struct Binding {
    Command command;
    unsigned vk;
    unsigned modifiers;
    bool editor_only;
    bool allow_in_text;
};

using Bindings = std::array<Binding, 14>;
inline constexpr Bindings default_bindings{{
    {Command::toggle_editor,    0x71, no_mod, false, true}, // F2
    {Command::toggle_help,      0x70, no_mod, true, true},  // F1
    {Command::toggle_recording, 0x73, no_mod, false, true}, // F4
    {Command::save_buffer,      0x73, shift, false, true},
    {Command::toggle_freecam,   0x71, ctrl, false, true},   // Ctrl+F2: F1, F3 and F5 to F11 are the host's own
    {Command::export_project,    'E', ctrl | shift, true, false}, // Ctrl + E is slowly upwards while flying
    {Command::play_pause,        'K', no_mod, true, false},
    {Command::frame_back,       0xbc, no_mod, true, false},
    {Command::frame_forward,    0xbe, no_mod, true, false},
    {Command::speed_down,       0xdb, no_mod, true, false},
    {Command::speed_up,         0xdd, no_mod, true, false},
    {Command::hide_ui,           'H', no_mod, true, false},
    {Command::stop,             0x76, no_mod, true, true},   // F7
    {Command::save_still,        'P', no_mod, true, false},
}};

class Router {
public:
    // Events must be serialized in arrival order. Reset on loss of focus or
    // host disconnect, together with the game and UI pressed-key state.
    void reset() {
        keys_.fill(Owner::up);
        buttons_.fill(Owner::up);
    }

    unsigned modifiers() const {
        unsigned flags = no_mod;
        if (pressed(0x10) || pressed(0xa0) || pressed(0xa1)) flags |= shift;
        if (pressed(0x11) || pressed(0xa2) || pressed(0xa3)) flags |= ctrl;
        if (pressed(0x12) || pressed(0xa4) || pressed(0xa5)) flags |= alt;
        if (pressed(0x5b) || pressed(0x5c)) flags |= super;
        return flags;
    }

    // First matching binding wins. A zero virtual key disables that binding.
    void set_bindings(const Bindings& bindings) {
        // Saving settings runs beside the window thread. The same actions in the
        // same order need only the chords, which are read atomically.
        bool same = true;
        for (std::size_t i = 0; i < bindings_.size(); ++i)
            same = same && bindings_[i].command == bindings[i].command &&
                   bindings_[i].editor_only == bindings[i].editor_only &&
                   bindings_[i].allow_in_text == bindings[i].allow_in_text;
        if (!same) bindings_ = bindings;
        for (std::size_t i = 0; i < bindings_.size(); ++i)
            overrides_[i].store(1 + bindings[i].vk + (bindings[i].modifiers << 8));
    }

    // One settings writer. The window thread reads each overridden chord
    // atomically and retains the owner of any key already held.
    bool rebind(Command command, unsigned vk, unsigned flags) {
        if (command == Command::none || vk > 255 || flags > 15 || (!vk && flags)) return false;
        std::size_t index = bindings_.size();
        for (std::size_t i = 0; i < bindings_.size(); ++i) {
            if (bindings_[i].command == command) index = i;
            else if (vk && matches(i, vk, flags)) return false;
        }
        if (index == bindings_.size()) return false;
        overrides_[index].store(1 + vk + (flags << 8));
        return true;
    }

    Route key(unsigned vk, bool down, Context context) {
        if (vk >= keys_.size()) return {context.editor_open, context.editor_open};
        auto& key = keys_[vk];
        if (!down) return release(key, context);
        if (key == Owner::game && context.editor_open) return {true, false};
        if (key != Owner::up) return held(key);
        // Closing the game and the borderless switch stay Windows' and the host's.
        if ((modifiers() & alt) && (vk == 0x73 || vk == 0x0d)) {
            key = Owner::game;
            return {};
        }
        const Command action = shortcut(vk, context);
        if (action != Command::none) {
            key = Owner::shortcut;
            return {true, false, action};
        }
        return press(key, context);
    }

    Route mouse_button(unsigned button, bool down, Context context) {
        if (button >= buttons_.size()) return {context.editor_open, context.editor_open};
        auto& owner = buttons_[button];
        if (!down) return release(owner, context);
        return owner == Owner::up ? press(owner, context) : held(owner);
    }

    // Motion, wheel, text and other stateless input keep their original payload.
    static Route other(Context context) { return {context.editor_open, context.editor_open}; }

private:
    enum class Owner : std::uint8_t { up, game, ui, shortcut };
    Bindings bindings_ = default_bindings;
    std::array<std::atomic<unsigned>, default_bindings.size()> overrides_{};
    bool matches(std::size_t i, unsigned vk, unsigned flags) const {
        const auto chord = overrides_[i].load();
        return chord ? chord == 1 + vk + (flags << 8)
                     : bindings_[i].vk == vk && bindings_[i].modifiers == flags;
    }
    std::array<Owner, 256> keys_{};
    std::array<Owner, 8> buttons_{};

    static Route held(Owner owner) {
        return {owner != Owner::game, owner == Owner::ui};
    }
    static Route press(Owner& owner, Context context) {
        owner = context.editor_open ? Owner::ui : Owner::game;
        return held(owner);
    }
    static Route release(Owner& owner, Context context) {
        // If the game saw a press before F2, let it see the release as well.
        Route result = owner == Owner::up ? other(context) : held(owner);
        owner = Owner::up;
        return result;
    }
    bool pressed(unsigned vk) const { return keys_[vk] != Owner::up; }
    Command shortcut(unsigned vk, Context context) const {
        if (!vk) return Command::none;
        const unsigned flags = modifiers();
        for (std::size_t i = 0; i < bindings_.size(); ++i) {
            const auto& binding = bindings_[i];
            if (matches(i, vk, flags) &&
                (!binding.editor_only || context.editor_open) &&
                (!context.editing_text || binding.allow_in_text)) {
                return binding.command;
            }
        }
        // Shift is held while running. A function key pressed meanwhile means
        // the plain key, unless Shift with it has a meaning of its own.
        if (flags == shift && vk >= 0x70 && vk <= 0x87) {
            for (std::size_t i = 0; i < bindings_.size(); ++i)
                if (matches(i, vk, no_mod) && !bindings_[i].editor_only) return bindings_[i].command;
        }
        return Command::none;
    }
};
} // namespace replay::input
