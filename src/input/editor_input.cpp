// SPDX-License-Identifier: GPL-3.0-only
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include "imgui.h"
#include <cfloat>
#include <cmath>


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
    if (!context.editor_open) drawPointer_.store(false);
    capture_.store(unsigned(context.editor_open) | (unsigned(context.editing_text) << 1));
}

void EditorInput::capture_flight(uint64_t generation) {
    flightGeneration_.store(generation);
    flightMouseXMilli_.store(0);
    flightMouseYMilli_.store(0);
    flightWheelMilli_.store(0);
    if (!generation) {
        flightAllowUiMouse_.store(false);
        flightSuppressMouseLook_.store(false);
        clear_flight_pad();
    }
}

void EditorInput::set_flight_ui_capture(bool allowMouseForward, bool suppressMouseLook) {
    flightAllowUiMouse_.store(allowMouseForward);
    flightSuppressMouseLook_.store(suppressMouseLook);
}

Context EditorInput::context() const {
    const auto value = capture_.load();
    return {bool(value & 1) || flightGeneration_.load() != 0, bool(value & 2)};
}

bool EditorInput::flight_look_active() const {
    const auto value = capture_.load();
    return flightGeneration_.load() != 0 && focused() && !(value & 1) && !(value & 2) &&
           !flightSuppressMouseLook_.load();
}

void EditorInput::accumulate_flight_mouse(float dx, float dy, bool rawInput) {
    if (!flight_look_active() || !std::isfinite(dx) || !std::isfinite(dy)) return;
    if (rawInput) {
        lastRawMouseTick_.store(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    flightMouseXMilli_.fetch_add(static_cast<int64_t>(std::llround(double(dx) * 1000.0)));
    flightMouseYMilli_.fetch_add(static_cast<int64_t>(std::llround(double(dy) * 1000.0)));
}

void EditorInput::clear_flight_pad() noexcept {
    while (flightPadBusy_.test_and_set(std::memory_order_acquire)) {}
    flightPadRev_.fetch_add(1, std::memory_order_acq_rel);
    flightPad_ = {};
    flightPadGen_ = 0;
    flightPadRev_.fetch_add(1, std::memory_order_release);
    flightPadBusy_.clear(std::memory_order_release);
}

void EditorInput::sample_flight_pad(const XiaohuPad* pad) noexcept {
    const uint64_t gen = flightGeneration_.load();
    // Read the host's memory before taking the flag: a fault here must not keep it.
    XiaohuPad sample{};
    if (pad) sample = *pad;
    if (!gen || flightPadBusy_.test_and_set(std::memory_order_acquire)) return;
    flightPadRev_.fetch_add(1, std::memory_order_acq_rel);
    if (pad && focused()) {
        flightPad_.leftX = sample.left_x;
        flightPad_.leftY = sample.left_y;
        flightPad_.rightX = sample.right_x;
        flightPad_.rightY = sample.right_y;
        flightPad_.leftTrigger = sample.left_trigger;
        flightPad_.rightTrigger = sample.right_trigger;
        flightPad_.buttons = sample.buttons;
        flightPad_.active = true;
        flightPadGen_ = gen;
        flightPadTime_ = std::chrono::steady_clock::now();
    } else {
        flightPad_ = {};
        flightPadGen_ = 0;
    }
    flightPadRev_.fetch_add(1, std::memory_order_release);
    flightPadBusy_.clear(std::memory_order_release);
}

bool EditorInput::pad_chord(const XiaohuPad* pad) noexcept {
    constexpr uint32_t menu = 0x1, view = 0x2, x = 0x10, y = 0x20, bumpers = 0xc00;
    if (!pad) return false;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    // The host may poll several pads in turn. A pad at rest between two
    // readings of the held one must not start the chord again.
    const bool recent = padChordHeld_.load() &&
        std::chrono::steady_clock::duration(now - padChordTick_.load()) < std::chrono::milliseconds(400);
    const uint32_t both = pad->buttons & (x | y);
    // View with Menu or with both bumpers opens the host's own menu.
    const bool chord = (pad->buttons & view) && (both == x || both == y) &&
        !(pad->buttons & (menu | bumpers));
    if (chord) {
        padChordTick_.store(now);
        if (!recent && focused()) {
            padChordHeld_.store(both);
            padCommand_.store(static_cast<unsigned>(both == y ? Command::toggle_editor
                                                              : Command::toggle_recording));
        }
        return padChordHeld_.load() != 0;
    }
    if (!recent) { padChordHeld_.store(0); return false; }
    // Until its buttons are up nobody sees the rest of the chord.
    return (pad->buttons & (view | x | y)) != 0;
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

FlightPad EditorInput::flight_pad(uint64_t generation) const {
    const auto value = capture_.load();
    if (!generation || !focused() || (value & 1) || (value & 2)) return {};
    constexpr auto stale = std::chrono::milliseconds(500);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const unsigned rev1 = flightPadRev_.load(std::memory_order_acquire);
        if (rev1 & 1u) continue;
        const FlightPad copy = flightPad_;
        const uint64_t padGen = flightPadGen_;
        const auto timestamp = flightPadTime_;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (flightPadRev_.load(std::memory_order_acquire) != rev1) continue;
        if (!copy.active || padGen != generation) return {};
        if (std::chrono::steady_clock::now() - timestamp > stale) return {};
        return copy;
    }
    return {};
}

FlightState EditorInput::take_flight_input(uint64_t generation) {
    FlightState state;
    const int64_t dxMilli = flightMouseXMilli_.exchange(0);
    const int64_t dyMilli = flightMouseYMilli_.exchange(0);
    const int64_t wheelMilli = flightWheelMilli_.exchange(0);
    if (!generation || generation != flightGeneration_.load() || !focused() || context().editing_text)
        return state;
    state.keys = flight_keys(generation);
    if (flight_look_active()) {
        state.mouseDeltaX = float(dxMilli) * 0.001f;
        state.mouseDeltaY = float(dyMilli) * 0.001f;
        state.wheelDelta = float(wheelMilli) * 0.001f;
    }
    state.pad = flight_pad(generation);
    return state;
}

Route EditorInput::handle(Event event) {
    Route route;
    if ((event.kind == Kind::key || event.kind == Kind::button) && event.down)
        padInUse_.store(false, std::memory_order_relaxed);
    if (event.kind == Kind::key && event.down && keyCapture_.load()) {
        const unsigned vk = event.code;
        const bool modifier = (vk >= 0x10 && vk <= 0x12) || (vk >= 0xa0 && vk <= 0xa5) || vk == 0x5b || vk == 0x5c;
        if (!modifier && vk && vk < 256) {
            capturedKey_.store(0x10000u | (router_.modifiers() << 8) | vk);
            keyCapture_.store(false);
            return {true, false};
        }
    }
    switch (event.kind) {
    case Kind::key: route = router_.key(event.code, event.down, context()); break;
    case Kind::button: route = router_.mouse_button(event.code, event.down, context()); break;
    case Kind::position: {
        const uint64_t gen = flightGeneration_.load();
        if (!std::isfinite(event.x) || !std::isfinite(event.y) || event.x <= -FLT_MAX * 0.5f || event.y <= -FLT_MAX * 0.5f) {
            flightMousePosValid_ = false;
        } else if (gen != 0) {
            if (flightMousePosValid_ && flightMousePosGen_ == gen) {
                const float dx = event.x - lastFlightMouseX_;
                const float dy = event.y - lastFlightMouseY_;
                lastFlightMouseX_ = event.x;
                lastFlightMouseY_ = event.y;
                if (dx != 0.f || dy != 0.f) {
                    const auto lastRaw = lastRawMouseTick_.load();
                    const auto nowTick = std::chrono::steady_clock::now().time_since_epoch().count();
                    const bool recentRaw = lastRaw != 0 &&
                        std::chrono::steady_clock::duration(nowTick - lastRaw) <= std::chrono::milliseconds(100);
                    if (!recentRaw) accumulate_flight_mouse(dx, dy, false);
                }
            } else {
                lastFlightMouseX_ = event.x;
                lastFlightMouseY_ = event.y;
                flightMousePosGen_ = gen;
                flightMousePosValid_ = true;
            }
        } else {
            flightMousePosValid_ = false;
        }
        route = Router::other(context());
        break;
    }
    case Kind::wheel:
        if (flight_look_active() && std::isfinite(event.y) && event.y != 0.f) {
            flightWheelMilli_.fetch_add(static_cast<int64_t>(std::llround(double(event.y) * 1000.0)));
        }
        route = Router::other(context());
        break;
    case Kind::focus:
        gamepad_.focus(event.down);
        focused_.store(event.down);
        if (!event.down) {
            router_.reset();
            ++focusLosses_;
            flightMousePosValid_ = false;
            flightMouseXMilli_.store(0);
            flightMouseYMilli_.store(0);
            flightWheelMilli_.store(0);
            clear_flight_pad();
            // Their release goes to the other window. Alt of Alt+Tab stayed down for good.
            for (auto& key : flightKeys_) key.store(0);
        }
        route = {false, true};
        break;
    default: route = Router::other(context()); break;
    }
    if (event.kind == Kind::key && event.code < flightKeys_.size()) {
        flightKeys_[event.code].store(event.down && route.command==Command::none ? flightGeneration_.load() : 0);
    }
    if (!(capture_.load() & 1) && flightGeneration_.load()) {
        const bool mouseEvent = event.kind == Kind::position || event.kind == Kind::button ||
            (event.kind == Kind::wheel && flightSuppressMouseLook_.load());
        route.forward_to_ui = flightAllowUiMouse_.load() && mouseEvent;
    }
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
    io.MouseDrawCursor = input.drawPointer_.load() && (input.capture_.load() & 1) && !input.pad_in_use();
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
