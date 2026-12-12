// SPDX-License-Identifier: GPL-3.0-only
#include "replay/scene_replay.hpp"
#include <cassert>
#include <stdexcept>
using namespace replay;
using namespace replay::scene;

struct Fake final : SceneHost {
    bool offline = true, busy = false, delayed = false, draining = false;
    bool mismatch = false, deny_publish = false;
    Lease lease{}, last_lease{};
    SceneId scene{}, last_scene{};
    unsigned ticks{}, saves{}, publications{}, retires{}, staged{}, time{};
    sc::FrameTag tag{};
    cam::Viewport native{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{0,0,0,1}}, {1000,.1f,60,1.77f}};
    std::optional<sc::RenderView> visible;

    void live_frame() { if (!lease) { ++ticks; ++saves; } }
    std::uint64_t picture_time{};
    bool show_recorded_picture(std::uint64_t t) noexcept override {
        assert(!scene && !visible);
        picture_time = t;
        return t >= 1;
    }
    Lease acquire(std::uint64_t epoch) noexcept override {
        if (lease || busy || !offline || epoch != 10) return 0;
        return lease = ++last_lease;
    }
    void end(Lease id) noexcept override {
        assert(id == lease && !scene);
        visible.reset();
        draining = delayed;
        if (!draining) lease = 0;
    }
    void fence_complete() { assert(draining); draining = false; lease = 0; }
    std::optional<MainView> start_view(Lease id, std::uint64_t t, bool cut) override {
        assert(id == lease && !draining);
        if (cut) ++tag.epoch;
        ++tag.serial;
        time = static_cast<unsigned>(t);
        return MainView{tag,native,cam::title_hash,offline};
    }
    SceneId open_isolated_frozen_scene() override {
        assert(!scene && lease && offline);
        return scene = ++last_scene;
    }
    void retire(SceneId id) noexcept override {
        assert(id == scene);
        scene = 0;
        ++retires;
    }
    bool begin(SceneId id, const tracks::Frame&, std::uint64_t t) override {
        staged = 0;
        return id == scene && t == time && lease && offline;
    }
    bool stage(SceneId id, const tracks::Character&) override { ++staged; return id == scene; }
    bool stage(SceneId id, const tracks::Vehicle&) override { ++staged; return id == scene; }
    bool stage(SceneId id, const tracks::Prop&) override { ++staged; return id == scene; }
    bool finish(SceneId id) override { return id == scene && staged == 3; }
    std::optional<sc::FrameTag> finished_pose(Lease id) override {
        assert(id == lease && scene);
        return sc::FrameTag{tag.epoch, tag.serial - mismatch};
    }
    bool publish(Lease id, const sc::RenderView& view) override {
        assert(id == lease && sc::matches(tag, view.tag));
        if (deny_publish) return false;
        visible = view;
        ++publications;
        return true;
    }
};

int main() {
    Fake h;
    SceneReplay replay(h);
    tracks::Frame f;
    f.generation = 1;
    f.characters.emplace().emplace_back();
    f.vehicles.emplace().emplace_back();
    f.props.emplace().emplace_back();
    auto camera = [&](auto& v) { v.matrix[3][0] = static_cast<float>(h.time); return true; };
    assert(replay.play(f, 0, camera) == Output::inactive);
    h.busy = true;
    assert(replay.enter(10) == State::picture);
    h.busy = false;
    assert(replay.play(f, 42, camera) == Output::picture && !h.lease && h.picture_time == 42);
    assert(replay.seek(f, 0, camera) == Output::unavailable);
    assert(replay.enter(10) == State::ready);
    assert(replay.play(f, 10, camera) == Output::scene && replay.state() == State::playing);
    assert(h.visible->resetHistory && h.visible->current.matrix[3][0] == 10);
    h.live_frame();
    assert(replay.play(f, 20, camera) == Output::scene && h.visible->previous.matrix[3][0] == 10);
    assert(!h.visible->resetHistory && h.last_scene == 1);
    assert(replay.seek(f, 5, camera) == Output::scene && replay.state() == State::ready);
    assert(h.visible->resetHistory && h.visible->previous.matrix[3][0] == 5 && h.last_scene == 2);
    ++f.generation;
    assert(replay.play(f, 6, camera) == Output::scene && h.last_scene == 3 && h.visible->resetHistory);
    h.delayed = h.mismatch = true;
    assert(replay.play(f, 7, camera) == Output::picture);
    assert(h.picture_time == 7 && h.publications == 4 && !h.visible && !h.scene && h.retires == 3 && h.draining);
    h.live_frame();
    assert(h.ticks == 0 && h.saves == 0 && replay.enter(10) == State::picture);
    h.fence_complete();
    h.live_frame();
    assert(h.ticks == 1 && h.saves == 1);
    h.delayed = h.mismatch = false;
    for (int fault = 0; fault < 4; ++fault) {
        assert(replay.enter(10) == State::ready);
        h.offline = fault != 0;
        h.deny_publish = fault == 1;
        if (fault == 2) f.props.reset();
        auto evaluator = [&](auto& v) {
            if (fault == 3) throw std::runtime_error("camera lost");
            return camera(v);
        };
        assert(replay.seek(f, 9, evaluator) == Output::picture);
        assert(!h.lease && !h.visible && !h.scene && h.publications == 4);
        h.offline = true;
        if (!f.props) f.props.emplace().emplace_back();
        assert(replay.play(f, 10, camera) == Output::picture);
    }
    assert(replay.enter(10) == State::ready && replay.play(f, 1, camera) == Output::scene);
    replay.exit();
    assert(replay.state() == State::idle && !h.scene && !h.lease && !h.visible);
}
