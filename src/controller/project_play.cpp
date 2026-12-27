// SPDX-License-Identifier: GPL-3.0-only
// The project played as one film in the world: from clip to clip without leaving 3D Replay.
// The editing thread keeps the time and the sound. Here the scene follows it, the people of
// the next clip are made ahead, and where they are late the film waits for them.
#include "controller.hpp"
#include "editing.hpp"
#include "recorded_targets.hpp"
#include "replay/director_runtime.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/v4_scene_host.hpp"
#include "replay_editor/first_run.hpp"
#include "replay_editor/markers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace replay::controller {
using Action = ui::Action;
namespace {
constexpr double ahead_seconds = 8;           // of the clip before the cut
constexpr uint64_t longest_wait_us = 8000000; // then the film goes on with whoever is there
}

void Controller::play_film(double from) {
    if (filmOn_) { stop_film(true); return; }
    if (export_epoch_ || waitingExport_) { model_.status = "A film is being written. Wait for it, or cancel it."; return; }
    if (!session_) { model_.status = "3D Replay requires a verified local session."; return; }
    if (!editing_ || !model_.activeProject || model_.segments.empty()) {
        model_.status = "Put clips into the project first.";
        return;
    }
    if (shotPreview_.load()) stop_shot();
    if (directorActive_.load()) director_teardown();
    if (frozenEpoch_.load()) release_freeze();
    resumeNative_.store(false);
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneFocusPose_.reset();
    }
    filmOn_ = true;
    filmEntered_ = !sceneActive_.load();
    filmFlies_ = false;
    filmFlat_ = filmReleased_ = filmSeen_ = filmHadScene_ = false;
    filmAsked_ = filmWaitSince_ = now_;
    filmPlayed_ = model_.film.played;
    filmSegment_ = 0;
    filmHolds_ = filmAdopted_ = 0;
    filmWaitedUs_ = 0;
    shotPreview_.store(true); // the camera follows the clips, the player's keys only stop it
    ui::Command play{Action::playFilm};
    play.project = model_.activeProject;
    play.value = from;
    play.choice = 1; // wait until the first clip stands
    editing_->edit(play, model_);
    visible(false);
    namespace guide = replay_editor::first_run;
    toast(guide::fill(label("film.keys", "{play} stops the film. {open} opens the editor."),
                      model_.padInUse ? guide::Device::pad : guide::Device::keyboard, activeSettings_.bindings), 4);
}

void Controller::stop_film(bool toTheEditor) {
    if (!filmOn_) return;
    filmOn_ = false;
    shotPreview_.store(false);
    if (editing_ && session_) {
        ui::Command stop{Action::stopFilm};
        stop.project = model_.activeProject;
        if (model_.activeProject) editing_->edit(stop, model_);
    }
    char line[160];
    std::snprintf(line, sizeof(line), "ReplayEditor film: stopped at %.2f of %.2f s, clips made ahead %u, waited %u times, %.2f s",
                  model_.film.seconds, model_.film.length, filmAdopted_, filmHolds_, filmWaitedUs_ * 1e-6);
    log_host(line);
    const auto status = model_.status;
    if (sceneActive_.load()) {
        sceneHost_->drop_next();
        preparedAfter_ = 0;
        if (filmEntered_ || filmFlat_) exit_scene_replay();
        else if (filmFlies_) release_freeze(); // they stood in the clip and did not fly
        else if (sceneFreecam_.load() && generation_.load()) hotkeys_.input.capture_flight(generation_.load());
    }
    filmFlat_ = false;
    model_.status = status;
    if (toTheEditor) {
        toastUntil_ = 0;
        visible(true);
    }
}

// Another clip of the project is open. True: the scene goes along with it.
bool Controller::follow_film_clip() {
    if (!model_.activeProject || !model_.activeSegment || !sceneLease_ || sceneHost_->active_lease() != sceneLease_)
        return false;
    if (!model_.sceneTrack && !filmOn_) return false;
    const bool prepared = preparedAfter_ && preparedAfter_ == model_.activeSegment;
    sceneClipId_ = model_.activeClip;
    sceneSegmentId_ = model_.activeSegment;
    preparedAfter_ = 0;
    if (!model_.sceneTrack) { // only its picture was recorded
        filmFlat_ = true;
        sceneHost_->drop_next();
        return true;
    }
    filmFlat_ = false;
    if (sceneTrack_ != model_.sceneTrack) {
        if (prepared) filmAdopted_ += sceneHost_->adopt_next();
        else sceneHost_->drop_next();
        sceneTrack_ = model_.sceneTrack;
        sceneFirstClock_ = first_clock(sceneTrack_.get());
        sceneHost_->set_prop_motion(sceneTrack_->prop_motion());
        lastValidTargetTransforms_.clear();
        lastTargetWarnKey_.clear();
        sceneTargetMode_ = ui::Camera::recorded;
        sceneTarget_ = {};
        if (sceneFreecam_.load() && !shotPreview_.load()) {
            // Whoever flies is taken along to where the clip was recorded.
            tracks::Frame first;
            const auto us = static_cast<uint64_t>(std::max<long long>(0, std::llround(model_.playheadSeconds * 1e6)));
            if (sceneTrack_->sample_at(us, first) && first.camera) {
                std::lock_guard lock(sceneCameraMutex_);
                pendingSceneFlightPose_ = first.camera;
            }
        }
    } else sceneHost_->drop_next();
    lastValidMarkerPose_.reset();
    lastSceneTimeUs_ = UINT64_MAX; // a cut
    return true;
}

void Controller::prepare_next_clip() {
    if (!model_.nextSceneTrack || filmFlat_ || model_.nextSceneTrack == sceneTrack_ || !sceneActive_.load()) return;
    const ui::Segment* here = nullptr;
    const ui::Segment* next = nullptr;
    for (size_t i = 0; i + 1 < model_.segments.size(); ++i)
        if (model_.segments[i].id == model_.activeSegment) { here = &model_.segments[i]; next = here + 1; }
    if (!next || preparedAfter_ == next->id ||
        here->filmStart + here->filmLength - model_.film.seconds > ahead_seconds) return;
    preparedAfter_ = next->id;
    tracks::Frame first;
    const auto us = static_cast<uint64_t>(std::max<long long>(0, std::llround(model_.nextSceneSeconds * 1e6)));
    if (!model_.nextSceneTrack->sample_at(us, first)) return;
    // Who is near the camera of the next clip, not near this one's.
    std::optional<std::array<float, 3>> focus;
    if (first.camera) focus = first.camera->position;
    if (!model_.nextMarkers.empty()) {
        std::map<std::pair<ui::Id, ui::Id>, replay_editor::markers::Transform> seen;
        SceneTrackResolver resolver(model_.nextSceneTrack.get(), first.camera, &seen);
        if (const auto sample = replay_editor::markers::evaluate(model_.nextMarkers, model_.nextSceneSeconds,
                resolver.scene(model_.nextSceneSeconds), model_.nextSpline))
            focus = sample->camera.position;
    }
    sceneHost_->prepare_next(first, focus, pinned_scene_actors(&model_.nextMarkers));
}

void Controller::update_film(bool editsCurrent) {
    if (!filmOn_) return;
    if (!session_ || export_epoch_) { stop_film(false); return; }
    if (!filmSeen_) {
        if (model_.film.playing) filmSeen_ = true;
        else {
            // The editing thread has answered, and it was a no: its reason stands in the status.
            if (editsCurrent) stop_film(true);
            return;
        }
    }
    if (!model_.film.playing) {
        const bool toItsEnd = model_.film.played != filmPlayed_;
        if (toItsEnd) model_.status.clear();
        stop_film(true);
        return;
    }
    if (sceneActive_.load()) filmHadScene_ = true;
    if (model_.sceneTrack && !filmFlat_ && !sceneActive_.load() && sceneHost_->supports_playback()) {
        if (filmHadScene_) { stop_film(true); return; } // the scene was taken from us: a mission, a loaded game
        if (!enter_scene_replay()) {
            if (sceneHost_->last_enter_status() == XIAOHU_SCENE_ENTER_NOT_READY &&
                now_ - filmAsked_ < 10000000) return;
            stop_film(true);
            return;
        }
        return; // it takes its first step in this frame
    }
    if (sceneActive_.load() && !sceneFreecam_.load() && filmSegment_ != model_.activeSegment) { // for the stop key
        toggle_freeze();
        filmFlies_ = sceneFreecam_.load();
    }
    if (filmSegment_ != model_.activeSegment) {
        filmSegment_ = model_.activeSegment;
        filmReleased_ = filmHeld_ = false;
        filmWaitSince_ = now_;
    }
    const auto hold = [&](bool on) {
        ui::Command command{Action::holdFilm};
        command.project = model_.activeProject;
        command.value = on;
        editing_->edit(command, model_);
    };
    if (!filmReleased_) {
        const auto people = sceneHost_->summary();
        const bool stepped = !sceneActive_.load() || filmFlat_ || lastSceneTimeUs_ != UINT64_MAX;
        if (!stepped) return;
        const bool waits = model_.film.waiting;
        // Mid-film a few late ones may come in later: stopping the music for them would be worse.
        const bool there = !sceneActive_.load() || filmFlat_ || !people.pending ||
            (!waits && people.ready * 10 >= people.total * 6);
        if (there || now_ - filmWaitSince_ > longest_wait_us) {
            filmReleased_ = true;
            if (waits || filmHeld_) hold(false);
            if (filmHeld_) filmWaitedUs_ += now_ - filmWaitSince_;
        } else if (!waits && !filmHeld_) {
            hold(true);
            filmHeld_ = true;
            ++filmHolds_;
        }
        return;
    }
    prepare_next_clip();
}

bool Controller::run_film_step(const CameraTestCommand& cmd, std::string& detail) {
    bool ok = model_.activeProject != 0;
    ui::Command c{Action::seekFilm};
    c.project = model_.activeProject;
    c.value = cmd.value;
    const auto clip = [&]() -> ui::Id {
        const auto i = size_t(cmd.delta[0]);
        return i < model_.segments.size() ? model_.segments[i].id : 0;
    };
    const auto send = [&](Action action) {
        c.action = action;
        if (!ok || !editing_) { ok = false; return; }
        model_.status.clear();
        editing_->edit(c, model_);
        ok = editing_->flush_sync(model_, 10000);
    };
    if (cmd.text == "play") { play_film(0); ok = filmOn_; }
    else if (cmd.text == "stop") { ok = filmOn_; stop_film(false); }
    else if (cmd.text == "seek") send(Action::seekFilm);
    else if (cmd.text == "cut") send(Action::splitFilm);
    else if (cmd.text == "mark") send(Action::addMark);
    else if (cmd.text == "undo") send(Action::undoFilm);
    else if (cmd.text == "beats" || cmd.text == "bars") { c.choice = cmd.text == "bars"; send(Action::cutsOnBeats); }
    else if (cmd.text == "length") { c.segment = clip(); ok = ok && c.segment; send(Action::setFilmLength); }
    else if (cmd.text == "join") { c.segment = clip(); c.choice = int(cmd.delta[1]); ok = ok && c.segment; send(Action::setJoin); }
    else if (cmd.text == "place") { c.segment = clip(); c.choice = int(cmd.delta[1]); ok = ok && c.segment; send(Action::placeSegment); }
    else if (cmd.text.rfind("music ", 0) == 0) { c.text = cmd.text.substr(6); c.value = 0; send(Action::addMusic); }
    size_t place = 0;
    for (size_t i = 0; i < model_.segments.size(); ++i) if (model_.segments[i].id == model_.activeSegment) place = i;
    char line[320];
    std::snprintf(line, sizeof(line), " do=%s on=%d at=%.2f length=%.2f clip=%zu clips=%zu in3d=%d visible=%d ends=%u ahead=%u waits=%u wait_s=%.2f songs=%zu beats=%zu bpm=%.1f marks=%zu",
        cmd.text.substr(0, cmd.text.find(' ')).c_str(), filmOn_ ? 1 : 0, model_.film.seconds, model_.film.length, place, model_.segments.size(),
        sceneActive_.load() ? 1 : 0, visible_ ? 1 : 0, model_.film.played, filmAdopted_, filmHolds_, filmWaitedUs_ * 1e-6,
        model_.film.music.size(), model_.film.beats ? model_.film.beats->size() : size_t(0),
        model_.film.music.empty() ? 0. : double(model_.film.music.front().bpm), model_.film.marks.size());
    detail = line;
    if (!ok && !model_.status.empty()) detail += " status=" + model_.status;
    return ok;
}
}
