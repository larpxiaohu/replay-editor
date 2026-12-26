// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "input.hpp"
#include "gamepad_navigation.hpp"
#include <atomic>
#include <chrono>
struct XiaohuInput;
struct XiaohuModApi;
struct XiaohuPad;

struct ImGuiIO;

namespace replay::input {

enum class Kind { key, button, position, wheel, character, utf16, focus };
struct Event {
    Kind kind;
    unsigned code{}; // virtual key, zero-based mouse button, or Unicode scalar
    bool down{};     // key/button pressed, window focused
    float x{}, y{};  // client coordinates in pixels, or wheel deltas in notches
};

struct FlightPad {
    float leftX{}, leftY{};
    float rightX{}, rightY{};
    float leftTrigger{}, rightTrigger{};
    uint32_t buttons{};
    bool active{};
};

struct FlightState {
    std::array<bool, 256> keys{};
    float mouseDeltaX{}, mouseDeltaY{}; // accumulated pixel deltas since last take
    float wheelDelta{};                  // accumulated vertical wheel notches since last take
    FlightPad pad{};
};

// The host locks the hidden Windows pointer to one pixel while the mouse
// steers the game. The editor then keeps a pointer of its own.
struct OwnPointer {
    float x{-1.f}, y{-1.f};
    // Raw counts in, a position on the picture out. Starts in its middle.
    void move(float dx, float dy, float width, float height) {
        if (!(width > 1.f) || !(height > 1.f)) return;
        if (x < 0.f || y < 0.f || x >= width || y >= height) { x = width * .5f; y = height * .5f; }
        x += dx; y += dy;
        x = x < 0.f ? 0.f : x > width - 1.f ? width - 1.f : x;
        y = y < 0.f ? 0.f : y > height - 1.f ? height - 1.f : y;
    }
};

// One instance per input stream. The controller publishes current capture state
// and immediately honors consume. Only the overlay/render thread calls drain.
class EditorInput {
public:
    void set_context(Context);
    void capture_flight(uint64_t generation);
    void set_flight_ui_capture(bool allowMouseForward, bool suppressMouseLook);
    std::array<bool,256> flight_keys(uint64_t generation) const;
    FlightPad flight_pad(uint64_t generation) const;
    FlightState take_flight_input(uint64_t generation);
    bool focused() const { return focused_.load(); }
    unsigned focus_losses() const { return focusLosses_.load(); }
    // Configure before registration. Live settings use rebind on one UI thread.
    void set_bindings(const Bindings&);
    bool rebind(Command command, unsigned vk, unsigned modifiers) {
        return router_.rebind(command, vk, modifiers);
    }
    // Size of the picture the editor is drawn on, for the pointer.
    void set_surface(unsigned width, unsigned height) { surfaceW_.store(width); surfaceH_.store(height); }
    bool window_open() const { return (capture_.load() & 1) != 0; }
    // The device touched last. A pad at rest never takes over from the keyboard.
    bool pad_in_use() const { return padInUse_.load(std::memory_order_relaxed); }
    // Chords of the pad: View + Y opens the editor, View + X records. They
    // come from the title's polling thread, so they wait here for the owner.
    Command take_pad_command() { return static_cast<Command>(padCommand_.exchange(0)); }
    // Its buttons are still down, or were a moment ago.
    bool pad_chord_held() const { return padChordHeld_.load() != 0; }
    // The next key pressed is handed to the settings page instead of acting.
    void begin_key_capture() { capturedKey_.store(0); keyCapture_.store(true); }
    void cancel_key_capture() { keyCapture_.store(false); }
    bool capturing_key() const { return keyCapture_.load(); }
    // Zero: nothing yet. Otherwise 0x10000 | modifiers << 8 | virtual key.
    unsigned take_captured_key() { return capturedKey_.exchange(0); }
    Route handle(Event);
    Route handle_host(const XiaohuInput&);
    static void drain(void* self, ImGuiIO& io);
private:
    struct Pending { Event event; unsigned modifiers; };
    Context context() const;
    bool flight_look_active() const;
    void accumulate_flight_mouse(float dx, float dy, bool rawInput);
    void sample_flight_pad(const XiaohuPad* pad) noexcept;
    void clear_flight_pad() noexcept;
    bool pad_chord(const XiaohuPad* pad) noexcept;
    OwnPointer pointer_{};                       // window thread only
    std::atomic<bool> drawPointer_{false};
    std::atomic<unsigned> surfaceW_{0}, surfaceH_{0};
    std::atomic<bool> padInUse_{false}, keyCapture_{false};
    std::atomic<unsigned> capturedKey_{0}, padCommand_{0};
    std::atomic<uint32_t> padChordHeld_{0};
    std::atomic<int64_t> padChordTick_{0};
    std::atomic<unsigned> capture_{0};
    std::atomic<bool> focused_{true};
    std::atomic<unsigned> focusLosses_{};
    std::atomic<uint64_t> flightGeneration_{};
    std::atomic<bool> flightAllowUiMouse_{false};
    std::atomic<bool> flightSuppressMouseLook_{false};
    std::array<std::atomic<uint64_t>,256> flightKeys_{};
    std::atomic<int64_t> flightMouseXMilli_{0}, flightMouseYMilli_{0}, flightWheelMilli_{0};
    std::atomic<int64_t> lastRawMouseTick_{0};
    bool flightMousePosValid_{false};
    uint64_t flightMousePosGen_{0};
    float lastFlightMouseX_{0.f}, lastFlightMouseY_{0.f};
    std::atomic_flag flightPadBusy_ = ATOMIC_FLAG_INIT;
    std::atomic<unsigned> flightPadRev_{0};
    FlightPad flightPad_{};
    uint64_t flightPadGen_{0};
    std::chrono::steady_clock::time_point flightPadTime_{};
    GamepadNavigation gamepad_;
    Router router_;
    // Win32 events come from the window thread. Pad polls use their own queue.
    static constexpr unsigned capacity = 4096;
    std::array<Pending, capacity> events_{};
    std::atomic<unsigned> head_{0}, tail_{0};
    std::atomic<bool> overflow_{false};
};

// Single process-lifetime registration. The command sink runs on the window
// thread and must only perform nonblocking work (e.g. enqueue the command).
using CommandSink = void (*)(void*, Command) noexcept;
bool register_host_input(const XiaohuModApi&, EditorInput&, CommandSink, void* user);
}
