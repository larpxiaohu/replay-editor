// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include <cstdint>

namespace replay::scene {
using SceneId = std::uint64_t;

// Owner-thread interface. The host outlives Player. Scene IDs are never reused.
// A failed open leaves no owned work. A successful open owns every child/ticket
// before allocation starts, including children whose handle never reaches the mod.
struct PoseHost {
    virtual ~PoseHost() = default;
    virtual SceneId open_isolated_frozen_scene() = 0;
    virtual void retire(SceneId) noexcept = 0;
    // Validates session, freeze lease, assets, rig and required channels on every sample.
    virtual bool begin(SceneId, const tracks::Frame&, std::uint64_t time_us) = 0;
    // Apply to hidden clone staging. Recorded handles are keys, never live handles.
    virtual bool stage(SceneId, const tracks::Character&) = 0;
    virtual bool stage(SceneId, const tracks::Vehicle&) = 0;
    virtual bool stage(SceneId, const tracks::Prop&) = 0;
    // Retire absent actors and make this complete actor set available to the renderer.
    virtual bool pending(SceneId) const noexcept { return false; }
    virtual bool finish(SceneId) = 0;
};

class Player {
public:
    explicit Player(PoseHost& host) : host_(host) {}
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
    ~Player() { close(); }

    void close() noexcept {
        if (scene_) host_.retire(scene_);
        scene_ = 0;
        generation_ = 0;
    }

    // Call on explicit seek/discontinuity, even when the source time repeats.
    // Failure stays latched until the caller opens a new Player for another session.
    void seek() noexcept { close(); }

    enum class Result { ready, pending, failed };
    bool sample(const tracks::Frame& frame, std::uint64_t time_us) {
        return sample_status(frame, time_us) == Result::ready;
    }
    Result sample_status(const tracks::Frame& frame, std::uint64_t time_us) {
        if (failed_) return Result::failed;
        try {
            if (!frame.generation || !frame.characters || !frame.vehicles || !frame.props)
                return fail();
            if (generation_ != frame.generation) close();
            if (!scene_) scene_ = host_.open_isolated_frozen_scene();
            generation_ = frame.generation;
            if (!scene_ || !host_.begin(scene_, frame, time_us) ||
                !stage_all(*frame.characters) || !stage_all(*frame.vehicles) ||
                !stage_all(*frame.props)) return fail();
            if (host_.pending(scene_)) return Result::pending;
            return host_.finish(scene_) ? Result::ready : fail();
        } catch (...) {
            return fail();
        }
    }
private:
    template<class Actors> bool stage_all(const Actors& actors) {
        for (const auto& actor : actors)
            if (!host_.stage(scene_, actor)) return false;
        return true;
    }
    Result fail() noexcept { close(); failed_ = true; return Result::failed; }
    PoseHost& host_;
    SceneId scene_{};
    std::uint64_t generation_{};
    bool failed_{};
};
} // namespace replay::scene
