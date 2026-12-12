// SPDX-License-Identifier: GPL-3.0-only
// Standalone C++17 fake host. One simulation producer and one recorder consumer.
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <thread>

namespace {
void check(bool condition) {
    if (!condition) std::abort();
}
struct Range {
    std::uint64_t va;
    std::array<unsigned char, 8> bytes;
};
struct Frame {
    std::uint64_t tick;
    std::array<Range, 2> ranges;

    bool copy(std::uint64_t va, void* out, std::size_t n) const {
        if (!out || !n) return false;
        for (const auto& r : ranges) {
            if (va < r.va || n > r.bytes.size()) continue;
            const auto offset = va - r.va;
            if (offset <= r.bytes.size() - n) {
                std::memcpy(out, r.bytes.data() + offset, n);
                return true;
            }
        }
        return false;
    }
};
struct Slot {
    std::atomic<bool> ready{false};
    Frame frame{};
};
static_assert(std::atomic<bool>::is_always_lock_free);
class FakeHost {
    std::array<Slot, 2> slots{};
    unsigned write = 0, read = 0;
public:
    bool publish(const Frame& sealed, bool confirmed_local, bool complete) {
        auto& slot = slots[write];
        if (!confirmed_local || !complete || slot.ready.load(std::memory_order_acquire))
            return false;
        slot.frame = sealed;
        slot.ready.store(true, std::memory_order_release);
        write ^= 1;
        return true;
    }
    template<class Use> bool consume(Use use) {
        auto& slot = slots[read];
        if (!slot.ready.load(std::memory_order_acquire)) return false;
        use(static_cast<const Frame&>(slot.frame));
        slot.ready.store(false, std::memory_order_release);
        read ^= 1;
        return true;
    }
};
Frame make_frame(std::uint64_t tick) {
    Frame f{};
    f.tick = tick;
    f.ranges[0].va = 0x1000;
    f.ranges[1].va = 0x2000;
    std::memcpy(f.ranges[0].bytes.data(), &f.ranges[1].va, 8);
    std::memcpy(f.ranges[1].bytes.data(), &tick, 8);
    return f;
}
void verify(const Frame& f) {
    std::uint64_t ptr{}, value{};
    check(f.copy(0x1000, &ptr, 8) && f.copy(ptr, &value, 8) && value == f.tick);
    check(!f.copy(ptr + 7, &value, 2) && !f.copy(UINT64_MAX, &value, 8));
}
}
int main() {
    FakeHost h;
    Frame live = make_frame(1);
    check(!h.publish(live, false, true) && !h.publish(live, true, false));
    check(!h.consume(verify));
    check(h.publish(live, true, true));
    std::atomic<bool> reading{false}, resume{false};
    std::thread worker([&] {
        check(h.consume([&](const Frame& first) {
            reading.store(true);
            while (!resume.load()) std::this_thread::yield();
            check(first.tick == 1);
            verify(first);
        }));
    });
    while (!reading.load()) std::this_thread::yield();
    live = make_frame(2);
    check(h.publish(live, true, true));
    live = make_frame(3);
    check(!h.publish(live, true, true));
    resume.store(true);
    worker.join();
    check(h.publish(live, true, true));
    for (const auto tick : {2, 3}) {
        check(h.consume([&](const Frame& f) {
            check(f.tick == static_cast<unsigned>(tick));
            verify(f);
        }));
    }
    check(!h.consume(verify));
}

