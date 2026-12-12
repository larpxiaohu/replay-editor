// SPDX-License-Identifier: GPL-3.0-only
#include "replay/editor_input.hpp"
#include "imgui.h"


namespace replay::input {
namespace {
ImGuiKey ui_key(unsigned vk) {
    if (vk >= 'A' && vk <= 'Z') return ImGuiKey(ImGuiKey_A + vk - 'A');
    if (vk >= '0' && vk <= '9') return ImGuiKey(ImGuiKey_0 + vk - '0');
    if (vk >= 0x70 && vk <= 0x87) return ImGuiKey(ImGuiKey_F1 + vk - 0x70);
    if (vk >= 0x60 && vk <= 0x69) return ImGuiKey(ImGuiKey_Keypad0 + vk - 0x60);
    switch (vk) {
    case 0x08: return ImGuiKey_Backspace;
    case 0x09: return ImGuiKey_Tab;
    case 0x0d: return ImGuiKey_Enter;
    case 0x1b: return ImGuiKey_Escape;
    case 0x20: return ImGuiKey_Space;
    case 0x21: return ImGuiKey_PageUp;
    case 0x22: return ImGuiKey_PageDown;
    case 0x23: return ImGuiKey_End;
    case 0x24: return ImGuiKey_Home;
    case 0x25: return ImGuiKey_LeftArrow;
    case 0x26: return ImGuiKey_UpArrow;
    case 0x27: return ImGuiKey_RightArrow;
    case 0x28: return ImGuiKey_DownArrow;
    case 0x2d: return ImGuiKey_Insert;
    case 0x2e: return ImGuiKey_Delete;
    case 0x10: case 0xa0: return ImGuiKey_LeftShift;
    case 0x11: case 0xa2: return ImGuiKey_LeftCtrl;
    case 0x12: case 0xa4: return ImGuiKey_LeftAlt;
    case 0xa1: return ImGuiKey_RightShift;
    case 0xa3: return ImGuiKey_RightCtrl;
    case 0xa5: return ImGuiKey_RightAlt;
    case 0x5b: return ImGuiKey_LeftSuper;
    case 0x5c: return ImGuiKey_RightSuper;
    case 0xba: return ImGuiKey_Semicolon;
    case 0xbb: return ImGuiKey_Equal;
    case 0xbc: return ImGuiKey_Comma;
    case 0xbd: return ImGuiKey_Minus;
    case 0xbe: return ImGuiKey_Period;
    case 0xbf: return ImGuiKey_Slash;
    case 0xc0: return ImGuiKey_GraveAccent;
    case 0xdb: return ImGuiKey_LeftBracket;
    case 0xdc: return ImGuiKey_Backslash;
    case 0xdd: return ImGuiKey_RightBracket;
    case 0xde: return ImGuiKey_Apostrophe;
    default: return ImGuiKey_None;
    }
}
}

void EditorInput::set_context(Context context) {
    gamepad_.open(context.editor_open);
    capture_.store(unsigned(context.editor_open) | (unsigned(context.editing_text) << 1));
}

Context EditorInput::context() const {
    const auto value = capture_.load();
    return {bool(value & 1) || flightGeneration_.load() != 0, bool(value & 2)};
}

void EditorInput::set_bindings(const Bindings& bindings) {
    router_.set_bindings(bindings);
}

std::array<bool,256> EditorInput::flight_keys(uint64_t generation) const {
    std::array<bool,256> keys{};
    if (context().editing_text || !focused()) return keys;
    for (size_t i=0; i<keys.size(); ++i) keys[i]=generation && flightKeys_[i].load()==generation;
    return keys;
}

Route EditorInput::handle(Event event) {
    Route route;
    switch (event.kind) {
    case Kind::key: route = router_.key(event.code, event.down, context()); break;
    case Kind::button: route = router_.mouse_button(event.code, event.down, context()); break;
    case Kind::focus:
        gamepad_.focus(event.down);
        focused_.store(event.down);
        if (!event.down) {
            router_.reset();
            ++focusLosses_;
        }
        route = {false, true};
        break;
    default: route = Router::other(context()); break;
    }
    if (event.kind == Kind::key && event.code < flightKeys_.size()) {
        flightKeys_[event.code].store(event.down && route.command==Command::none ? flightGeneration_.load() : 0);
    }
    if (!(capture_.load() & 1) && flightGeneration_.load()) route.forward_to_ui = false;
    if (route.forward_to_ui) {
        const unsigned head = head_.load(std::memory_order_relaxed);
        if (!overflow_.load(std::memory_order_acquire)) {
            if (head - tail_.load(std::memory_order_acquire) == capacity) {
                overflow_.store(true, std::memory_order_release);
            } else {
                events_[head % capacity] = {event, router_.modifiers()};
                head_.store(head + 1, std::memory_order_release);
            }
        }
    }
    return route;
}

void EditorInput::drain(void* self, ImGuiIO& io) {
    auto& input = *static_cast<EditorInput*>(self);
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const unsigned end = input.head_.load(std::memory_order_acquire);
    if (input.overflow_.load(std::memory_order_acquire)) {
        input.tail_.store(input.head_.load(std::memory_order_acquire), std::memory_order_release);
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
        input.overflow_.store(false, std::memory_order_release);
        return;
    }
    for (unsigned n = input.tail_.load(std::memory_order_relaxed); n != end; ++n) {
        const Pending& item = input.events_[n % capacity];
        const auto& event = item.event;
        io.AddKeyEvent(ImGuiMod_Shift, (item.modifiers & shift) != 0);
        io.AddKeyEvent(ImGuiMod_Ctrl, (item.modifiers & ctrl) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (item.modifiers & alt) != 0);
        io.AddKeyEvent(ImGuiMod_Super, (item.modifiers & super) != 0);
        switch (event.kind) {
        case Kind::key:
            if (auto key = ui_key(event.code); key != ImGuiKey_None)
                io.AddKeyEvent(key, event.down);
            break;
        case Kind::position: io.AddMousePosEvent(event.x, event.y); break;
        case Kind::button:
            if (event.code < ImGuiMouseButton_COUNT) io.AddMouseButtonEvent(event.code, event.down);
            break;
        case Kind::wheel: io.AddMouseWheelEvent(event.x, event.y); break;
        case Kind::character: io.AddInputCharacter(event.code); break;
        case Kind::utf16: io.AddInputCharacterUTF16(static_cast<ImWchar16>(event.code)); break;
        case Kind::focus: io.AddFocusEvent(event.down); break;
        }
    }
    input.gamepad_.drain(io);
    input.tail_.store(end, std::memory_order_release);
}
}
