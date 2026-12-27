// SPDX-License-Identifier: GPL-3.0-only
// The player's way through a clip: into it, fly, set camera keys, look at the
// shot and back, without the editor's window in between.
#include "controller.hpp"
#include "editing.hpp"
#include "recorded_targets.hpp"
#include "replay/freecam/flight_input.hpp"
#include "replay_editor/first_run.hpp"
#include "replay_editor/i18n.hpp"
#include "replay/v4_scene_host.hpp"
#include "replay/director_runtime.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace replay::controller {
using Action = ui::Action;
namespace guide = replay_editor::first_run;

void Controller::toast(std::string text, uint64_t seconds) {
    toast_ = std::move(text);
    toastUntil_ = now_ + seconds * 1000000;
}

void Controller::say(const std::string& status) {
    if (status.empty()) return;
    auto words = guide::spoken(status, [&](const char* key, const char* english) { return label(key, english); });
    if (!words.empty()) toast(std::move(words), 5);
}

void Controller::keep_settings() {
    if (!keepSettings_ || settingsPath_.empty() || settingsWrite_.valid()) return;
    keepSettings_ = false;
    quietSettings_ = true;
    // What is in use, not what is half typed on the settings page.
    settingsWrite_ = std::async(std::launch::async, settings::save, settingsPath_, activeSettings_);
}

void Controller::update_first_use(uint64_t previousSession) {
    model_.padInUse = hotkeys_.input.pad_in_use();
    if (model_.recording) {
        if (!recordingSince_) {
            recordingSince_ = now_;
            model_.exportedOnce = false;
        }
        model_.recordingSeconds = double(now_ - std::min(now_, recordingSince_)) * 1e-6;
    } else {
        recordingSince_ = 0;
        model_.recordingSeconds = 0;
    }
    if (saving_ && now_ > savingUntil_) saving_ = false;
    model_.saving = saving_;
    if (model_.activeClip != firstUseClip_) {
        firstUseClip_ = model_.activeClip;
        model_.shotPlayed = false;
        if (firstUseClip_) model_.exportedOnce = false;
    }
    // At the first three starts, unless a video is out or the guide was closed before.
    if (session_ && !previousSession && !greeted_ && !settingsPath_.empty() && !activeSettings_.guideDone &&
        activeSettings_.greetings < 3) {
        greeted_ = true;
        draft_.greetings = ++activeSettings_.greetings;
        keepSettings_ = true;
        toast(guide::fill(label("guide.greeting", "Camera suite: {record} records what you play, {open} opens the editor."),
                          model_.padInUse ? guide::Device::pad : guide::Device::keyboard,
                          activeSettings_.bindings), 6);
    }
    if (leaveAfterExport_ && !export_epoch_) {
        leaveAfterExport_ = false;
        if (!visible_ && sceneActive_.load()) exit_scene_replay();
        if (!visible_ && directorActive_.load()) director_teardown();
    }
    if (directorWindowBack_ && !model_.recording && !directorFreecam_.load() && !sceneFreecam_.load() && !filmOn_) {
        directorWindowBack_ = false;
        if (!visible_ && (directorActive_.load() || sceneActive_.load())) visible(true);
    }
    // The game may be closed at any moment and gives us no word before. So what
    // was changed goes to the disk after fifteen quiet seconds, and after a minute
    // however busy the player is, but not while a clip is filmed, played or recorded:
    // writing a long clip takes seconds, and playing would stand still for them.
    if (!model_.unsavedEdits) unsavedSinceUs_ = 0;
    else if (!unsavedSinceUs_) unsavedSinceUs_ = now_;
    const bool quiet = now_ - std::min(now_, lastEditUs_) > 15000000;
    const bool overdue = unsavedSinceUs_ && now_ - std::min(now_, unsavedSinceUs_) > 60000000;
    if (model_.unsavedEdits && editing_ && !export_epoch_ && !model_.playing && !model_.recording && (quiet || overdue)) {
        lastEditUs_ = unsavedSinceUs_ = now_;
        submit({Action::saveEdits});
    }
    if (shotPreview_.load() && !filmOn_) {
        if (!sceneFreecam_.load() || !sceneActive_.load()) stop_shot();
        else if (model_.playing) shotStarted_ = true;
        // The end of the shot. A start that never came counts as one, too.
        else if (shotStarted_ || now_ > shotUntil_) stop_shot();
    }
    model_.shotPreview = shotPreview_.load();
}

bool Controller::fly_camera() {
    if (!sceneActive_.load() && !enter_scene_replay()) return false;
    if (!sceneFreecam_.load()) toggle_freeze();
    if (!sceneFreecam_.load()) return false;
    leaveAfterExport_ = false;
    directorWindowBack_ = true;
    visible(false);
    return true;
}

void Controller::hint_way_back() {
    toast(guide::fill("{open}", model_.padInUse ? guide::Device::pad : guide::Device::keyboard,
                      activeSettings_.bindings) + ": " + label("help.fly.editor", "Back to the editor"), 3);
}

void Controller::leave_editor(bool toTheGame) {
    if (filmOn_) stop_film(false); // its end would open the window again
    // A clip or film that played on would hold the game's camera and sound. Said even when it
    // seems to stand: a Play pressed just before may not have come back from the worker yet.
    bool ignored = true;
    if (toTheGame && model_.activeClip) edit_now({Action::togglePlayback, 0, 0, -1.}, ignored);
    if (toTheGame && model_.moviePlaying && editing_) {
        ui::Command stop{Action::closeMovie};
        editing_->edit(stop, model_);
    }
    if (editing_ && (model_.activeClip || model_.activeProject)) {
        ui::Command keep{Action::saveEdits};
        editing_->edit(keep, model_);
    }
    visible(false);
    // Closing the window means going back to play. A clip or a Director's scene left standing
    // around the player with no window to leave it by would be a trap, and while one is on the
    // game cannot save. A take or a flight in the Director's scene goes on; the window comes
    // back behind it (update_first_use).
    const bool director = directorActive_.load();
    const bool scene = sceneActive_.load();
    directorWindowBack_ = (director && (!toTheGame || model_.recording)) || (scene && !toTheGame);
    if (toTheGame && !export_epoch_) resumeNative_.store(true); // the game has its camera from this picture on
    if (!toTheGame || directorWindowBack_ || (!director && !scene)) return;
    if (export_epoch_) leaveAfterExport_ = true; // the film needs the scene until it is written
    else if (director) director_teardown();
    else exit_scene_replay();
}

void Controller::edit_now(ui::Command command, bool& editsCurrent) {
    command.clip = model_.activeClip;
    command.project = model_.activeProject;
    command.segment = model_.activeSegment;
    resumeNative_.store(false);
    modules_->edit(command, model_);
    if (editing_) { editing_->edit(command, model_); editsCurrent = false; }
    lastEditUs_ = now_;
}

void Controller::set_scene_key() {
    if (filmOn_) return;
    if (!sceneFreecam_.load() || !generation_.load() || !model_.activeClip || export_epoch_) return;
    if (shotPreview_.load()) { stop_shot(); return; }
    ui::Marker key{};
    {
        // Held for a copy by the camera thread. Dropping a key press because of
        // that would look like a broken button.
        std::lock_guard lock(frozenSampleMutex_);
        if (sampleGeneration_ != generation_.load()) {
            model_.status = "Waiting for the free camera pose.";
            say(model_.status);
            return;
        }
        key = flightMarker_;
    }
    key.camera = ui::Camera::free;
    key.blend = ui::Blend::film;
    key.film.emplace();
    const double now = model_.playheadSeconds;
    bool ignored = true;
    const ui::Marker* same = nullptr;
    for (const auto& m : model_.markers)
        if (std::abs(m.seconds - now) <= guide::same_key_seconds) same = &m;
    std::size_t number = 0;
    if (same) {
        auto updated = *same;
        // A key that rides on somebody keeps riding.
        SceneTrackResolver resolver(sceneTrack_.get(), {}, &lastValidTargetTransforms_);
        if (!replay_editor::markers::take_view(updated, key.position, key.rotationDegrees, key.fieldOfView,
                                               resolver.scene(now), now)) {
            say("Waiting for the free camera pose.");
            return;
        }
        for (const auto& m : model_.markers) {
            if (m.camera != ui::Camera::recorded || m.id == same->id) ++number;
            if (m.id == same->id) break;
        }
        edit_now({Action::changeMarker, 0, same->id, 0., updated}, ignored);
    } else {
        number = cameraKeyCount(model_) + 1;
        edit_now({Action::addMarker, 0, 0, now, key}, ignored);
    }
    // In a project the clip must also be exported the way it was flown.
    for (const auto& segment : model_.segments)
        if (model_.activeSegment && segment.id == model_.activeSegment && !segment.useSceneReplay)
            edit_now({Action::setSegmentMode, 0, 0, 1.}, ignored);
    const int tenths = static_cast<int>(std::lround(std::clamp(now, 0., 35999.) * 10.));
    char at[24];
    std::snprintf(at, sizeof(at), "%d:%02d.%d", tenths / 600, tenths / 10 % 60, tenths % 10);
    toast(i18n::Format(label(same ? "fly.key_changed" : "fly.key_set",
                             same ? "Camera key {n} at {at} changed" : "Camera key {n} set at {at}"),
                       {{"n", std::to_string(number)}, {"at", at}}), 3);
}

void Controller::jump_scene(double seconds) {
    if (filmOn_) {
        submit({Action::seekFilm, 0, 0, std::clamp(model_.film.seconds + seconds, 0., model_.film.length)});
        return;
    }
    if (!sceneActive_.load() || !model_.activeClip || export_epoch_) return;
    if (shotPreview_.load()) stop_shot();
    bool ignored = true;
    if (model_.playing) edit_now({Action::togglePlayback, 0, 0, -1.}, ignored);
    double end = model_.trimEndSeconds;
    if (end < 0.)
        for (const auto& clip : model_.clips)
            if (clip.id == model_.activeClip) end = clip.durationSeconds;
    const double to = guide::step_time(model_.playheadSeconds, seconds, model_.trimStartSeconds, end);
    model_.playheadSeconds = to; // two quick presses add up
    edit_now({Action::seek, 0, 0, to}, ignored);
}

void Controller::play_shot() {
    if (filmOn_) { stop_film(true); return; }
    if (shotPreview_.load()) { stop_shot(); return; }
    if (export_epoch_) { say("Export already running."); return; }
    // No shot yet: whoever flies in the clip wants to see it move. With the pad nothing else plays it.
    if (!cameraKeyCount(model_) && sceneFreecam_.load() && model_.activeClip) {
        bool ignored = true;
        edit_now({Action::togglePlayback, 0, 0, model_.playing ? -1. : 1.}, ignored);
        return;
    }
    if (!cameraKeyCount(model_)) {
        toast(guide::fill(label("fly.no_keys", "Set a camera key first: {key}"),
                          model_.padInUse ? guide::Device::pad : guide::Device::keyboard, activeSettings_.bindings));
        return;
    }
    if (!fly_camera()) return;
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneFocusPose_.reset();
    }
    bool ignored = true;
    edit_now({Action::seek, 0, 0, model_.trimStartSeconds}, ignored);
    edit_now({Action::togglePlayback, 0, 0, 1.}, ignored);
    shotStarted_ = false;
    shotUntil_ = now_ + 3000000;
    shotPreview_.store(true);
    model_.shotPlayed = true;
}

void Controller::stop_shot() {
    if (filmOn_) { stop_film(false); return; }
    if (!shotPreview_.exchange(false)) return;
    shotStarted_ = false;
    bool ignored = true;
    if (model_.playing && model_.activeClip) edit_now({Action::togglePlayback, 0, 0, -1.}, ignored);
    // The mouse was moved while the shot played. That is not a look around.
    if (sceneFreecam_.load() && generation_.load()) hotkeys_.input.capture_flight(generation_.load());
}

void Controller::poll_scene_shortcuts() {
    const uint64_t gen = generation_.load();
    if (!gen || !sceneFreecam_.load() || visible_ || wants_text_ || export_epoch_) {
        std::fill(std::begin(scenePrev_), std::end(scenePrev_), false);
        scenePadPrimed_ = sceneViewAlone_ = false;
        scenePadPrev_ = 0;
        return;
    }
    const auto keys = hotkeys_.input.flight_keys(gen);
    const bool ctrl = keys[0x11] || keys[0xa2] || keys[0xa3];
    const bool alt = keys[0x12] || keys[0xa4] || keys[0xa5];
    const bool shift = keys[0x10] || keys[0xa0] || keys[0xa1];
    const bool now[6] = {keys['M'] && !alt, keys['V'] && !alt, keys[0x25] && !alt, keys[0x27] && !alt,
                         keys['Z'] && ctrl && !alt, keys['Y'] && ctrl && !alt};
    const auto pressed = [&](int i) { return now[i] && !scenePrev_[i]; };
    const double step = shift ? 5. : 1.;
    if (pressed(0)) submit({Action::sceneSetKey});
    if (pressed(1)) submit({Action::scenePlayShot});
    if (pressed(2)) submit({Action::sceneJump, 0, 0, -step});
    if (pressed(3)) submit({Action::sceneJump, 0, 0, step});
    const auto edit = [&](Action action) {
        submit({action, model_.activeClip, 0, 0., {}, model_.activeProject, model_.activeSegment});
    };
    if (pressed(4) && model_.canUndo) edit(Action::undoEdit);
    if (pressed(5) && model_.canRedo) edit(Action::redoEdit);
    std::copy(std::begin(now), std::end(now), std::begin(scenePrev_));

    const auto pad = hotkeys_.input.flight_pad(gen);
    if (!pad.active) { scenePadPrimed_ = sceneViewAlone_ = false; scenePadPrev_ = 0; return; }
    if (!scenePadPrimed_) { scenePadPrimed_ = true; scenePadPrev_ = pad.buttons; return; }
    const uint32_t rising = pad.buttons & ~scenePadPrev_, falling = scenePadPrev_ & ~pad.buttons;
    scenePadPrev_ = pad.buttons;
    if (rising & freecam::kPadA) submit({Action::sceneSetKey});
    if (rising & freecam::kPadX) submit({Action::scenePlayShot});
    if (rising & freecam::kPadY) submit({Action::captureStill});
    if ((rising & freecam::kPadB) && model_.canUndo) edit(Action::undoEdit);
    if (rising & freecam::kPadDpadLeft) submit({Action::sceneJump, 0, 0, -1.});
    if (rising & freecam::kPadDpadRight) submit({Action::sceneJump, 0, 0, 1.});
    // View acts when it is let go by itself: held, it starts the chords.
    if (rising & freecam::kPadBack) sceneViewAlone_ = pad.buttons == freecam::kPadBack;
    else if (pad.buttons & ~freecam::kPadBack) sceneViewAlone_ = false;
    if ((falling & freecam::kPadBack) && sceneViewAlone_) {
        sceneViewAlone_ = false;
        if (!hotkeys_.input.pad_chord_held()) submit({Action::toggleEditor});
    }
}

// In the Director's scene the flight had no key of its own: every actor meant a way through the
// window, and with the pad nothing but View + Y led anywhere.
void Controller::poll_director_shortcuts() {
    const uint64_t gen = generation_.load();
    if (!gen || !directorFreecam_.load() || visible_ || wants_text_ || export_epoch_) {
        directorPlacePrev_ = directorPadPrimed_ = directorViewAlone_ = false;
        directorPadPrev_ = 0;
        return;
    }
    const auto place = [&] {
        const auto& actors = model_.director.actors;
        if (actors.empty()) return;
        const auto* chosen = &actors.front();
        for (const auto& a : actors) if (a.id == model_.director.selectedActor) chosen = &a;
        ui::Command c{Action::directorPlaceActorAtCamera};
        c.actor = chosen->id;
        editor_.placeAsSet(c);
        submit(c);
        toast(std::string(label("director.place_at_camera", "Place at Free Camera")) + ": " + chosen->name, 2);
    };
    const auto keys = hotkeys_.input.flight_keys(gen);
    const bool key = keys['M'] && !keys[0x11] && !keys[0xa2] && !keys[0xa3] && !keys[0x12] && !keys[0xa4] && !keys[0xa5];
    if (key && !directorPlacePrev_) place();
    directorPlacePrev_ = key;
    const auto pad = hotkeys_.input.flight_pad(gen);
    if (!pad.active) { directorPadPrimed_ = directorViewAlone_ = false; directorPadPrev_ = 0; return; }
    if (!directorPadPrimed_) { directorPadPrimed_ = true; directorPadPrev_ = pad.buttons; return; }
    const uint32_t rising = pad.buttons & ~directorPadPrev_, falling = directorPadPrev_ & ~pad.buttons;
    directorPadPrev_ = pad.buttons;
    if (rising & freecam::kPadA) place();
    if (rising & freecam::kPadY) submit({Action::captureStill});
    if (rising & freecam::kPadBack) directorViewAlone_ = pad.buttons == freecam::kPadBack;
    else if (pad.buttons & ~freecam::kPadBack) directorViewAlone_ = false;
    if ((falling & freecam::kPadBack) && std::exchange(directorViewAlone_, false) && !hotkeys_.input.pad_chord_held())
        submit({Action::toggleEditor});
}

bool Controller::run_first_use_step(const CameraTestCommand& cmd, std::string& detail) {
    const bool wasFlying = sceneFreecam_.load(), wasPlaying = shotPreview_.load();
    bool ok = true;
    if (cmd.text == "fly") {
        ok = fly_camera();
        if (ok) scriptGeneration_ = generation_.load();
    }
    else if (cmd.text == "key") { ok = wasFlying && !wasPlaying; set_scene_key(); }
    else if (cmd.text == "jump") { ok = sceneActive_.load(); jump_scene(cmd.value); }
    else if (cmd.text == "play") { play_shot(); ok = wasPlaying != shotPreview_.load(); }
    else if (cmd.text == "leave") { leave_editor(true); ok = !visible_ && !sceneActive_.load() && (!directorActive_.load() || model_.recording); }
    // The keys are those the worker has handed back, so ask for them a few frames later.
    detail = " do=" + cmd.text + " keys=" + std::to_string(cameraKeyCount(model_)) +
        " step=" + std::to_string(static_cast<int>(ui::guideStep(model_))) +
        " playhead=" + std::to_string(model_.playheadSeconds) +
        " in3d=" + (sceneActive_.load() ? "1" : "0") + " flying=" + (sceneFreecam_.load() ? "1" : "0") +
        " shot=" + (shotPreview_.load() ? "1" : "0") + " visible=" + (visible_ ? "1" : "0");
    if (!ok && !model_.status.empty()) detail += " status=" + model_.status;
    return ok;
}

bool Controller::dispatch_first_use(const ui::Command& cmd, bool& editsCurrent) {
    switch (cmd.action) {
    case Action::flyCamera:
        if (model_.playing) edit_now({Action::togglePlayback, 0, 0, -1.}, editsCurrent);
        fly_camera();
        break;
    case Action::sceneSetKey: set_scene_key(); if (editing_) editsCurrent = false; break;
    case Action::sceneJump: jump_scene(cmd.value); if (editing_) editsCurrent = false; break;
    case Action::scenePlayShot: play_shot(); if (editing_) editsCurrent = false; break;
    case Action::toggleGuide:
        model_.guideVisible = !model_.guideVisible;
        activeSettings_.guideDone = draft_.guideDone = !model_.guideVisible;
        keepSettings_ = true;
        break;
    case Action::saveEdits:
        if (editing_) { editing_->edit(cmd, model_); editsCurrent = false; }
        break;
    default: return false;
    }
    return true;
}
}
