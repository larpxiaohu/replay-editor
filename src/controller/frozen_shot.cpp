// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "replay/movies.hpp"
#include "replay/freecam/flight_input.hpp"
#include "xiaohu_mod_api_v3.h"
#include <utility>
#include <algorithm>
#include <cmath>
#include <climits>
#include <iomanip>
#include <locale>
#include <sstream>

namespace replay::controller {
using Action = ui::Action;

std::filesystem::path Modules::frozen_export_directory() const {
    auto root = default_edit_root();
    return root.empty() ? root : movies::exports_directory(root);
}

void Controller::apply_flight_settings(const settings::Values& values) {
    flightLookSens_.store(std::isfinite(values.lookSensitivity)
        ? std::clamp(values.lookSensitivity, 0.1f, 5.0f) : 1.0f);
    flightInvertY_.store(values.invertLookY);
    flightBaseSpeed_.store(std::isfinite(values.flightSpeed)
        ? std::clamp(values.flightSpeed, 0.5f, 50.0f) : 5.0f);
    flightSmoothing_.store(std::isfinite(values.flightSmoothing)
        ? std::clamp(values.flightSmoothing, 0.0f, 2.0f) : 1.0f);
}

void Controller::reset_frozen_shot_state() {
    frozenPreviewing_.store(false);
    frozenPreviewTime_.store(0.0);
    pendingPreviewScrub_.store(-1.0);
    pendingFov_.store(0.f);
    flightSpeedScale_.store(1.0f);
    frozenWorldSpeed_ = 0.f;
    frozenMarkers_.clear();
    nextFrozenMarkerId_ = 0;
    std::atomic_store(&frozenDollyPath_, std::shared_ptr<const FrozenDollyPath>{});
    frozenBannerVisible_ = true;
    frozen_ui_hovered_ = false;
    prevKeyM_ = prevKeyP_ = prevKeyH_ = false;
    prevPadButtons_ = 0;
    padEdgePrimed_ = false;
    hotkeys_.input.set_flight_ui_capture(false, false);
}

void Controller::update_frozen_snapshot() {
    const uint64_t gen = generation_.load();
    auto& f = model_.frozen;
    f.active = gen != 0 && !sceneActive_.load() && !directorActive_.load();
    f.hasTitlePublisher = (viewCapabilities_ & XIAOHU_VIEW_TITLE_PUBLISHER) != 0;
    f.hasPreCull = (viewCapabilities_ & XIAOHU_VIEW_PRE_CULL) != 0;
    f.hudHidden = presentWithoutTitleUi_ != nullptr;
    f.previewing = f.active && frozenPreviewing_.load();
    f.exporting = export_epoch_ != 0 && std::atomic_load(&frozenExport_) != nullptr;
    f.canSaveStill = bool(stillCaptureHook_) || modules_->still_capture_available();
    f.bannerVisible = frozenBannerVisible_;
    f.speedScale = flightSpeedScale_.load();
    f.baseSpeed = flightBaseSpeed_.load();
    f.lookSensitivity = flightLookSens_.load();
    f.invertLookY = flightInvertY_.load();
    f.smoothing = flightSmoothing_.load();
    f.durationSeconds = frozenDurationSeconds_;
    f.previewSeconds = frozenPreviewTime_.load();
    f.canSlow = frozenStep_ != nullptr;
    f.worldSpeed = frozenWorldSpeed_;
    f.markerCount = frozenMarkers_.size();
    if (f.active) {
        std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
        if (lock && sampleGeneration_ == gen) {
            f.fov = flightMarker_.fieldOfView;
            std::copy_n(flightMarker_.position, 3, f.position.begin());
            std::copy_n(flightMarker_.rotationDegrees, 3, f.rotationDegrees.begin());
        }
    }
}

void Controller::poll_frozen_shortcuts() {
    const uint64_t gen = generation_.load();
    if (!gen || sceneActive_.load() || sceneFreecam_.load() || directorActive_.load() || directorFreecam_.load() ||
        visible_ || wants_text_ || export_epoch_) {
        prevKeyM_ = prevKeyP_ = prevKeyH_ = false;
        padEdgePrimed_ = false;
        prevPadButtons_ = 0;
        return;
    }
    const auto keys = hotkeys_.input.flight_keys(gen);
    const bool modHeld = keys[0x11] || keys[0xa2] || keys[0xa3] || keys[0x12] || keys[0xa4] || keys[0xa5];
    const bool keyM = keys['M'] && !modHeld;
    const bool keyV = keys['V'] && !modHeld;
    const bool keyH = keys['H'] && !modHeld;
    if (keyM && !prevKeyM_) submit({Action::frozenAddMarker});
    if (keyV && !prevKeyP_) submit({Action::frozenTogglePreview});
    if (keyH && !prevKeyH_) submit({Action::frozenToggleBanner});
    prevKeyM_ = keyM;
    prevKeyP_ = keyV;
    prevKeyH_ = keyH;

    const auto pad = hotkeys_.input.flight_pad(gen);
    if (!pad.active) {
        padEdgePrimed_ = false;
        prevPadButtons_ = 0;
        return;
    }
    if (!padEdgePrimed_) {
        prevPadButtons_ = pad.buttons;
        padEdgePrimed_ = true;
        return;
    }
    const uint32_t rising = pad.buttons & ~prevPadButtons_, falling = prevPadButtons_ & ~pad.buttons;
    prevPadButtons_ = pad.buttons;
    if (rising & freecam::kPadA) submit({Action::frozenAddMarker});
    if (rising & freecam::kPadB) submit({Action::frozenRemoveMarker});
    if (rising & freecam::kPadX) submit({Action::frozenTogglePreview});
    if (rising & freecam::kPadY) submit({Action::captureStill});
    // View acts when let go by itself; held, it starts View + X and View + Y.
    if (rising & freecam::kPadBack) frozenViewAlone_ = pad.buttons == freecam::kPadBack;
    else if (pad.buttons & ~freecam::kPadBack) frozenViewAlone_ = false;
    if ((falling & freecam::kPadBack) && std::exchange(frozenViewAlone_, false) && !hotkeys_.input.pad_chord_held())
        submit({Action::frozenToggleBanner});
    if (rising & freecam::kPadDpadUp) {
        const float cur = pendingFov_.load() > 0.f ? pendingFov_.load() : model_.frozen.fov;
        pendingFov_.store(std::clamp(cur - 5.0f, freecam::kMarkerFovMin, freecam::kMarkerFovMax));
    }
    if (rising & freecam::kPadDpadDown) {
        const float cur = pendingFov_.load() > 0.f ? pendingFov_.load() : model_.frozen.fov;
        pendingFov_.store(std::clamp(cur + 5.0f, freecam::kMarkerFovMin, freecam::kMarkerFovMax));
    }
    if (rising & freecam::kPadDpadRight) {
        const float next = std::clamp(flightSpeedScale_.load() * 1.25f,
            freecam::kSpeedScaleMin, freecam::kSpeedScaleMax);
        flightSpeedScale_.store(next);
    }
    if (rising & freecam::kPadDpadLeft) {
        const float next = std::clamp(flightSpeedScale_.load() * 0.8f,
            freecam::kSpeedScaleMin, freecam::kSpeedScaleMax);
        flightSpeedScale_.store(next);
    }
}

void Controller::publish_frozen_dolly_path() {
    const size_t count = frozenMarkers_.size();
    for (size_t i = 0; i < count; ++i) {
        frozenMarkers_[i].camera = ui::Camera::free;
        // One curve through all keys at one speed; it starts and stops softly.
        frozenMarkers_[i].blend = ui::Blend::film;
        frozenMarkers_[i].film.emplace().constantSpeed = true;
        frozenMarkers_[i].attach = {};
        frozenMarkers_[i].lookAt = {};
        frozenMarkers_[i].seconds = count <= 1 ? 0.0 :
            frozenDurationSeconds_ * double(i) / double(count - 1);
    }
    if (count < 2) {
        frozenPreviewing_.store(false);
        frozenPreviewTime_.store(0.0);
        std::atomic_store(&frozenDollyPath_, std::shared_ptr<const FrozenDollyPath>{});
        return;
    }
    auto path = std::make_shared<FrozenDollyPath>();
    path->markers = frozenMarkers_;
    path->spline = model_.splineDefaults;
    path->durationSeconds = frozenDurationSeconds_;
    std::atomic_store(&frozenDollyPath_, std::shared_ptr<const FrozenDollyPath>(std::move(path)));
}

bool Controller::frozen_add_marker() {
    const uint64_t gen = generation_.load();
    if (!gen || sceneActive_.load()) {
        model_.status = "Freeze camera must be active to place dolly markers.";
        return false;
    }
    ui::Marker marker{};
    {
        std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
        if (!lock || sampleGeneration_ != gen) {
            model_.status = "Waiting for the frozen camera pose.";
            return false;
        }
        marker = flightMarker_;
    }
    marker.id = ++nextFrozenMarkerId_;
    marker.camera = ui::Camera::free;
    marker.blend = ui::Blend::film;
    marker.attach = {};
    marker.lookAt = {};
    frozenMarkers_.push_back(marker);
    publish_frozen_dolly_path();
    model_.status = "Frozen dolly marker " + std::to_string(frozenMarkers_.size()) + " placed.";
    return true;
}

void Controller::frozen_remove_marker() {
    if (frozenMarkers_.empty()) return;
    frozenMarkers_.pop_back();
    publish_frozen_dolly_path();
    model_.status = "Removed last frozen dolly marker.";
}

void Controller::frozen_clear_markers() {
    frozenMarkers_.clear();
    publish_frozen_dolly_path();
    model_.status = "Cleared frozen dolly markers.";
}

void Controller::frozen_set_duration(double seconds) {
    if (!std::isfinite(seconds)) return;
    frozenDurationSeconds_ = std::clamp(seconds, 0.5, 60.0);
    if (frozenPreviewTime_.load() > frozenDurationSeconds_)
        frozenPreviewTime_.store(0.0);
    publish_frozen_dolly_path();
}

void Controller::frozen_set_world_speed(double speed) {
    if (!std::isfinite(speed) || !frozenStep_) return;
    frozenWorldSpeed_ = 0.f;
    for (const float known : ui::worldSpeeds)
        if (known <= speed + 1e-4) frozenWorldSpeed_ = known;
}

// Called for every view of a film being made, on the title's thread. A new picture of the film
// gets one step of the world, as long as the picture lasts times the speed; the views it takes to
// settle get none, so the film is even however long each of its pictures takes to make. False:
// this view must not be filmed, the world is on its way.
bool Controller::world_stands_at(FrozenExport& job, uint64_t index) {
    if (job.worldSpeed <= 0.f) return true;
    // The title knows no shorter step. What is due and shorter waits for the next picture.
    constexpr double shortest = 1. / 3000., longest = 1. / 30.;
    // Views after the step until everything in the picture is where the step put it.
    constexpr unsigned settles = 2;
    if (job.steppedIndex != index) {
        const double due = job.worldSpeed * job.secondsPerFrame * double(index) - job.worldGone;
        if (due >= shortest - 1e-9) {
            const float step = float(std::min(due, longest));
            const auto answer = frozenStep_(step);
            if (!answer) return false;
            if (answer < 0) {
                job.worldSpeed = 0.f;
                log_host("ReplayEditor: the host refused a step of the frozen world; it stands for the rest of this film.");
                return true;
            }
            job.worldGone += step;
            job.stepWaits = true;
        }
        job.steppedIndex = index;
        if (job.stepWaits) return false;
    }
    if (job.stepWaits) {
        if (!frozenStep_(0.f)) return false;
        job.stepWaits = false;
        job.viewsSince = 0;
    }
    if (job.viewsSince >= settles) return true;
    ++job.viewsSince;
    return false;
}

// Said for every view. While a film with a World speed is made the player goes on with what was
// held when the world stopped (aim, fire, walking, gas): the title gets it from the host, the
// editor sees the pad as it is. Without a word the host lets it go by itself.
void Controller::hold_player(bool hold) {
    if (!frozenHold_ || (!hold && !holdsPlayer_)) return;
    const bool held = frozenHold_(hold ? 1 : 0) == 1;
    if (hold && !holdsPlayer_ && held)
        log_host("ReplayEditor: what the player held when the world stopped stays held while this film is made.");
    holdsPlayer_ = hold;
}

void Controller::frozen_toggle_preview() {
    if (frozenPreviewing_.load()) {
        frozenPreviewing_.store(false);
        model_.status = "Dolly preview stopped.";
        return;
    }
    if (frozenMarkers_.size() < 2) {
        model_.status = "Place at least 2 dolly markers to preview.";
        return;
    }
    publish_frozen_dolly_path();
    frozenPreviewTime_.store(0.0);
    pendingPreviewScrub_.store(0.0);
    frozenPreviewing_.store(true);
    model_.status = "Previewing frozen dolly.";
}

void Controller::frozen_scrub_preview(double seconds) {
    if (!std::isfinite(seconds) || frozenMarkers_.size() < 2) return;
    const double clamped = std::clamp(seconds, 0.0, frozenDurationSeconds_);
    frozenPreviewTime_.store(clamped);
    pendingPreviewScrub_.store(clamped);
}

bool Controller::export_frozen_dolly() {
    if (export_epoch_) {
        model_.status = "Export already running.";
        return false;
    }
    if (!session_ || !exporter_) {
        model_.status = "Export requires a verified local session and host submission notifications.";
        return false;
    }
    const uint64_t gen = generation_.load();
    // The cameras of 3D Replay and the Director fly, too. Without a frozen world there is no picture
    // for this film: it never ended, and kept the scene it was started in.
    if (!gen || !frozenEpoch_.load() || sceneActive_.load() || directorActive_.load()) {
        model_.status = "Freeze camera must be active to export a frozen dolly.";
        return false;
    }
    if (frozenMarkers_.size() < 2) {
        model_.status = "Place at least 2 dolly markers before exporting.";
        return false;
    }
    const auto outputDir = modules_->frozen_export_directory();
    if (!outputDir.is_absolute()) {
        model_.status = "Export requires an absolute output directory.";
        return false;
    }
    frozenPreviewing_.store(false);
    publish_frozen_dolly_path();

    ExportPlan plan;
    plan.preset = model_.exportPreset;
    auto& settings = plan.settings;
    settings = modules_->exportDefaults;
    const auto presetFps = exporting::presets.at(static_cast<size_t>(plan.preset)).fps;
    if (presetFps) {
        settings.fpsNumerator = presetFps;
        settings.fpsDenominator = 1;
    }
    if (!settings.fpsNumerator) settings.fpsNumerator = 60;
    if (!settings.fpsDenominator) settings.fpsDenominator = 1;
    const uint64_t duration_us = static_cast<uint64_t>(std::llround(frozenDurationSeconds_ * 1000000.0));
    const uint64_t seconds = duration_us / 1000000;
    const uint64_t remainder = duration_us % 1000000;
    settings.frames = std::max<uint64_t>(2,
        seconds * settings.fpsNumerator + (remainder * settings.fpsNumerator + 999999) / 1000000);
    exporting::applyShutter(settings);
    settings.cropSideBars = true;
    settings.openPictures = {};
    if (settings.ffmpeg.empty()) settings.ffmpeg = modules_->frozen_export_ffmpeg();
    settings.audioWav.clear();
    settings.grade = model_.exportGrade;

    settings.output = exporting::exportFile(outputDir, L"FrozenShot", settings.codec);
    plan.createOutputDirectory = true;

    auto job = std::make_shared<FrozenExport>();
    job->generation = gen;
    job->markers = frozenMarkers_;
    job->spline = model_.splineDefaults;
    job->start = 0.0;
    job->secondsPerFrame = double(settings.fpsDenominator) / settings.fpsNumerator;
    job->worldSpeed = frozenStep_ ? frozenWorldSpeed_ : 0.f;
    if (job->worldSpeed > 0.f)
        log_host("ReplayEditor: the world goes on at " + std::to_string(std::lround(job->worldSpeed * 100)) +
                 " % while this film is made.");
    const auto valid = [this, job, epoch = session_] {
        return epoch_ && epoch_() == epoch && generation_.load() == job->generation;
    };
    plan.clock = {valid, [valid, job](unsigned, unsigned) {
        if (!valid()) return false;
        ++job->index;
        return true;
    }, [] {}};

    const auto plannedOutput = settings.output;
    std::atomic_store(&frozenExport_, job);
    if (exporter_->start(std::move(plan))) {
        export_uses_pictures_ = false;
        export_progress_.reset();
        export_epoch_ = session_;
        exportOutput_ = plannedOutput;
        model_.status = "Starting frozen dolly export.";
        return true;
    }
    std::atomic_store(&frozenExport_, std::shared_ptr<FrozenExport>{});
    model_.status = "Export worker is busy.";
    return false;
}

bool Controller::dispatch_frozen_action(const ui::Command& cmd) {
    switch (cmd.action) {
    case Action::frozenAddMarker:
        frozen_add_marker();
        return true;
    case Action::frozenRemoveMarker:
        frozen_remove_marker();
        return true;
    case Action::frozenClearMarkers:
        frozen_clear_markers();
        return true;
    case Action::frozenTogglePreview:
        frozen_toggle_preview();
        return true;
    case Action::frozenScrubPreview:
        frozen_scrub_preview(cmd.value);
        return true;
    case Action::frozenExportDolly:
        export_frozen_dolly();
        return true;
    case Action::frozenSetDuration:
        frozen_set_duration(cmd.value);
        return true;
    case Action::frozenSetWorldSpeed:
        frozen_set_world_speed(cmd.value);
        return true;
    case Action::frozenSetSpeedScale:
        if (std::isfinite(cmd.value)) {
            flightSpeedScale_.store(std::clamp(float(cmd.value),
                freecam::kSpeedScaleMin, freecam::kSpeedScaleMax));
        }
        return true;
    case Action::frozenSetFov:
        if (std::isfinite(cmd.value)) {
            pendingFov_.store(std::clamp(float(cmd.value),
                freecam::kMarkerFovMin, freecam::kMarkerFovMax));
        }
        return true;
    case Action::frozenSetSensitivity:
        if (std::isfinite(cmd.value)) {
            const float sens = std::clamp(float(cmd.value), 0.1f, 5.0f);
            flightLookSens_.store(sens);
            activeSettings_.lookSensitivity = sens;
            draft_.lookSensitivity = sens;
            keepSettings_ = true;
        }
        return true;
    case Action::frozenSetInvertY: {
        const bool inv = cmd.value != 0.0;
        flightInvertY_.store(inv);
        activeSettings_.invertLookY = inv;
        draft_.invertLookY = inv;
        keepSettings_ = true;
        return true;
    }
    case Action::frozenSetSmoothing:
        if (std::isfinite(cmd.value)) {
            const float smooth = std::clamp(float(cmd.value), 0.0f, 2.0f);
            flightSmoothing_.store(smooth);
            activeSettings_.flightSmoothing = smooth;
            draft_.flightSmoothing = smooth;
            keepSettings_ = true;
        }
        return true;
    case Action::frozenToggleBanner:
        frozenBannerVisible_ = !frozenBannerVisible_;
        return true;
    case Action::captureStill:
        stillCapturePending_ = true;
        return true;
    default:
        return false;
    }
}

bool Controller::run_frozen_script_command(const CameraTestCommand& cmd, uint64_t, std::string& detail) {
    auto fmt = [](double value) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::fixed << std::setprecision(2) << value;
        return out.str();
    };
    switch (cmd.kind) {
    case CameraTestCommand::look:
        if (scriptGeneration_ && scriptGeneration_ == generation_.load()) {
            scriptMoveEnd_.store(scriptCursor_);
            detail = " dyaw=" + fmt(cmd.delta[0]) + " dpitch=" + fmt(cmd.delta[1]);
            log_script("TEST look ok" + detail);
            return true;
        }
        return false;
    case CameraTestCommand::dolly_add:
        if (frozen_add_marker()) {
            const auto& m = frozenMarkers_.back();
            detail = " count=" + std::to_string(frozenMarkers_.size()) +
                " pos=" + fmt(m.position[0]) + "," + fmt(m.position[1]) + "," + fmt(m.position[2]) +
                " fov=" + fmt(m.fieldOfView);
            log_script("TEST dolly add ok" + detail);
            return true;
        }
        detail = " status=" + model_.status;
        return false;
    case CameraTestCommand::dolly_world:
        frozen_set_world_speed(cmd.delta[0] / 100.);
        detail = " percent=" + fmt(frozenWorldSpeed_ * 100) + " host=" + (frozenStep_ ? "1" : "0");
        log_script("TEST dolly world" + detail);
        return frozenStep_ && std::fabs(frozenWorldSpeed_ * 100 - cmd.delta[0]) < .01;
    case CameraTestCommand::dolly_length:
        frozen_set_duration(cmd.delta[0]);
        detail = " seconds=" + fmt(frozenDurationSeconds_);
        return true;
    case CameraTestCommand::dolly_export:
        if (export_frozen_dolly()) {
            detail = " markers=" + std::to_string(frozenMarkers_.size());
            if (!exportOutput_.empty()) detail += " output=" + exportOutput_.u8string();
            log_script("TEST dolly export ok" + detail);
            return true;
        }
        detail = " status=" + model_.status;
        return false;
    default:
        return false;
    }
}

} // namespace replay::controller
