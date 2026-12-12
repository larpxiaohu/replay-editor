// SPDX-License-Identifier: GPL-3.0-only
#include "replay/gamepad_navigation.hpp"
#include "xiaohu_mod_api.h"
#include "imgui.h"

namespace replay::input {
#ifdef REPLAY_TEST_GAMEPAD_DRAIN
void gamepad_drain_checkpoint();
#endif
namespace {
// Xiaohu's GameInput button bits in ascending order.
constexpr ImGuiKey keys[] = {
    ImGuiKey_GamepadStart, ImGuiKey_GamepadBack, ImGuiKey_GamepadFaceDown,
    ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
    ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft,
    ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadL1, ImGuiKey_GamepadR1,
    ImGuiKey_GamepadL3, ImGuiKey_GamepadR3
};
constexpr auto stale = std::chrono::milliseconds(500);

uint16_t controls(const XiaohuPad& pad) {
    uint16_t mask = static_cast<uint16_t>(pad.buttons & 0x3fff);
    // Emulate d-pad directions so the stick moves widget focus too.
    if (pad.left_y > 0.55f) mask |= 0x40;
    if (pad.left_y < -0.55f) mask |= 0x80;
    if (pad.left_x < -0.55f) mask |= 0x100;
    if (pad.left_x > 0.55f) mask |= 0x200;
    return mask;
}
void apply(ImGuiIO& io, uint16_t& previous, uint16_t next) {
    const unsigned changed = previous ^ next;
    for (unsigned i = 0; i < sizeof(keys)/sizeof(keys[0]); ++i)
        if (changed & (1u << i)) io.AddKeyEvent(keys[i], (next & (1u << i)) != 0);
    previous = next;
}
}

void GamepadNavigation::transition(unsigned bit, bool enabled) {
    unsigned old = session_.load();
    while (bool(old & bit) != enabled) {
        if (session_.compare_exchange_weak(old, (old ^ bit) + 4)) break;
    }
}

void GamepadNavigation::sample(const XiaohuPad* pad) noexcept {
    const unsigned session = session_.load();
    if ((session & 3) != 3 || busy_.test_and_set(std::memory_order_acquire)) return;
    ++revision_;
    const auto now = Clock::now();
    unsigned end = written_.load();
    const unsigned read = read_.load();
    if (end - read <= end - first_.load()) first_ = read;
    const uint16_t mask = pad ? controls(*pad) : 0;
    if (!pad || sampled_session_ != session || now - last_sample_ > stale) {
        first_ = end;
        held_ = 0;
        baseline_ = true;
        overflow_ = false;
    }
    sampled_session_ = session;
    last_sample_ = now;
    if (read_.load() == end) overflow_ = false;
    suppress_ = baseline_ || overflow_ ? mask : uint16_t(suppress_ & mask);
    const uint16_t next = mask & ~suppress_;
    if (pad && (baseline_ || next != held_)) {
        if (end - read_.load() >= queue_.size()) {
            first_ = end;
            overflow_ = true;
            suppress_ = mask;
        }
        held_ = overflow_ ? 0 : next;
        queue_[end % queue_.size()] = held_;
        written_ = end + 1;
    }
    baseline_ = !pad;
    active_ = pad ? session : 0;
    timestamp_ = now.time_since_epoch().count();
    ++revision_;
    busy_.clear(std::memory_order_release);
}

void GamepadNavigation::drain(ImGuiIO& io) {
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    // Only the input producer takes busy_. Retry on the next render if it
    // publishes during this snapshot. No input edge is consumed on retry.
    const unsigned revision = revision_.load();
    if (revision & 1) return;
#ifdef REPLAY_TEST_GAMEPAD_DRAIN
    gamepad_drain_checkpoint();
#endif
    const unsigned session = session_.load(), end = written_.load(), first = first_.load();
    const bool active = (session & 3) == 3 && active_.load() == session &&
        Clock::now() - Clock::time_point(Clock::duration(timestamp_.load())) <= stale;
    unsigned cursor = read_.load();
    const bool reset = end - cursor > end - first;
    if (reset) cursor = first;
    const bool pending = active && cursor != end;
    const uint16_t next = pending ? queue_[cursor % queue_.size()].load() : 0;
    if (revision_.load() != revision) return;
    read_ = active ? cursor + unsigned(pending) : end;
    if (!active || reset || rendered_session_ != session) apply(io, rendered_, 0);
    rendered_session_ = session;
    if (active) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    else io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    if (pending) apply(io, rendered_, next);
}
}
