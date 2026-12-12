// SPDX-License-Identifier: GPL-3.0-only
// Executable specification. All methods run on one host owner at a frame boundary.
#include <cassert>
#include <cstdint>

struct World {
    int tick = 10, ai = 20, physics = 30, accumulator = 4, saves = 0;
    bool paused = false;
    int rate = 2;
};

struct FakeHost {
    World world;
    std::uint64_t epoch = 1, serial = 0, lease = 0;
    bool offline = true, verified = true, writersIdle = true, saveIdle = true;
    bool sceneRetired = true;
    int renders = 0;

    std::uint64_t acquire(std::uint64_t expectedEpoch) {
        if (lease || !offline || !verified || expectedEpoch != epoch ||
            !writersIdle || !saveIdle || serial == UINT64_MAX) return 0;
        // Publish one gate for all live dispatch on this boundary.
        return lease = ++serial;
    }

    bool release(std::uint64_t token) {
        if (!lease || token != lease || !sceneRetired) return false;
        lease = 0;
        return true;
    }

    bool trySave() {
        if (lease) return false;
        ++world.saves;
        return true;
    }

    void frame(int elapsed) {
        ++renders;
        if (lease || world.paused) return;
        world.accumulator += elapsed * world.rate;
        world.tick += world.accumulator / 5;
        world.accumulator %= 5;
        ++world.ai;
        ++world.physics;
    }
};

void exercise(bool initiallyPaused) {
    FakeHost h;
    h.world.paused = initiallyPaused;
    h.offline = false;
    assert(!h.acquire(1));
    h.offline = true;
    h.verified = false;
    assert(!h.acquire(1));
    h.verified = true;
    h.saveIdle = false;
    assert(!h.acquire(1));
    h.saveIdle = true;
    h.writersIdle = false;
    assert(!h.acquire(1));
    h.writersIdle = true;
    assert(!h.acquire(2));

    FakeHost control = h;
    auto token = h.acquire(1);
    assert(token && !h.acquire(1));
    for (int i = 0; i < 60; ++i) {
        h.frame(100);
        assert(!h.trySave());
        assert(h.world.tick == 10 && h.world.ai == 20 && h.world.physics == 30);
        assert(h.world.accumulator == 4 && h.world.saves == 0);
    }
    assert(h.renders == 60);
    h.sceneRetired = false;
    assert(!h.release(token));
    h.frame(100);
    assert(!h.trySave());
    h.sceneRetired = true;
    assert(h.release(token));
    assert(!h.release(token));
    auto next = h.acquire(1);
    assert(next && next != token && !h.release(token));
    assert(h.release(next));

    h.frame(1); // First normal delta excludes all replay wall time.
    control.frame(1);
    assert(h.world.tick == control.world.tick && h.world.ai == control.world.ai);
    assert(h.world.physics == control.world.physics);
    assert(h.world.accumulator == control.world.accumulator);
    assert(h.world.paused == initiallyPaused && h.world.rate == control.world.rate);
    assert(h.trySave() && h.world.saves == 1);
}

int main() {
    exercise(false);
    exercise(true);
}
