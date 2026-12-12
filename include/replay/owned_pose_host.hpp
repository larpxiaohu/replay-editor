// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/scene_pose.hpp"
#include <map>
#include <limits>

namespace replay::scene {
enum class ActorKind { character, vehicle, prop };
using ActorKey = std::pair<ActorKind, std::uint32_t>;
struct Ticket {
    SceneId owner;
    std::uint64_t serial;
};
struct Slot {
    std::uint32_t index, generation;
};
enum class Delivery { pending, ready, invalid };

// All operations run serialized on the owning script thread. Resolve and write
// in one protected phase: prove type, paired script handle, allocation identity,
// occupancy and slot generation each time. The ticket must survive GC and wrap.
struct CloneBackend {
    virtual ~CloneBackend() = default;
    // Verify offline isolation, freeze, owning handler and owner-wide reclamation.
    virtual SceneId open() = 0;
    virtual bool begin(SceneId, const tracks::Frame&, std::uint64_t) = 0;
    // Attach ticket/root to owner before title dispatch, even on exception.
    virtual void submit(Ticket, ActorKey) = 0;
    // Poll existing request; report timeout, cancellation or lost result as invalid.
    virtual Delivery resolve(Ticket, ActorKey, Slot&) = 0;
    virtual bool write(Ticket, Slot, const tracks::Character&) = 0;
    virtual bool write(Ticket, Slot, const tracks::Vehicle&) = 0;
    virtual bool write(Ticket, Slot, const tracks::Prop&) = 0;
    virtual bool publish(SceneId) = 0;
    // True only after acknowledged deletion of the revalidated owned actor.
    virtual bool dispose(Ticket, Slot) = 0;
    // Seal visibility and new submissions immediately, retaining roots and
    // delivery access for the original owner. Cancel or settle pending tickets.
    virtual void seal(SceneId) noexcept = 0;
    // Reclaim residual owner resources (including invalid results and ambiguous
    // deletes). Confirm zero outstanding requests, actors, roots and render fences.
    virtual bool drained(SceneId) noexcept = 0;
};

class OwnedPoseHost final : public PoseHost {
public:
    explicit OwnedPoseHost(CloneBackend& backend) : backend_(backend) {}
    OwnedPoseHost(const OwnedPoseHost&) = delete;
    OwnedPoseHost& operator=(const OwnedPoseHost&) = delete;

    // Pump after Player destruction as well. Keep host/backend alive until true.
    bool poll_cleanup() noexcept {
        if (!closing_) return true;
        for (auto& item : entries_) {
            auto& entry = item.second;
            if (entry.retired) continue;
            try {
                Slot slot{};
                auto state = backend_.resolve(entry.ticket, item.first, slot);
                if (state == Delivery::pending) continue;
                entry.retired = true;
                if (state == Delivery::ready && matches(entry.slot, slot))
                    backend_.dispose(entry.ticket, slot);
            } catch (...) {
                entry.retired = true; // Ambiguous outcome belongs to owner-wide cleanup.
            }
        }
        for (const auto& item : entries_)
            if (!item.second.retired) return false;
        if (!backend_.drained(owner_)) return false;
        entries_.clear();
        owner_ = 0;
        closing_ = false;
        return true;
    }
    SceneId open_isolated_frozen_scene() override {
        if (!poll_cleanup() || owner_) return 0;
        owner_ = backend_.open();
        return owner_;
    }
    void retire(SceneId id) noexcept override {
        if (!id || id != owner_ || closing_) return;
        closing_ = true;
        backend_.seal(id);
        poll_cleanup();
    }
    bool begin(SceneId id, const tracks::Frame& frame, std::uint64_t time) override {
        if (!active(id)) return false;
        waiting_ = false;
        for (auto& entry : entries_) entry.second.touched = false;
        return backend_.begin(id, frame, time);
    }
    bool stage(SceneId id, const tracks::Character& a) override {
        return stage_actor(id, ActorKind::character, a);
    }
    bool stage(SceneId id, const tracks::Vehicle& a) override {
        return stage_actor(id, ActorKind::vehicle, a);
    }
    bool stage(SceneId id, const tracks::Prop& a) override {
        return stage_actor(id, ActorKind::prop, a);
    }
    bool pending(SceneId id) const noexcept override { return active(id) && waiting_; }
    bool finish(SceneId id) override {
        if (!active(id) || waiting_) return false;
        for (auto it = entries_.begin(); it != entries_.end();) {
            auto& entry = it->second;
            if (entry.touched) { ++it; continue; }
            entry.retired = true; // Never repeat an ambiguous disposal.
            if (!entry.slot || !backend_.dispose(entry.ticket, *entry.slot)) return false;
            it = entries_.erase(it);
        }
        return backend_.publish(id);
    }
private:
    struct Entry {
        Ticket ticket;
        std::optional<Slot> slot;
        bool touched{}, retired{};
    };
    bool active(SceneId id) const noexcept { return id && id == owner_ && !closing_; }

    static bool matches(const std::optional<Slot>& previous, Slot current) noexcept {
        return !previous || (previous->index == current.index &&
                             previous->generation == current.generation);
    }

    template<class Actor>
    bool stage_actor(SceneId id, ActorKind kind, const Actor& actor) {
        if (!active(id)) return false;
        ActorKey key{kind, actor.handle};
        auto it = entries_.find(key);
        if (it == entries_.end()) {
            if (serial_ == std::numeric_limits<std::uint64_t>::max()) return false;
            it = entries_.emplace(key, Entry{{id, ++serial_}, {}, false}).first;
            backend_.submit(it->second.ticket, key);
        }
        auto& entry = it->second;
        if (entry.touched) return false;
        entry.touched = true;
        Slot slot{};
        auto state = backend_.resolve(entry.ticket, key, slot);
        if (state == Delivery::pending && !entry.slot) {
            waiting_ = true;
            return true;
        }
        if (state != Delivery::ready) return false;
        if (!matches(entry.slot, slot)) return false;
        entry.slot = slot;
        return backend_.write(entry.ticket, slot, actor);
    }
    CloneBackend& backend_;
    std::map<ActorKey, Entry> entries_;
    SceneId owner_{};
    std::uint64_t serial_{};
    bool closing_{}, waiting_{};
};
} // namespace replay::scene
