// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "input.hpp"
#include "gamepad_navigation.hpp"
#include <atomic>
struct XiaohuInput;
struct XiaohuModApi;

struct ImGuiIO;

namespace replay::input {

enum class Kind { key, button, position, wheel, character, utf16, focus };
struct Event {
    Kind kind;
    unsigned code{}; // virtual key, zero-based mouse button, or Unicode scalar
    bool down{};     // key/button pressed, window focused
    float x{}, y{};  // client coordinates in pixels, or wheel deltas in notches
};

// One instance per input stream. The controller publishes current capture state
// and immediately honors consume. Only the overlay/render thread calls drain.
class EditorInput {
public:
    void set_context(Context);
    void capture_flight(uint64_t generation) { flightGeneration_.store(generation); }
    std::array<bool,256> flight_keys(uint64_t generation) const;
    bool focused() const { return focused_.load(); }
    unsigned focus_losses() const { return focusLosses_.load(); }
    // Configure before registration. Live settings use rebind on one UI thread.
    void set_bindings(const Bindings&);
    bool rebind(Command command, unsigned vk, unsigned modifiers) {
        return router_.rebind(command, vk, modifiers);
    }
    Route handle(Event);
    Route handle_host(const XiaohuInput&);
    static void drain(void* self, ImGuiIO& io);
private:
    struct Pending { Event event; unsigned modifiers; };
    Context context() const;
    std::atomic<unsigned> capture_{0};
    std::atomic<bool> focused_{true};
    std::atomic<unsigned> focusLosses_{};
    std::atomic<uint64_t> flightGeneration_{};
    std::array<std::atomic<uint64_t>,256> flightKeys_{};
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
