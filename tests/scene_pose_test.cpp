// SPDX-License-Identifier: GPL-3.0-only
#include "replay/scene_pose.hpp"
#include <cassert>
#include <map>
#include <set>
#include <stdexcept>

using namespace replay;
namespace {
enum class Kind { character, vehicle, prop };
using Key = std::pair<Kind, std::uint32_t>;
struct Clone {
    unsigned instance{};
    tracks::Transform root{};
    std::vector<tracks::Bone> bones;
    std::vector<tracks::Part> parts;
    std::optional<std::uint32_t> outfit;
    std::optional<std::uint8_t> lights;
};

struct FakeHost final : scene::PoseHost {
    scene::SceneId active{}, last{};
    bool local{true}, frozen{true}, fail_prop{}, abort_finish{};
    unsigned created{}, destroyed{}, committed{};
    std::uint64_t pending_time{}, committed_time{};
    std::map<Key, Clone> clones;
    std::set<Key> touched;
    scene::SceneId open_isolated_frozen_scene() override {
        assert(!active);
        return local && frozen ? active = ++last : 0;
    }
    void retire(scene::SceneId id) noexcept override {
        if (!id || id != active) return;
        destroyed += static_cast<unsigned>(clones.size());
        clones.clear();
        touched.clear();
        active = 0;
    }
    bool begin(scene::SceneId id, const tracks::Frame&, std::uint64_t time) override {
        touched.clear();
        pending_time = time;
        return id == active && frozen && local;
    }
    Clone* root(scene::SceneId id, Key key, const tracks::Transform& pose) {
        if (id != active || !touched.insert(key).second) return nullptr;
        auto& clone = clones[key];
        if (!clone.instance) clone.instance = ++created;
        clone.root = pose;
        return &clone;
    }
    bool stage(scene::SceneId id, const tracks::Character& actor) override {
        auto* clone = root(id, {Kind::character, actor.handle}, actor.transform);
        if (!clone) return false;
        clone->bones = actor.bones;
        clone->outfit = actor.outfit;
        return true;
    }
    bool stage(scene::SceneId id, const tracks::Vehicle& actor) override {
        auto* clone = root(id, {Kind::vehicle, actor.handle}, actor.transform);
        if (!clone) return false;
        clone->parts = actor.parts;
        clone->lights = actor.lights;
        return true;
    }
    bool stage(scene::SceneId id, const tracks::Prop& actor) override {
        if (!root(id, {Kind::prop, actor.handle}, actor.transform)) return false;
        if (fail_prop) throw std::runtime_error("lost clone completion");
        return true;
    }
    bool finish(scene::SceneId id) override {
        if (active != id || abort_finish) return false;
        for (auto it = clones.begin(); it != clones.end();) {
            if (touched.count(it->first)) ++it;
            else { it = clones.erase(it); ++destroyed; }
        }
        committed_time = pending_time;
        ++committed;
        return true;
    }
};

tracks::Frame fixture() {
    tracks::Frame f{};
    f.generation = 4;
    auto& ped = f.characters.emplace().emplace_back();
    ped.handle = 7;
    ped.transform.axes = {{{1,0,0},{0,1,0},{0,0,1}}};
    ped.transform.position = {1,2,3};
    ped.outfit = 6;
    ped.bones.push_back({2, {{{1,0,0},{0,1,0},{0,0,1},{3,4,5}}}});
    auto& car = f.vehicles.emplace().emplace_back();
    car.handle = 7;
    car.transform = ped.transform;
    car.transform.position[0] = 9;
    car.parts.push_back({vehicles::Part::wheel_lf, {{0,0,0,1},{5,6,7},{1,1,1}}});
    car.lights = 3;
    f.props.emplace().push_back({7, ped.transform});
    return f;
}
}

int main() {
    std::array<std::uint8_t, 4096> encoded{};
    std::size_t used{};
    assert(tracks::encode(fixture(), encoded.data(), encoded.size(), used));
    tracks::Frame f;
    assert(tracks::decode(encoded.data(), used, f));
    FakeHost h;
    const Key ped{Kind::character,7}, car{Kind::vehicle,7}, prop{Kind::prop,7};
    {
        scene::Player p(h);
        assert(p.sample(f, 100));
        assert(h.created == 3 && h.committed_time == 100);
        assert(h.clones.at(car).root.position == f.vehicles->front().transform.position);
        assert(h.clones.at(car).parts[0].pose.translation[0] == 5);
        assert(h.clones.at(car).lights == 3 && h.clones.at(ped).outfit == 6);
        assert(h.clones.at(prop).root.axes == f.props->front().transform.axes);
        unsigned first = h.clones.at(ped).instance;
        f.props->clear();
        f.characters->front().bones[0].rows[3][0] = 10;
        assert(p.sample(f, 200));
        assert(h.destroyed == 1 && h.clones.at(ped).instance == first);
        assert(h.clones.at(ped).bones[0].rows == f.characters->front().bones[0].rows);
        auto old = h.active;
        p.seek();
        assert(p.sample(f, 100) && h.active != old);
        h.retire(old);
        assert(h.clones.at(ped).instance != first);
        ++f.generation;
        old = h.active;
        assert(p.sample(f, 300) && h.active != old);
        h.frozen = false;
        assert(!p.sample(f, 301) && !h.active);
        h.frozen = true;
        assert(!p.sample(f, 302));
    }
    assert(h.created == h.destroyed);
    for (int fault = 0; fault < 6; ++fault) {
        FakeHost host;
        scene::Player player(host);
        f = fixture();
        if (fault == 0) f.props.reset();
        if (fault == 1) host.local = false;
        if (fault == 2) host.fail_prop = true;
        if (fault == 3) host.abort_finish = true;
        if (fault == 4) f.props->push_back(f.props->front());
        if (fault == 5) f.generation = 0;
        assert(!player.sample(f, 1));
        player.close();
        assert(!host.active && !host.committed && host.created == host.destroyed);
    }
    FakeHost scope;
    { scene::Player player(scope); assert(player.sample(fixture(), 0)); }
    assert(scope.created == 3 && scope.destroyed == 3 && !scope.active);
}
