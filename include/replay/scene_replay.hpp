// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/scene_pose.hpp"
#include "replay_editor/scene_camera.hpp"

namespace replay::scene {
namespace sc = replay_editor::scene_camera;
namespace cam = replay_editor::camera;
using Lease = std::uint64_t;

struct MainView {
    sc::FrameTag tag;
    cam::Viewport native;
    std::string_view title_digest;
    bool local;
};

// Serialized owner-boundary calls. acquire verifies offline session, build,
// writer/save quiescence and capabilities together. Zero means no effects.
// While held, live simulation and saves are gated. PoseHost stages in isolation.
struct SceneHost : PoseHost {
    virtual bool show_recorded_picture(std::uint64_t time_us) noexcept = 0;
    virtual Lease acquire(std::uint64_t session_epoch) noexcept = 0;
    // Invalidate publication before draining; host owns outstanding fences and
    // reopens the matching gate only after clone and camera retirement.
    virtual void end(Lease) noexcept = 0;
    // Allocate a fresh epoch on discontinuity. Bind clip time and render serial
    // to the hidden pose transaction and camera request. Revalidate session.
    virtual std::optional<MainView> start_view(Lease, std::uint64_t time_us,
                                               bool discontinuity) = 0;
    virtual std::optional<sc::FrameTag> finished_pose(Lease) = 0;
    // Atomically accept matching pose + view before culling; success means
    // this sample contributes the next primary-view history.
    virtual bool publish(Lease, const sc::RenderView&) = 0;
};

enum class State { idle, ready, playing, picture };
enum class Output { scene, picture, unavailable, inactive };

class SceneReplay {
public:
    explicit SceneReplay(SceneHost& host) : host_(host) {}
    SceneReplay(const SceneReplay&) = delete;
    SceneReplay& operator=(const SceneReplay&) = delete;
    ~SceneReplay() { exit(); }
    State state() const noexcept { return state_; }

    State enter(std::uint64_t session_epoch) noexcept {
        exit();
        lease_ = host_.acquire(session_epoch);
        if (lease_) player_.emplace(host_);
        return state_ = lease_ ? State::ready : State::picture;
    }

    void exit() noexcept {
        player_.reset();
        history_.reset();
        generation_ = 0;
        if (lease_) host_.end(lease_);
        lease_ = 0;
        state_ = State::idle;
    }

    // Both calls request the recorded picture at the same clip time on failure.
    // seek also handles authored cuts, projection changes and reverse jumps.
    template<class Camera>
    Output seek(const tracks::Frame& frame, std::uint64_t time_us, Camera&& camera) {
        return render(frame, time_us, camera, true);
    }
    template<class Camera>
    Output play(const tracks::Frame& frame, std::uint64_t time_us, Camera&& camera) {
        return render(frame, time_us, camera, false);
    }
private:
    template<class Camera>
    Output render(const tracks::Frame& frame, std::uint64_t time_us, Camera& camera, bool seek) {
        if (state_ == State::idle) return Output::inactive;
        if (state_ == State::picture) return host_.show_recorded_picture(time_us) ? Output::picture : Output::unavailable;
        try {
            bool cut = seek || generation_ != frame.generation || !history_;
            if (cut) {
                player_->seek();
                history_.reset();
            }
            auto view = host_.start_view(lease_, time_us, cut);
            if (view && view->local && view->title_digest == cam::title_hash &&
                player_->sample(frame, time_us)) {
                auto posed = host_.finished_pose(lease_);
                if (posed) {
                    // The synchronous evaluator authors the pending view's request.
                    auto staged = sc::prepare(view->tag, *posed, view->tag, view->title_digest,
                        view->local, view->native, history_ ? &*history_ : nullptr,
                        [&](cam::Viewport& v) { return camera(v); });
                    if (staged && host_.publish(lease_, *staged)) {
                        history_ = staged;
                        generation_ = frame.generation;
                        state_ = seek ? State::ready : State::playing;
                        return Output::scene;
                    }
                }
            }
        } catch (...) {
            // A rejected or interrupted transaction follows the same teardown.
        }
        exit();
        state_ = State::picture;
        return host_.show_recorded_picture(time_us) ? Output::picture : Output::unavailable;
    }
    SceneHost& host_;
    State state_{State::idle};
    Lease lease_{};
    std::optional<Player> player_;
    std::optional<sc::RenderView> history_;
    std::uint64_t generation_{};
};
} // namespace replay::scene
