// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
struct ImGuiIO;
struct XiaohuPad;

namespace replay::input {

// Host ABI v1 has no device identity. Treat readings as a single input stream.
class GamepadNavigation {
public:
    void open(bool value) { transition(open_bit, value); }
    void focus(bool value) { transition(focus_bit, value); }
    void sample(const XiaohuPad*) noexcept;
    void drain(ImGuiIO&);

private:
    static constexpr unsigned open_bit = 1, focus_bit = 2;
    void transition(unsigned bit, bool enabled);
    using Clock = std::chrono::steady_clock;
    std::atomic<unsigned> session_{focus_bit}; // upper bits invalidate queued transitions
    std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
    std::array<std::atomic<uint16_t>, 64> queue_{};
    std::atomic<unsigned> revision_{0}, first_{0}, written_{0}, read_{0}, active_{0};
    std::atomic<Clock::duration::rep> timestamp_{0};
    unsigned sampled_session_{};
    uint16_t held_{}, suppress_{};
    bool baseline_{true}, overflow_{};
    Clock::time_point last_sample_{};
    unsigned rendered_session_{};
    uint16_t rendered_{};
};
}
