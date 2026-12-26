// SPDX-License-Identifier: GPL-3.0-only
// What the picture gets on its way to the player and into a film: depth of field at the focus
// of the camera path, and (for the player only, the encoder does it for the film) the look.
#include "controller.hpp"
#include "recorded_targets.hpp"
#include "replay/clip_world.hpp"
#include "replay/director_runtime.hpp"
#include "xiaohu_present_v2.h"
#include <algorithm>
#include <cmath>

namespace replay::controller {
namespace {
// Presents without a depth picture before the wish is given up as "this game gives none".
constexpr unsigned depth_patience = 90;
bool blurs(const std::vector<ui::Marker>& markers) {
    return std::any_of(markers.begin(), markers.end(), [](const ui::Marker& m) { return m.blurPercent > .05f; });
}
const ui::Marker* active_marker(const std::vector<ui::Marker>& markers, double seconds) {
    const ui::Marker* found = markers.empty() ? nullptr : &markers.front();
    for (const auto& m : markers) if (m.seconds <= seconds) found = &m;
    return found;
}
}

std::optional<world::Clock> Controller::first_clock(const tracks::SceneTrack* track) {
    tracks::Frame first;
    if (!track || track->empty() || !track->sample_at(0, first)) return {};
    return first.world.clock;
}

Controller::ViewFocus Controller::focus_of(const replay_editor::markers::Sample& sample,
                                           const std::vector<ui::Marker>& markers, double seconds) {
    ViewFocus out;
    out.metres = sample.focusMeters;
    out.percent = sample.blurPercent;
    // The focus lies in the middle of a body. Its face must not be soft for that.
    const auto* m = active_marker(markers, seconds);
    if (m && m->focusMeters <= 0) out.sharp = .35f;
    return out;
}

void Controller::note_view_focus(uint64_t frame, ViewFocus focus) {
    focus.frame = frame;
    std::lock_guard lock(focusMutex_);
    viewFocus_[frame % viewFocus_.size()] = focus;
}

void Controller::note_live_focus(uint64_t frame, const freecam::camera::Pose& pose) {
    std::lock_guard lock(focusMutex_);
    auto focus = liveFocus_;
    if (focus.percent > 0 && focus.follows) {
        const float x = focus.point[0] - pose.position[0], y = focus.point[1] - pose.position[1],
            z = focus.point[2] - pose.position[2];
        focus.metres = std::max(.1f, std::sqrt(x*x + y*y + z*z));
    }
    focus.frame = frame;
    viewFocus_[frame % viewFocus_.size()] = focus;
}

void Controller::store_live_focus(const std::optional<replay_editor::markers::Sample>& sample) {
    ViewFocus focus;
    if (sample && sceneActive_.load() && sample->blurPercent > .05f) {
        const double now = model_.playheadSeconds;
        focus = focus_of(*sample, model_.markers, now);
        // While the player flies, the focus stays on the subject and not at the path's distance.
        const auto* m = active_marker(model_.markers, now);
        if (m && m->focusMeters <= 0) {
            const auto subject = m->film && m->film->focusOn.entity ? m->film->focusOn
                : m->lookAt.entity ? m->lookAt : m->attach;
            SceneTrackResolver resolver(sceneTrack_.get());
            if (const auto at = resolver.resolve_target(subject, now)) {
                focus.follows = true;
                focus.point = {at->position.x, at->position.y, at->position.z};
            }
        }
    }
    std::lock_guard lock(focusMutex_);
    liveFocus_ = focus;
}

void Controller::picture_focus(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE color) {
    lookPass_.begin();
    pictureFlags_ = 0;
    focusWanted_ = focusDrawn_ = filmGraded_ = false;
    const auto sceneFilm = std::atomic_load(&sceneExport_);
    const auto frozenFilm = std::atomic_load(&frozenExport_);
    const bool film = export_epoch_ && (sceneFilm || frozenFilm);
    bool ahead = false;
    if (sceneActive_.load()) ahead = blurs(model_.markers);
    if (sceneFilm) for (const auto& seg : sceneFilm->segments) ahead = ahead || (seg.is3d && blurs(seg.markers));
    if (frozenFilm) ahead = ahead || blurs(frozenFilm->markers);
    else if (model_.frozen.active) ahead = ahead || blurs(frozenMarkers_);
    if (!ahead) { depthAsked_ = 0; model_.depthMissing = false; return; }
    // Asked for as long as any key blurs: the first blurred frame then has its depth.
    pictureFlags_ |= XIAOHU_PICTURE_DEPTH;
    const auto frame = overlay::host_frame(p, color);
    lookPass_.warm(frame);
    ViewFocus view;
    {
        std::lock_guard lock(focusMutex_);
        const auto& noted = viewFocus_[p.frame % viewFocus_.size()];
        if (noted.frame == p.frame) view = noted;
    }
    if (!(view.percent > .05f)) return;
    focusWanted_ = true;
    pictureFlags_ |= XIAOHU_PICTURE_CHANGED;
    const auto* more = overlay_.present_v2();
    if (!picturePass_ || !more || more->size < sizeof(XiaohuPresentV2)) { model_.depthMissing = true; return; }
    if (!more->depth) {
        if (++depthAsked_ >= depth_patience) model_.depthMissing = true;
        return;
    }
    const fx::DepthPicture depth{static_cast<ID3D12Resource*>(more->depth), more->depth_width, more->depth_height,
        more->depth_near, more->depth_far, more->vertical_fov, (more->depth_flags & 1) != 0};
    const double aspect = more->picture_width && more->picture_height
        ? double(more->picture_width) / more->picture_height : 0;
    const auto hr = lookPass_.focus(frame, depth, {view.metres, view.percent, view.sharp}, aspect, film);
    if (hr == S_OK) {
        focusDrawn_ = true;
        depthAsked_ = 0;
        model_.depthMissing = false;
        if (!focusLogged_) {
            focusLogged_ = true;
            log_host("ReplayEditor depth of field: first picture, focus=" + std::to_string(view.metres) +
                     " m blur=" + std::to_string(view.percent) + " % depth=" + std::to_string(depth.width) + "x" +
                     std::to_string(depth.height) + " near=" + std::to_string(depth.nearMetres) +
                     " far=" + std::to_string(depth.farMetres) + " inverted=" + (depth.inverted ? "1" : "0"));
        }
    } else if (FAILED(hr) && hr != E_PENDING) {
        model_.depthMissing = true;
        if (!focusFailLogged_) {
            focusFailLogged_ = true;
            log_host("ReplayEditor depth of field: left out, error " + std::to_string(static_cast<unsigned long>(hr)) +
                     " depth format=" + std::to_string(static_cast<unsigned>(depth.resource->GetDesc().Format)));
        }
    }
}

// The scene stands still until its frame is taken, so a film can wait for the depth picture.
bool Controller::film_focus_ready() const { return !focusWanted_ || focusDrawn_ || model_.depthMissing; }

double Controller::picture_aspect() const {
    const auto* more = overlay_.present_v2();
    return more && more->size >= sizeof(XiaohuPresentV2) && more->picture_width && more->picture_height
        ? double(more->picture_width) / more->picture_height : 0;
}

bool Controller::film_is_hdr() const {
    const auto codec = modules_->exportDefaults.codec;
    return model_.exportPreset == exporting::Preset::hevcHdr10 || model_.exportPreset == exporting::Preset::av1Hdr10 ||
        (model_.exportPreset == exporting::Preset::original &&
         (codec == exporting::Codec::HevcHdr10Cpu || codec == exporting::Codec::Av1Hdr10Cpu));
}

overlay::Visible Controller::film_part(double width, double height) const {
    const auto& preset = exporting::presets.at(static_cast<size_t>(model_.exportPreset));
    return overlay::visible_part(width, height, picture_aspect(),
        preset.width && preset.height ? double(preset.width) / preset.height : 0,
        exporting::barAspect(modules_->exportDefaults.letterbox));
}

void Controller::grade_under_titles(ExportPlan& plan, bool pictureTitles) {
    plan.pictureAspect = plan.settings.pictureAspect = picture_aspect();
    const bool titles = !plan.composition.text.empty() || !plan.composition.transitions.empty();
    if ((!titles && !pictureTitles) || film_is_hdr() || !fx::gradeNeedsLut(plan.settings.grade)) return;
    // One film has one order: with a title anywhere in it, every frame comes graded.
    plan.settings.framesGraded = true;
    fx::LiveLook want;
    want.grade = plan.settings.grade;
    want.grade.vignette = 0;
    want.outside = 1;
    plan.beforeTitles = [this, want, aspect = plan.pictureAspect](const overlay::Frame& frame) -> HRESULT {
        const auto hr = lookPass_.look(frame, want, aspect, true);
        if (hr == S_FALSE) return E_PENDING;
        if (hr == S_OK) filmGraded_ = true;
        return hr;
    };
}

void Controller::picture_look(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE color, bool colours) {
    const bool film = export_epoch_ && !export_uses_pictures_;
    const bool clip = model_.activeClip && (visible_ || model_.playing || sceneActive_.load());
    if (model_.liveLook && !(visible_ && model_.activeMovie) && (clip || film || model_.frozen.active)) {
        const auto& made = modules_->exportDefaults;
        const auto& preset = exporting::presets.at(static_cast<size_t>(model_.exportPreset));
        fx::LiveLook want;
        const double bars = exporting::barAspect(made.letterbox);
        if (!colours) want.barAspect = bars;
        else if (!film_is_hdr()) { // Looks and grain are made for SDR films only.
            // With bars to come, what the film leaves out is darkened with them.
            if (bars > 0) want.outside = 1;
            want.grade = model_.exportGrade;
            if (filmGraded_) { want.grade = {}; want.grade.vignette = model_.exportGrade.vignette; }
            want.grain = made.filmGrain == exporting::FilmGrain::light ? 3u
                : made.filmGrain == exporting::FilmGrain::medium ? 6u
                : made.filmGrain == exporting::FilmGrain::heavy ? 11u : 0u;
        }
        want.filmWidth = preset.width;
        want.filmHeight = preset.height;
        want.seed = p.frame;
        if (want.any()) {
            pictureFlags_ |= XIAOHU_PICTURE_CHANGED;
            const auto hr = lookPass_.look(overlay::host_frame(p, color), want, picture_aspect(), false);
            if (FAILED(hr) && !lookFailLogged_) {
                lookFailLogged_ = true;
                log_host("ReplayEditor look in the picture: left out, error " + std::to_string(static_cast<unsigned long>(hr)));
            } else if (hr == S_OK && !lookLogged_) {
                lookLogged_ = true;
                log_host("ReplayEditor look in the picture: first one drawn.");
            }
        }
    }
    if (colours) return;
    if (film) pictureFlags_ |= XIAOHU_PICTURE_FILMED;
    if (pictureFlags_ && picturePass_) picturePass_(pictureFlags_);
    if (visible_ && model_.clipHasSceneTrack && model_.hostWeathers.empty() && now_ >= nextWeatherAsk_) {
        nextWeatherAsk_ = now_ + 1000000;
        if (directorRuntime_ && directorRuntime_->supports_list_weather_hashes())
            (void)directorRuntime_->query_weather_hashes(model_.hostWeathers);
    }
}
}
