// SPDX-License-Identifier: GPL-3.0-only
#include "replay/owned_pose_host.hpp"
#include <cassert>
#include <stdexcept>

using namespace replay;
using namespace replay::scene;

namespace {
// A single pool slot. The producer can finish after sealing the scene, lose
// delivery after allocating, or present the same terminal delivery repeatedly.
struct Backend final : CloneBackend {
    Ticket request{};
    ActorKey key{};
    Slot slot{3, 9};
    SceneId owner{}, last{};
    Delivery delivery{Delivery::pending};
    bool sealed{}, fence{}, owned{}, replacement{}, throw_submit{}, ambiguous_delete{};
    unsigned submits{}, deletes{}, writes{}, publications{}, seals{}, sweeps{};

    SceneId open() override {
        assert(!owner);
        sealed = false;
        return owner = ++last;
    }
    bool begin(SceneId id, const tracks::Frame&, std::uint64_t) override {
        return owner == id && !sealed;
    }
    void submit(Ticket ticket, ActorKey actor) override {
        assert(ticket.owner == owner && !sealed);
        ++submits;
        request = ticket;
        key = actor;
        if (throw_submit) throw std::runtime_error("lost submit acknowledgment");
    }
    Delivery resolve(Ticket ticket, ActorKey actor, Slot& result) override {
        assert(request.owner == ticket.owner && request.serial == ticket.serial && key == actor);
        result = slot;
        return delivery;
    }
    void complete() {
        owned = true;
        delivery = Delivery::ready;
    }
    bool dispose(Ticket ticket, Slot s) override {
        assert(ticket.owner == owner && s.index == slot.index && s.generation == slot.generation);
        assert(!replacement && owned);
        ++deletes;
        if (ambiguous_delete) return false;
        owned = false;
        return true;
    }
    bool write(Ticket t, Slot s, const tracks::Character&) override {
        assert(!sealed && !replacement && owned && t.owner == owner && s.generation == slot.generation);
        ++writes;
        return true;
    }
    bool write(Ticket, Slot, const tracks::Vehicle&) override { return false; }
    bool write(Ticket, Slot, const tracks::Prop&) override { return false; }
    bool publish(SceneId id) override {
        assert(owner == id && !sealed);
        ++publications;
        return true;
    }
    void seal(SceneId id) noexcept override {
        assert(owner == id && !sealed);
        sealed = true;
        ++seals;
    }
    bool drained(SceneId id) noexcept override {
        assert(owner == id && sealed);
        if (!fence || delivery == Delivery::pending) return false;
        if (owned) { ++sweeps; owned = false; }
        owner = 0;
        return true;
    }
};
tracks::Frame frame() {
    tracks::Frame f{};
    f.generation = 1;
    f.characters.emplace().emplace_back().handle = 7;
    f.vehicles.emplace();
    f.props.emplace();
    return f;
}
using Result = Player::Result;
}

int main() {
    auto f = frame();
    {
        Backend b;
        OwnedPoseHost h(b);
        {
            Player p(h);
            assert(p.sample_status(f, 10) == Result::pending);
            assert(p.sample_status(f, 10) == Result::pending);
            assert(b.submits == 1 && !b.publications);
            p.seek();
            p.close();
        }
        assert(b.seals == 1 && !h.open_isolated_frozen_scene());
        b.complete();
        assert(!h.poll_cleanup() && !b.owned && b.deletes == 1);
        assert(!h.open_isolated_frozen_scene() && b.deletes == 1);
        b.fence = true;
        assert(h.poll_cleanup() && !b.owner);
        auto next = h.open_isolated_frozen_scene();
        assert(next && next != b.request.owner);
        h.retire(b.request.owner);
        assert(b.owner == next);
        h.retire(next);
        assert(h.poll_cleanup());
    }
    {
        Backend b;
        OwnedPoseHost h(b);
        Player p(h);
        assert(p.sample_status(f, 1) == Result::pending);
        b.complete();
        assert(p.sample(f, 1) && b.writes == 1);
        b.replacement = true;
        b.owned = false;
        ++b.slot.generation;
        assert(!p.sample(f, 2) && b.sealed);
        b.fence = true;
        assert(h.poll_cleanup() && b.submits == 1 && b.writes == 1 && !b.deletes);
    }
    {
        Backend b;
        OwnedPoseHost h(b);
        Player p(h);
        b.throw_submit = true;
        assert(!p.sample(f, 1) && b.sealed);
        b.complete();
        b.delivery = Delivery::invalid;
        assert(!p.sample(f, 2) && !h.poll_cleanup());
        b.fence = true;
        assert(h.poll_cleanup() && !b.owned && b.sweeps == 1 && b.submits == 1);
    }
    {
        Backend b;
        OwnedPoseHost h(b);
        Player p(h);
        assert(p.sample_status(f, 1) == Result::pending);
        b.complete();
        assert(p.sample(f, 1));
        auto empty = frame();
        empty.characters->clear();
        b.ambiguous_delete = true;
        assert(!p.sample(empty, 2) && b.sealed);
        assert(!h.poll_cleanup() && b.deletes == 1);
        b.fence = true;
        assert(h.poll_cleanup() && b.sweeps == 1 && b.deletes == 1 && !b.owned);
    }
    {
        Backend b;
        OwnedPoseHost h(b);
        Player p(h);
        assert(p.sample_status(f, 1) == Result::pending);
        b.complete();
        b.delivery = Delivery::invalid; // Allocation succeeded, typed result was lost.
        assert(p.sample_status(f, 1) == Result::failed && b.sealed);
        assert(!p.sample(f, 2) && !h.open_isolated_frozen_scene());
        assert(b.submits == 1 && !b.deletes && !b.writes && !b.publications);
        b.fence = true;
        assert(h.poll_cleanup() && b.sweeps == 1 && !b.owned);
    }
}
