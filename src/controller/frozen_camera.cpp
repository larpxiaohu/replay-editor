// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "replay_editor/first_run.hpp"
#include "export_timing.hpp"
#include "replay/movies.hpp"
#include "editing.hpp"
#include "overlay/cue_composition.hpp"
#include "export/side_bars.hpp"
#include "picture/track.hpp"
#include "recorded_targets.hpp"
#include "replay/clip_world.hpp"
#include "replay/audio.hpp"
#include "replay/audio_host.hpp"
#include "replay/freecam/flight_input.hpp"
#include "replay/bone_targets.hpp"
#include "replay/marker_format.hpp"
#include "replay/stills.hpp"
#include "replay/v4_scene_host.hpp"
#include "replay_editor/i18n.hpp"
#include "xiaohu_mod_api_v4.h"
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>

namespace replay::controller {
using Action = ui::Action;
namespace fs = std::filesystem;

namespace {
std::string fmt_double(double value, int precision = 3) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

std::string fmt_hex(uint64_t value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::hex << value;
    return out.str();
}

uint64_t hash_preview(const std::shared_ptr<const ui::GalleryPreview>& preview) {
    if (!preview) return 0;
    uint64_t h = 14695981039346656037ull;
    for (uint32_t px : preview->rgba) {
        for (unsigned i = 0; i < 4; ++i) {
            h ^= uint8_t(px >> (8 * i));
            h *= 1099511628211ull;
        }
    }
    return h;
}

double project_total_seconds(const ui::Snapshot& model) {
    double total = 0.0;
    for (const auto& seg : model.segments) total += std::max(0.0, seg.outSeconds - seg.inSeconds);
    return total;
}

const char* cue_kind_name(format::CueKind kind) {
    switch (kind) {
    case format::CueKind::title: return "title";
    case format::CueKind::toBlack: return "to_black";
    case format::CueKind::fromBlack: return "from_black";
    case format::CueKind::toWhite: return "to_white";
    case format::CueKind::fromWhite: return "from_white";
    case format::CueKind::dissolve: return "dissolve";
    case format::CueKind::dipToBlack: return "dip_black";
    case format::CueKind::dipToWhite: return "dip_white";
    case format::CueKind::wipeLeft: return "wipe_left";
    case format::CueKind::wipeRight: return "wipe_right";
    case format::CueKind::wipeUp: return "wipe_up";
    case format::CueKind::wipeDown: return "wipe_down";
    case format::CueKind::irisIn: return "iris_in";
    case format::CueKind::irisOut: return "iris_out";
    case format::CueKind::letterboxIn: return "letterbox_in";
    }
    return "unknown";
}

ui::ShakePreset parse_shake_preset(const std::string& name) {
    if (name == "none") return ui::ShakePreset::none;
    if (name == "subtle") return ui::ShakePreset::subtle;
    if (name == "handheld") return ui::ShakePreset::handheld;
    if (name == "walking") return ui::ShakePreset::walking;
    if (name == "running") return ui::ShakePreset::running;
    if (name == "vehicle") return ui::ShakePreset::vehicle;
    if (name == "rough_road") return ui::ShakePreset::roughRoad;
    if (name == "air") return ui::ShakePreset::airTurbulence;
    if (name == "drunk") return ui::ShakePreset::drunk;
    if (name == "earthquake") return ui::ShakePreset::earthquake;
    if (name == "explosion") return ui::ShakePreset::explosion;
    if (name == "gunshot") return ui::ShakePreset::gunshot;
    if (name == "steadicam") return ui::ShakePreset::steadicam;
    if (name == "custom") return ui::ShakePreset::custom;
    return ui::ShakePreset::handheld;
}

uint64_t file_bytes(const fs::path& path, bool* existsOut = nullptr) {
    std::error_code ec;
    const bool ok = !path.empty() && fs::is_regular_file(path, ec) && !ec;
    if (existsOut) *existsOut = ok;
    if (!ok) return 0;
    const auto sz = fs::file_size(path, ec);
    return ec ? 0 : sz;
}
}

bool Controller::recent_view() const {
    const auto observed=lastViewMs_.load();
    return GetTickCount64()-observed<=2000;
}

bool Controller::release_freeze() {
    if (directorFreecam_.load()) {
        directorFreecam_.store(false);
        generation_.store(0);
        hotkeys_.input.capture_flight(0);
        model_.status = "Director free camera restored.";
        return true;
    }
    if (sceneFreecam_.load()) {
        sceneFreecam_.store(false);
        generation_.store(0);
        hotkeys_.input.capture_flight(0);
        model_.status = "3D Replay camera restored.";
        return true;
    }
    if (frozenEpoch_.load()) resumeNative_.store(true);
    generation_.store(0);
    hotkeys_.input.capture_flight(0);
    reset_frozen_shot_state();
    if (!frozenEpoch_.load()) return true;
    if (clock_ && !clock_(0,0)) {
        model_.status="Host refused clock release. Retrying.";
        return false;
    }
    frozenEpoch_.store(0);
    model_.status="Game camera and clock released.";
    return true;
}

void Controller::log_host(std::string_view message) const {
    if (hostLog_) hostLog_(message.data(), message.size());
}

void Controller::set_scene_budget(uint32_t maxNearbyPeds, uint32_t maxNearbyVehicles,
                                  uint32_t maxCreatesPerFrame, uint32_t maxNearbyProps) {
    activeSettings_.sceneMaxPeds = static_cast<int>(std::min<uint32_t>(maxNearbyPeds, 128));
    activeSettings_.sceneMaxVehicles = static_cast<int>(std::min<uint32_t>(maxNearbyVehicles, 128));
    activeSettings_.sceneMaxProps = static_cast<int>(std::min<uint32_t>(maxNearbyProps, 128));
    draft_.sceneMaxPeds = activeSettings_.sceneMaxPeds;
    draft_.sceneMaxVehicles = activeSettings_.sceneMaxVehicles;
    draft_.sceneMaxProps = activeSettings_.sceneMaxProps;
    if (!sceneHost_) return;
    auto b = sceneHost_->budget();
    b.max_nearby_peds = static_cast<uint32_t>(activeSettings_.sceneMaxPeds);
    b.max_nearby_vehicles = static_cast<uint32_t>(activeSettings_.sceneMaxVehicles);
    b.max_nearby_props = static_cast<uint32_t>(activeSettings_.sceneMaxProps);
    b.max_creates_per_frame = std::clamp<uint32_t>(maxCreatesPerFrame, 1, 128);
    sceneHost_->set_budget(b);
}

void Controller::apply_scene_budget(const settings::Values& s) {
    if (!sceneHost_) return;
    auto b = sceneHost_->budget();
    b.max_nearby_peds = static_cast<uint32_t>(std::clamp(s.sceneMaxPeds, 0, 128));
    b.max_nearby_vehicles = static_cast<uint32_t>(std::clamp(s.sceneMaxVehicles, 0, 128));
    b.max_nearby_props = static_cast<uint32_t>(std::clamp(s.sceneMaxProps, 0, 128));
    sceneHost_->set_budget(b);
}

std::optional<std::array<float, 3>> Controller::current_scene_focus() {
    if (const auto film = std::atomic_load(&sceneExport_)) {
        // The people near the camera of the film, not near the one of the open clip.
        std::lock_guard lock(sceneCameraMutex_);
        if (film->lastValidPose) return film->lastValidPose->position;
        if (!film->isProjectExport && film->freecamPose) return film->freecamPose->position;
        if (film->recordedCamera) return film->recordedCamera->position;
        return std::nullopt;
    }
    // While a shot or the film plays, the people near its camera count, not those near the player's.
    if (sceneFreecam_.load() && !shotPreview_.load()) {
        std::lock_guard lock(sceneCameraMutex_);
        if (lastSceneFreecamPose_) return lastSceneFreecamPose_->position;
    }
    if (session_ && marker_epoch_.load() == session_) {
        std::unique_lock lock(marker_mutex_, std::try_to_lock);
        if (lock && marker_epoch_.load() == session_ && marker_pose_)
            return marker_pose_->position;
    }
    std::lock_guard lock(sceneCameraMutex_);
    if (sceneRecordedCamera_) return sceneRecordedCamera_->position;
    return std::nullopt;
}

std::vector<uint64_t> Controller::pinned_scene_actors(const std::vector<ui::Marker>* exportMarkers) const {
    std::vector<uint64_t> out;
    auto add = [&](uint64_t id) {
        if (!id) return;
        if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    };
    if (!exportMarkers) {
        add(model_.selectedActor);
        add(sceneTarget_.entity);
    }
    const auto& markers = exportMarkers ? *exportMarkers : model_.markers;
    for (const auto& m : markers) {
        add(m.attach.entity);
        add(m.lookAt.entity);
        if (m.film) add(m.film->focusOn.entity);
    }
    return out;
}

bool Controller::enter_scene_replay() {
    if (sceneActive_.load()) {
        if (sceneLease_ && sceneHost_->active_lease() == sceneLease_) return true;
        exit_scene_replay();
    }
    refresh_host_apis(/*allowInlineSubscribe=*/false);
    if (!session_ || !epoch_ || epoch_() != session_) {
        model_.status = "3D Replay requires a verified local session.";
        return false;
    }
    if (!sceneHost_->supports_playback()) {
        model_.status = "3D Replay unavailable: host lacks scene puppet playback capability (falling back to picture playback).";
        return false;
    }
    if (!model_.activeClip) {
        model_.status = "Open a clip before entering 3D Replay.";
        return false;
    }
    std::shared_ptr<const tracks::SceneTrack> track = editing_ ? editing_->active_scene_track() : nullptr;
    if (!track || track->empty()) {
        model_.status = "3D Replay unavailable: clip has no ETRK v2 scene track (falling back to picture playback).";
        return false;
    }
    if (directorActive_.load()) director_teardown();
    if (frozenEpoch_.load()) release_freeze();
    apply_scene_budget(activeSettings_);
    sceneHost_->set_local_session(true);
    const auto lease = sceneHost_->acquire(session_);
    if (!lease) {
        if (sceneHost_->last_enter_status() == XIAOHU_SCENE_ENTER_NOT_READY) {
            model_.status = "World is still loading; retry 3D Replay shortly.";
        } else if (sceneHost_->last_enter_status() == -2) { // host: a mission is on
            model_.status = "3D Replay is not available during a mission. Finish or leave it first.";
        } else {
            model_.status = "Host refused 3D Replay theatre lease (falling back to picture playback).";
        }
        return false;
    }
    sceneLease_ = lease;
    sceneEpoch_.store(session_);
    sceneClipId_ = model_.activeClip;
    sceneSegmentId_ = model_.activeProject ? model_.activeSegment : 0;
    preparedAfter_ = 0;
    sceneTrack_ = std::move(track);
    sceneFirstClock_ = first_clock(sceneTrack_.get());
    sceneHost_->set_prop_motion(sceneTrack_->prop_motion());
    lastSceneTimeUs_ = UINT64_MAX;
    sceneTargetMode_ = ui::Camera::recorded;
    sceneTarget_ = {};
    lastValidMarkerPose_.reset();
    lastValidTargetTransforms_.clear();
    lastTargetWarnKey_.clear();
    sceneFailureNotice_.clear();
    sceneActive_.store(true);
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneRecordedCamera_.reset();
        lastSceneFreecamPose_.reset();
        sceneFocusPose_.reset();
        pendingSceneFlightPose_.reset();
    }
    if (!step_scene_replay(model_.playheadSeconds, true) ||
        !sceneActive_.load() || !sceneLease_ || sceneHost_->active_lease() != sceneLease_) {
        if (sceneActive_.load() || sceneLease_ || sceneHost_->active_lease())
            exit_scene_replay();
        if (model_.status.empty())
            model_.status = "3D Replay initialization failed; falling back to picture playback.";
        return false;
    }
    const auto sum = sceneHost_->summary();
    const auto failReasons = sum.failed ? sum.format_failures() : std::string{};
    if (sum.total > 0 && sum.ready == 0 && sum.pending == 0 && sum.failed == sum.total) {
        sceneFailureNotice_ = "3D Replay puppets failed (" + std::to_string(sum.failed) +
            " of " + std::to_string(sum.total) + ": " + failReasons + "); fell back to picture playback.";
        exit_scene_replay();
        model_.status = sceneFailureNotice_;
        return false;
    }
    if (sum.pending > 0) {
        model_.status = "3D Replay active (" + std::to_string(sum.ready) + " ready, " +
            std::to_string(sum.pending) + " loading" +
            (sum.failed ? (", " + std::to_string(sum.failed) + " missing: " + failReasons) : std::string{}) + ").";
    } else if (sum.failed > 0) {
        model_.status = "3D Replay active (" + std::to_string(sum.ready) + " ready, " +
            std::to_string(sum.failed) + " missing: " + failReasons + ").";
    } else {
        model_.status = "3D Replay active.";
    }
    return true;
}

bool Controller::exit_scene_replay() {
    scriptWaitingScene_ = false;
    if (auto sjob = std::atomic_load(&sceneExport_)) {
        if (exporter_) exporter_->stop("The 3D replay was closed, so the export ended early.");
        std::atomic_store(&sceneExport_, std::shared_ptr<SceneExport>{});
    }
    if (sceneFreecam_.load()) {
        sceneFreecam_.store(false);
        generation_.store(0);
        hotkeys_.input.capture_flight(0);
    }
    directorWindowBack_ = false;
    const bool wasActive = sceneActive_.exchange(false);
    const auto lease = sceneLease_;
    sceneLease_ = 0;
    sceneEpoch_.store(0);
    sceneClipId_ = sceneSegmentId_ = preparedAfter_ = 0;
    lastSceneTimeUs_ = UINT64_MAX;
    sceneTargetMode_ = ui::Camera::recorded;
    sceneTarget_ = {};
    lastValidMarkerPose_.reset();
    lastValidTargetTransforms_.clear();
    lastTargetWarnKey_.clear();
    sceneTrack_.reset();
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneRecordedCamera_.reset();
        lastSceneFreecamPose_.reset();
        sceneFocusPose_.reset();
        pendingSceneFlightPose_.reset();
    }
    if (lease) sceneHost_->end(lease);
    else if (const auto hostLease = sceneHost_->active_lease()) sceneHost_->end(hostLease);
    if (wasActive) model_.status = "Exited 3D Replay.";
    return wasActive;
}

// The scene is gone, and nobody asked for it: a mission, another game read, a clip that cannot be
// shown. With the window closed only this tells the player why, and a clip that played on would
// hold the game's camera until its end.
void Controller::scene_lost(const std::string& why) {
    exit_scene_replay();
    model_.status = why;
    if (visible_ || filmOn_) return;
    if (model_.playing && model_.activeClip) {
        bool ignored = true;
        edit_now({Action::togglePlayback, 0, 0, -1.}, ignored);
        resumeNative_.store(true); // the worker answers a picture or two later
    }
    say(why);
}

bool Controller::step_scene_replay(double seconds, bool forceCut) {
    if (filmFlat_ && sceneActive_.load()) { sceneSteppedThisFrame_ = true; return true; } // a clip without a scene
    if (!sceneActive_.load() || !sceneTrack_ || !sceneLease_ ||
        sceneHost_->active_lease() != sceneLease_) {
        if (sceneActive_.load() || sceneLease_ || sceneHost_->active_lease())
            scene_lost("3D Replay lease lost; falling back to picture playback.");
        return false;
    }
    const uint64_t tUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6)));
    tracks::Frame frameData;
    bool cut = forceCut || (lastSceneTimeUs_ == UINT64_MAX) || (tUs < lastSceneTimeUs_);
    bool interpCut = false;
    if (!sceneTrack_->sample_at(tUs, frameData, &interpCut)) {
        sceneFailureNotice_ = "3D Replay sample failed; fell back to picture playback.";
        scene_lost(sceneFailureNotice_);
        return false;
    }
    cut = cut || interpCut;
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneRecordedCamera_ = frameData.camera;
    }
    if (model_.cameraTargets.empty()) {
        std::map<ui::Id, replay_editor::markers::Transform> entTfs;
        std::map<std::pair<ui::Id, ui::Id>, replay_editor::markers::Transform> boneTfs;
        scene::populate_camera_targets(frameData, sceneTrack_.get(), model_.cameraTargets, entTfs, boneTfs);
    }
    tracks::apply_world(frameData, model_.clipWorld, sceneFirstClock_);
    const auto focus = current_scene_focus();
    const auto pinned = pinned_scene_actors();
    const auto res = sceneHost_->step_interactive(frameData, tUs, cut, focus, pinned);
    sceneSteppedThisFrame_ = true;
    if (res == scene::V4SceneHost::StepResult::failed || sceneHost_->active_lease() != sceneLease_) {
        sceneFailureNotice_ = "3D Replay lease lost; falling back to picture playback.";
        scene_lost(sceneFailureNotice_);
        return false;
    }
    lastSceneTimeUs_ = tUs;
    return true;
}

bool Controller::focus_scene_actor(ui::Id actorId, double playheadSeconds) {
    if (!sceneActive_.load() || !sceneTrack_ || !actorId) return false;
    SceneTrackResolver resolver(sceneTrack_.get());
    auto xf = resolver.resolve_target({actorId, 0}, playheadSeconds);
    if (!xf) return false;
    // Frame 3.5 m behind and 1.1 m above the actor looking directly at its origin.
    namespace fc = replay::freecam;
    const auto basis = fc::FromRotation(xf->rotation);
    const auto offset = fc::Rotate(basis, {0.f, -3.5f, 1.1f});
    const fc::Vec3 eye{xf->position.x + offset.x, xf->position.y + offset.y, xf->position.z + offset.z};
    const float dx = xf->position.x - eye.x;
    const float dy = xf->position.y - eye.y;
    const float dz = xf->position.z - eye.z;
    const float horiz = std::hypot(dx, dy);
    constexpr float deg = 57.295779513f;
    const float yaw = horiz > 1e-5f ? std::atan2(-dx, dy) * deg : xf->rotation.z;
    const float pitch = std::atan2(dz, horiz) * deg;
    const auto q = fc::FromRotation({pitch, 0.f, yaw});
    const auto r = fc::Right(q), u = fc::Up(q), f = fc::Forward(q);
    freecam::camera::Pose pose{{r.x, r.y, r.z}, {u.x, u.y, u.z}, {-f.x, -f.y, -f.z},
                               {eye.x, eye.y, eye.z}, 60.f};
    if (!freecam::camera::valid(pose)) return false;
    {
        std::lock_guard lock(sceneCameraMutex_);
        sceneFocusPose_ = pose;
        if (sceneFreecam_.load()) pendingSceneFlightPose_ = pose;
    }
    return true;
}

namespace {
uint64_t frames_for_duration_us(uint64_t durationUs, unsigned fpsNum, unsigned fpsDen) {
    if (!durationUs || !fpsNum || !fpsDen) return 1;
    const uint64_t secs = durationUs / 1000000;
    const uint64_t rem = durationUs % 1000000;
    const uint64_t num = secs * fpsNum + (rem * fpsNum + 999999) / 1000000;
    return std::max<uint64_t>(1, (num + fpsDen - 1) / fpsDen);
}

void build_scene_export_audio(const std::vector<fs::path>& clipFiles,
                              const std::vector<ExportTiming>& timings,
                              const std::vector<uint64_t>& frameCounts,
                              double secondsPerFrame,
                              LocalRecordingEpoch query,
                              uint64_t session,
                              const fs::path& work,
                              fs::path& wav) {
    constexpr auto waveTag = format::fourcc('W', 'A', 'V', 'E');
    const auto check = [&] {
        if (!query || query() != session) throw std::runtime_error("Local replay session changed");
    };
    const auto path = work / L"recorded.wav";
    TimelineWave film(path);
    uint64_t frames = 0;
    for (size_t i = 0; i < clipFiles.size(); ++i) {
        check();
        // From the start of the film, so rounding cannot add up over many cuts.
        frames += frameCounts[i];
        const auto end = static_cast<uint64_t>(std::llround(double(frames) * secondsPerFrame * audio::rate));
        audio::Clip pcm;
        if (!clipFiles[i].empty()) {
            format::Clip clip;
            std::string err;
            if (format::load(clipFiles[i], clip, err)) {
                for (const auto& tr : clip.tracks) {
                    if (tr.tag != waveTag || tr.version != 1) continue;
                    std::istringstream wstream(std::string(tr.payload.begin(), tr.payload.end()), std::ios::binary);
                    if (audio::Clip::read_wave(wstream, pcm) && !pcm.stereo.empty()) break;
                }
            }
        }
        film.add(pcm, timings[i], end, check);
    }
    if (film.finish()) wav = path;
}

struct MixedPictureCache {
    struct Entry {
        fs::path file;
        ExportTiming timing;
        uint64_t sourceOutUs{};
        uint64_t startFrame{}, frameCount{};
        std::vector<format::Cue> cues;
    };
    std::vector<Entry> entries; // parallel to segments (empty file for 3D)
    double secondsPerFrame{};
    LocalRecordingEpoch query{};
    uint64_t session{};
    fx::Grade grade{}; // laid under the titles
    overlay::Visible visible;
    size_t loadedSeg{SIZE_MAX};
    picture::Clip current;
    size_t cachedSeg{SIZE_MAX};
    bool cachedHdr{};
    bool cachedBgra{};
    unsigned cachedW{}, cachedH{};
    std::optional<uint64_t> cachedFrame;
    std::vector<uint8_t> cachedPixels;

    void select(size_t idx) {
        if (loadedSeg == idx) return;
        format::Clip clip;
        std::string err;
        if (!format::load(entries[idx].file, clip, err))
            throw std::runtime_error("Picture segment clip load failed: " + err);
        for (const auto& track : clip.tracks) {
            if (track.tag != picture::Clip::tag) continue;
            if (auto pics = picture::Clip::parse(track)) {
                current = std::move(*pics);
                loadedSeg = idx;
                cachedSeg = SIZE_MAX;
                cachedFrame.reset();
                return;
            }
        }
        throw std::runtime_error("Picture segment has no readable picture track");
    }

    bool read(uint64_t frameIdx, unsigned targetW, unsigned targetH, bool targetBgra, bool hdr,
              std::vector<uint8_t>& output) {
        if (!query || query() != session) throw std::runtime_error("Local replay session changed");
        size_t segIdx = SIZE_MAX;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (frameIdx >= entries[i].startFrame && frameIdx < entries[i].startFrame + entries[i].frameCount) {
                segIdx = i;
                break;
            }
        }
        if (segIdx == SIZE_MAX || entries[segIdx].file.empty()) return false;
        select(segIdx);
        const auto& seg = entries[segIdx];
        const uint64_t source = std::min(seg.sourceOutUs, static_cast<uint64_t>(std::max<long long>(0,
            std::llround(seg.timing.source(double(frameIdx - seg.startFrame) * secondsPerFrame) * 1e6))));
        const auto frameTime = current.frame_time(source);
        const unsigned stride = hdr ? 6 : 4;
        if (cachedSeg == segIdx && cachedHdr == hdr && cachedBgra == targetBgra &&
            cachedW == targetW && cachedH == targetH && cachedFrame == frameTime && !cachedPixels.empty()) {
            output = cachedPixels;
        } else {
            std::vector<uint8_t> native;
            std::optional<playback::FrameClip> window;
            const uint8_t* pixels = nullptr;
            if (hdr) {
                if (!current.hdr()) throw std::runtime_error("HDR export requires native HDR pictures");
                if (current.read_hdr(source, native)) pixels = native.data();
            } else {
                window = current.sample(source);
                if (window) pixels = window->sample(source);
            }
            if (frameTime && !pixels)
                throw std::runtime_error("Failed to decode recorded picture frame");
            const unsigned w = current.width(), h = current.height();
            if (pixels && w == targetW && h == targetH) {
                if (hdr) output = std::move(native);
                else output.assign(pixels, pixels + size_t(targetW) * targetH * stride);
            } else {
                output.assign(size_t(targetW) * targetH * stride, 0);
                if (!hdr) for (size_t i = 3; i < output.size(); i += 4) output[i] = 255;
                if (pixels && w && h) {
                    const unsigned fitW = std::max(1u, std::min(targetW, unsigned(uint64_t(w) * targetH / h)));
                    const unsigned fitH = std::max(1u, std::min(targetH, unsigned(uint64_t(h) * targetW / w)));
                    for (unsigned y = 0; y < fitH; ++y) {
                        const auto* row = pixels + size_t(y * h / fitH) * w * stride;
                        auto* dst = output.data() + (size_t(y + (targetH - fitH) / 2) * targetW + (targetW - fitW) / 2) * stride;
                        for (unsigned x = 0; x < fitW; ++x)
                            std::copy_n(row + size_t(x * w / fitW) * stride, stride, dst + x * stride);
                    }
                }
            }
            if (!hdr && fx::gradeNeedsLut(grade)) {
                const unsigned bar = exporting::findSideBars(output, targetW, targetH);
                stills::apply_grade(output, grade);
                exporting::keepSideBarsBlack(output, targetW, targetH, bar);
            }
            cachedSeg = segIdx;
            cachedHdr = hdr;
            cachedBgra = targetBgra;
            cachedW = targetW;
            cachedH = targetH;
            cachedFrame = frameTime;
            cachedPixels = output;
        }
        if (!hdr && !seg.cues.empty()) {
            stills::compose_cues(output, targetW, targetH, seg.cues, source, nullptr, visible);
        }
        if (!hdr && targetBgra) {
            for (size_t i = 0; i + 3 < output.size(); i += 4)
                std::swap(output[i], output[i + 2]);
        }
        return true;
    }
};
} // namespace

bool Controller::export_scene_clip() {
    if (export_epoch_) { model_.status = "Export already running."; return false; }
    if (!session_ || !exporter_) {
        model_.status = "Export requires a verified local session and host submission notifications.";
        return false;
    }
    if (!sceneActive_.load() || !sceneTrack_ || !sceneLease_) {
        model_.status = "Enter 3D Replay before exporting a 3D scene clip.";
        return false;
    }
    double clipDur = sceneTrack_->duration_us() * 1e-6;
    fs::path clipPath;
    for (const auto& c : model_.clips) {
        if (c.id == model_.activeClip) {
            if (c.durationSeconds > 0.0) clipDur = c.durationSeconds;
            if (editing_) clipPath = editing_->root() / "clips" / fs::u8path(c.name);
            break;
        }
    }
    const double start = std::clamp(model_.trimStartSeconds, 0.0, clipDur);
    const double end = (model_.trimEndSeconds > start && model_.trimEndSeconds <= clipDur)
        ? model_.trimEndSeconds : clipDur;
    if (end <= start) {
        model_.status = "Invalid clip duration for 3D export.";
        return false;
    }

    ExportPlan plan;
    plan.preset = model_.exportPreset;
    auto& settings = plan.settings;
    settings = modules_->exportDefaults;
    settings.audioWav.clear();
    if (settings.ffmpeg.empty()) settings.ffmpeg = modules_->frozen_export_ffmpeg();
    const auto presetFps = exporting::presets.at(static_cast<size_t>(plan.preset)).fps;
    if (presetFps) {
        settings.fpsNumerator = presetFps;
        settings.fpsDenominator = 1;
    }
    if (!settings.fpsNumerator) settings.fpsNumerator = 60;
    if (!settings.fpsDenominator) settings.fpsDenominator = 1;

    const ExportTiming timing{start, end, double(std::max(1, model_.exportSpeed)), model_.markers};
    const double outDurSec = timing.duration();
    const uint64_t durationUs = static_cast<uint64_t>(std::max<long long>(1, std::llround(outDurSec * 1e6)));
    settings.frames = frames_for_duration_us(durationUs, settings.fpsNumerator, settings.fpsDenominator);
    exporting::applyShutter(settings);
    settings.cropSideBars = true;
    settings.openPictures = {};
    settings.grade = model_.exportGrade;
    settings.chapters.clear();
    if (settings.writeChapters && !model_.markers.empty()) {
        settings.chapters.push_back({0, "Start"});
        for (size_t i = 0; i < model_.markers.size(); ++i) {
            const double rel = model_.markers[i].seconds - start;
            if (rel > 0.5 && model_.markers[i].seconds < end) {
                const double outS = timing.film(model_.markers[i].seconds);
                settings.chapters.push_back({static_cast<uint64_t>(std::llround(outS * 1000.0)),
                                             "Marker " + std::to_string(i + 1)});
            }
        }
    }

    // Build output-timeline overlay composition for titles, fades and transitions on 3D export.
    if (!model_.cues.empty()) {
        const uint64_t startUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(start * 1e6)));
        const uint64_t endUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(end * 1e6)));
        for (const auto& cue : model_.cues) {
            const uint64_t b = uint64_t(cue.begin_ms) * 1000;
            const uint64_t e = uint64_t(cue.end_ms) * 1000;
            if (e <= startUs || b >= endUs) continue;
            const uint64_t cb = uint64_t(std::llround(timing.film(std::max(b, startUs) * 1e-6) * 1e6));
            const uint64_t ce = uint64_t(std::llround(timing.film(std::min(e, endUs) * 1e-6) * 1e6));
            if (ce <= cb) continue;
            auto shifted = cue;
            shifted.begin_ms = static_cast<uint32_t>(cb / 1000);
            shifted.end_ms = static_cast<uint32_t>(std::max<uint64_t>(cb / 1000 + 1, ce / 1000));
            auto part = overlay::cue_composition({shifted}, cb);
            for (auto& tc : part.text) plan.composition.text.push_back(std::move(tc));
            for (auto& tr : part.transitions) {
                if (tr.kind != overlay::TransitionKind::Dissolve)
                    plan.composition.transitions.push_back(tr);
            }
        }
    }

    fs::path outDir = movies::exports_directory(editing_ ? editing_->root() : default_edit_root());
    if (outDir.empty() || !outDir.is_absolute()) {
        model_.status = "Export output directory unavailable.";
        return false;
    }
    settings.output = exporting::exportFile(outDir, L"Scene", settings.codec);
    grade_under_titles(plan, false);
    plan.createOutputDirectory = true;

    auto job = std::make_shared<SceneExport>();
    SceneExportSegment seg{};
    seg.is3d = true;
    seg.clipFile = clipPath;
    seg.startSeconds = start;
    seg.endSeconds = end;
    seg.sourceInUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(start * 1e6)));
    seg.sourceOutUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(end * 1e6)));
    seg.startFrame = 0;
    seg.frameCount = settings.frames;
    seg.markers = model_.markers;
    seg.spline = model_.splineDefaults;
    seg.cues = model_.cues;
    seg.sceneTrack = sceneTrack_;
    seg.world = model_.clipWorld;
    seg.firstClock = sceneFirstClock_;
    job->segments.push_back(std::move(seg));
    {
        std::lock_guard lock(sceneCameraMutex_);
        if (sceneFreecam_.load()) job->freecamPose = lastSceneFreecamPose_; // not one given up before
        job->recordedCamera = sceneRecordedCamera_;
    }
    job->secondsPerFrame = double(settings.fpsDenominator) / double(settings.fpsNumerator);
    job->totalFrames = settings.frames;
    job->speed = timing.speed;
    job->sceneLease = sceneLease_;
    job->activeSegIdx = 0;

    if (!clipPath.empty()) {
        settings.prepareAudio = [clipFiles = std::vector<fs::path>{clipPath},
                                 timings = std::vector<ExportTiming>{timing},
                                 counts = std::vector<uint64_t>{settings.frames},
                                 spf = job->secondsPerFrame,
                                 query = epoch_,
                                 sess = session_](const fs::path& work, fs::path& wav) {
            build_scene_export_audio(clipFiles, timings, counts, spf, query, sess, work, wav);
        };
    }

    const auto valid = [this, job, epoch = session_] {
        return epoch_ && epoch_() == epoch && sceneActive_.load() && sceneLease_ == job->sceneLease;
    };
    plan.clock = {
        valid,
        [valid, job](unsigned, unsigned) {
            if (!valid()) return false;
            ++job->index;
            return true;
        },
        [] {}
    };

    const auto plannedOutput = settings.output;
    std::atomic_store(&sceneExport_, job);
    if (exporter_->start(std::move(plan))) {
        export_uses_pictures_ = false;
        export_progress_.reset();
        exportWarningLogged_ = false;
        export_epoch_ = session_;
        exportOutput_ = plannedOutput;
        model_.status = "Starting 3D export.";
        return true;
    }
    std::atomic_store(&sceneExport_, std::shared_ptr<SceneExport>{});
    model_.status = "Export worker is busy.";
    return false;
}

bool Controller::export_mixed_project() {
    if (export_epoch_) { model_.status = "Export already running."; return false; }
    if (!session_ || !exporter_) {
        model_.status = "Export requires a verified local session and host submission notifications.";
        return false;
    }
    if (!editing_ || !model_.activeProject || model_.segments.empty()) {
        model_.status = "Open a project with segments before exporting.";
        return false;
    }
    if (!sceneHost_->supports_playback()) {
        model_.status = "Cannot export 3D Replay segment: host lacks 3D scene playback capability.";
        return false;
    }
    if (!lastPresentWidth_ || !lastPresentHeight_) {
        model_.status = "Swapchain dimensions unavailable for mixed export.";
        return false;
    }

    ExportPlan plan;
    plan.preset = model_.exportPreset;
    auto& settings = plan.settings;
    settings = modules_->exportDefaults;
    settings.audioWav.clear();
    if (settings.ffmpeg.empty()) settings.ffmpeg = modules_->frozen_export_ffmpeg();
    const auto presetFps = exporting::presets.at(static_cast<size_t>(plan.preset)).fps;
    if (presetFps) {
        settings.fpsNumerator = presetFps;
        settings.fpsDenominator = 1;
    }
    if (!settings.fpsNumerator) settings.fpsNumerator = 60;
    if (!settings.fpsDenominator) settings.fpsDenominator = 1;
    settings.frames = 1; // Counted below, in the samples of the shutter.
    exporting::applyShutter(settings);
    const double speed = std::max(1, model_.exportSpeed);
    const double secondsPerFrame = double(settings.fpsDenominator) / double(settings.fpsNumerator);

    auto job = std::make_shared<SceneExport>();
    job->secondsPerFrame = secondsPerFrame;
    job->isProjectExport = true;
    job->speed = speed;
    auto picCache = std::make_shared<MixedPictureCache>();
    picCache->secondsPerFrame = secondsPerFrame;
    picCache->query = epoch_;
    picCache->session = session_;

    std::vector<fs::path> audioFiles;
    std::vector<ExportTiming> audioTimings;
    std::vector<uint64_t> audioCounts;

    uint64_t runningFrames = 0;
    double filmSeconds = 0;
    bool hasPictureSegments = false;
    const fs::path clipsDir = editing_->root() / L"clips";
    for (size_t i = 0; i < model_.segments.size(); ++i) {
        const auto& uiSeg = model_.segments[i];
        const fs::path clipPath = clipsDir / fs::u8path(uiSeg.name);
        std::string err;
        const auto* read = modules_->projectMedia.get();
        const auto found = read ? read->find(clipPath) : ProjectMedia::const_iterator{};
        if (!read || found == read->end() || !found->second.error.empty()) {
            model_.status = "Could not open project clip " + uiSeg.name +
                (read && found != read->end() ? ": " + found->second.error : std::string("."));
            return false;
        }
        const auto& loaded = found->second;
        SceneExportSegment seg{};
        seg.is3d = uiSeg.useSceneReplay;
        seg.clipFile = clipPath;
        seg.startSeconds = std::clamp(uiSeg.inSeconds, 0.0, loaded.seconds);
        seg.endSeconds = std::clamp(uiSeg.outSeconds, seg.startSeconds, loaded.seconds);
        if (seg.endSeconds <= seg.startSeconds) {
            model_.status = "Project segment has invalid duration.";
            return false;
        }
        seg.sourceInUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(seg.startSeconds * 1e6)));
        seg.sourceOutUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(seg.endSeconds * 1e6)));

        // Resolve segment markers (active segment uses live model, else projectDocument override, else clip CMRK).
        if (uiSeg.id == model_.activeSegment) {
            seg.markers = model_.markers;
            seg.spline = model_.splineDefaults;
            seg.cues = model_.cues;
            seg.world = model_.clipWorld;
        } else {
            seg.world = loaded.world;
            std::optional<format::MarkerPath> mpath;
            bool ownCues = false;
            if (model_.projectDocument && i < model_.projectDocument->clips.size()) {
                format::read_marker_path(model_.projectDocument->clips[i], mpath, err);
                ownCues = format::read_cues(model_.projectDocument->clips[i].edits, seg.cues);
                try { format::read_world(model_.projectDocument->clips[i].edits, seg.world); }
                catch (const std::exception&) {}
            }
            if (!mpath) mpath = loaded.markers;
            if (mpath) {
                seg.markers = std::move(mpath->markers);
                seg.spline = mpath->defaults;
            }
            // A project may have removed the titles of a clip on purpose.
            if (!ownCues) seg.cues = loaded.cues;
        }

        const ExportTiming timing{seg.startSeconds, seg.endSeconds, speed, seg.markers};
        const double outDurSec = timing.duration();
        if (seg.is3d) {
            if (!loaded.scene) {
                model_.status = "Cannot export 3D Replay segment: clip " + uiSeg.name + " has no ETRK v2 scene track.";
                return false;
            }
            seg.sceneTrack = loaded.scene;
            seg.firstClock = first_clock(seg.sceneTrack.get());
        } else {
            hasPictureSegments = true;
            // Verify the picture segment actually has a readable picture track before starting.
            if (!loaded.pictures) {
                model_.status = "Picture segment clip " + uiSeg.name + " has no readable picture track.";
                return false;
            }
        }

        seg.startFrame = runningFrames;
        // A cut falls between two frames of the film, never inside one. Rounded on the sum of
        // the lengths: rounded clip by clip, twenty cuts end up a third of a second behind the music.
        filmSeconds += outDurSec;
        const double pictures = filmSeconds * settings.fpsNumerator / settings.fpsDenominator / settings.subSamples;
        const uint64_t endFrame = static_cast<uint64_t>(std::llround(pictures)) * settings.subSamples;
        seg.frameCount = endFrame > runningFrames ? endFrame - runningFrames : settings.subSamples;
        runningFrames += seg.frameCount;

        MixedPictureCache::Entry picEntry{};
        if (!seg.is3d) {
            picEntry.file = clipPath;
            picEntry.timing = timing;
            picEntry.sourceOutUs = seg.sourceOutUs;
            picEntry.startFrame = seg.startFrame;
            picEntry.frameCount = seg.frameCount;
            picEntry.cues = seg.cues;
        }
        picCache->entries.push_back(std::move(picEntry));

        audioFiles.push_back(clipPath);
        audioTimings.push_back(timing);
        audioCounts.push_back(seg.frameCount);

        job->segments.push_back(std::move(seg));
    }

    if (!runningFrames) {
        model_.status = "Project has no frames to export.";
        return false;
    }

    // Acquire a temporary 3D scene lease if not already active.
    bool acquiredTemp = false;
    if (!sceneActive_.load() || !sceneLease_) {
        if (directorActive_.load()) director_teardown();
    if (frozenEpoch_.load()) release_freeze();
        sceneHost_->set_local_session(true);
        const auto lease = sceneHost_->acquire(session_);
        if (!lease) {
            model_.status = "Host refused 3D Replay theatre lease for mixed project export.";
            return false;
        }
        sceneLease_ = lease;
        sceneEpoch_.store(session_);
        sceneActive_.store(true);
        acquiredTemp = true;
    }

    job->totalFrames = runningFrames;
    job->sceneLease = sceneLease_;
    job->ownsTemporaryLease = acquiredTemp;
    job->activeSegIdx = SIZE_MAX;

    settings.frames = runningFrames;
    settings.openPictures = {};
    settings.grade = model_.exportGrade;
    settings.audio = model_.projectAudio;
    settings.canvasWidth = lastPresentWidth_;
    settings.canvasHeight = lastPresentHeight_;
    settings.canvasBgra = lastPresentBgra_;
    // The title draws 16:9 in a wider window. Recorded pictures may have another shape.
    settings.cropSideBars = !hasPictureSegments;
    if (hasPictureSegments) {
        settings.isPictureFrame = [job](uint64_t idx) {
            const auto* s = job->segment_for(idx);
            return s != nullptr && !s->is3d;
        };
        settings.readPictureFrame = [picCache](uint64_t idx, unsigned w, unsigned h, bool bgra, bool hdr,
                                               std::vector<uint8_t>& out) {
            return picCache->read(idx, w, h, bgra, hdr, out);
        };
    }
    settings.prepareAudio = [audioFiles = std::move(audioFiles),
                             audioTimings = std::move(audioTimings),
                             audioCounts = std::move(audioCounts),
                             secondsPerFrame,
                             query = epoch_,
                             sess = session_](const fs::path& work, fs::path& wav) {
        build_scene_export_audio(audioFiles, audioTimings, audioCounts, secondsPerFrame, query, sess, work, wav);
    };

    settings.chapters.clear();
    for (size_t i = 0; i < job->segments.size(); ++i) {
        const auto& seg = job->segments[i];
        const uint64_t segOutStartUs = static_cast<uint64_t>(std::llround(double(seg.startFrame) * secondsPerFrame * 1e6));
        const uint64_t segOutEndUs = static_cast<uint64_t>(std::llround(double(seg.startFrame + seg.frameCount) * secondsPerFrame * 1e6));
        if (settings.writeChapters) {
            const std::string title = i < model_.segments.size() && !model_.segments[i].name.empty()
                ? replay_editor::first_run::clip_title(model_.segments[i].name) : ("Segment " + std::to_string(i + 1));
            settings.chapters.push_back({segOutStartUs / 1000, title});
        }
        if (seg.is3d && !seg.cues.empty()) {
            for (const auto& cue : seg.cues) {
                const uint64_t b = uint64_t(cue.begin_ms) * 1000;
                const uint64_t e = uint64_t(cue.end_ms) * 1000;
                if (e <= seg.sourceInUs || b >= seg.sourceOutUs) continue;
                const ExportTiming timing{seg.startSeconds, seg.endSeconds, speed, seg.markers};
                const uint64_t cb = std::min(segOutEndUs, segOutStartUs + static_cast<uint64_t>(std::max<long long>(0, std::llround(timing.film(std::max(b, seg.sourceInUs) * 1e-6) * 1e6))));
                const uint64_t ce = std::min(segOutEndUs, segOutStartUs + static_cast<uint64_t>(std::max<long long>(0, std::llround(timing.film(std::min(e, seg.sourceOutUs) * 1e-6) * 1e6))));
                const uint64_t beginMs = cb / 1000;
                const uint64_t endMs = ce / 1000;
                if (endMs <= beginMs) continue;
                auto shifted = cue;
                shifted.begin_ms = static_cast<uint32_t>(beginMs);
                shifted.end_ms = static_cast<uint32_t>(endMs);
                auto part = overlay::cue_composition({shifted}, beginMs * 1000);
                for (auto& tc : part.text) plan.composition.text.push_back(std::move(tc));
                for (auto& tr : part.transitions) {
                    if (tr.kind != overlay::TransitionKind::Dissolve)
                        plan.composition.transitions.push_back(tr);
                }
            }
        }
    }

    const fs::path outDir = movies::exports_directory(editing_->root());
    settings.output = exporting::exportFile(outDir, film_name(model_), settings.codec);
    grade_under_titles(plan, std::any_of(job->segments.begin(), job->segments.end(),
        [](const auto& seg) { return !seg.is3d && !seg.cues.empty(); }));
    if (settings.framesGraded) picCache->grade = settings.grade;
    picCache->visible = film_part(settings.canvasWidth, settings.canvasHeight);
    plan.createOutputDirectory = true;

    const auto valid = [this, job, epoch = session_] {
        return epoch_ && epoch_() == epoch && sceneActive_.load() && sceneLease_ == job->sceneLease;
    };
    plan.clock = {
        valid,
        [valid, job](unsigned, unsigned) {
            if (!valid()) return false;
            ++job->index;
            return true;
        },
        [] {}
    };

    const auto plannedOutput = settings.output;
    std::atomic_store(&sceneExport_, job);
    if (exporter_->start(std::move(plan))) {
        export_uses_pictures_ = false;
        export_progress_.reset();
        exportWarningLogged_ = false;
        export_epoch_ = session_;
        exportOutput_ = plannedOutput;
        model_.status = "Starting mixed project export.";
        return true;
    }
    std::atomic_store(&sceneExport_, std::shared_ptr<SceneExport>{});
    if (acquiredTemp) exit_scene_replay();
    model_.status = "Export worker is busy.";
    return false;
}

void Controller::log_script(std::string_view message) const {
    if (scriptLog_) scriptLog_(message.data(), message.size());
}

void Controller::drain_still_events() {
    if (editing_) {
        for (const auto& ev : editing_->take_still_events()) {
            if (ev.ok) {
                stillSavedUntil_ = now_ + 3000000;
                log_host("Replay Editor: still saved path=" + ev.path.u8string() +
                         " size=" + std::to_string(ev.width) + "x" + std::to_string(ev.height));
            } else {
                log_host("Replay Editor: still save failed: " + ev.error);
            }
        }
    }
    if (modules_) {
        for (const auto& ev : modules_->take_still_capture_events()) {
            lastGpuStill_ = ev;
            hasLastGpuStill_ = true;
            if (ev.ok) {
                stillSavedUntil_ = now_ + 3000000;
                model_.status = "Still saved: " + ev.path.filename().u8string();
                log_host("Replay Editor: still saved path=" + ev.path.u8string() +
                         " size=" + std::to_string(ev.width) + "x" + std::to_string(ev.height));
            } else {
                model_.status = ev.error;
                log_host("Replay Editor: still save failed: " + ev.error);
            }
        }
    }
}

void Controller::drain_save_events(uint64_t frame) {
    for (const auto& event : modules_->take_save_events()) {
        if (!model_.recording) saving_ = false;
        if (!scriptLog_) {
            if (event.status == "Clip saved.") { if (editing_) editing_->request_scan(); }
            else if (!visible_) say(event.status);
            continue;
        }
        if (event.status == "Clip saved.") {
            if (editing_) editing_->request_scan();
            log_script("Camera test script at Present " + std::to_string(frame) +
                " Clip saved." + (event.path.empty() ? std::string{} : " path=" + event.path.u8string()));
            bool exists = false;
            const auto bytes = file_bytes(event.path, &exists);
            log_script("TEST save_done ok present=" + std::to_string(frame) +
                " exists=" + (exists ? "1" : "0") +
                " bytes=" + std::to_string(bytes) +
                (event.path.empty() ? std::string{} : " path=" + event.path.u8string()));
        } else {
            log_script("Camera test script at Present " + std::to_string(frame) +
                " Clip save failed: " + event.status);
            log_script("TEST save_done fail present=" + std::to_string(frame) +
                " status=" + event.status);
        }
    }
}

void Controller::run_camera_script(uint64_t frame, bool& editsCurrent) {
    auto apply_edit_sync = [&](const ui::Command& editCmd) {
        model_.status.clear();
        modules_->edit(editCmd, model_);
        if (editing_) {
            editing_->edit(editCmd, model_);
            editsCurrent = editing_->flush_sync(model_);
        }
    };
    auto save_still_shared = [&](stills::Result& res, std::string& err, bool& usedEditing) -> bool {
        if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
        if (editing_) {
            usedEditing = true;
            const bool ok = editing_->save_still_sync(model_, model_.exportGrade, res, err);
            editsCurrent = true;
            if (ok) stillSavedUntil_ = now_ + 3000000;
            return ok;
        }
        usedEditing = false;
        if (model_.activeClip || model_.activeProject) {
            ui::Command save{Action::saveStill};
            save.clip = model_.activeClip;
            save.project = model_.activeProject;
            save.segment = model_.activeSegment;
            save.exportGrade = model_.exportGrade;
            modules_->edit(save, model_);
            stillSavedUntil_ = now_ + 3000000;
            return true;
        }
        err = "No active clip or project.";
        return false;
    };
    auto find_project_path = [&](ui::Id id) -> fs::path {
        if (!editing_ || !id) return {};
        for (const auto& proj : model_.projects) {
            if (proj.id == id) return editing_->root() / "projects" / fs::u8path(proj.name + format::project_extension);
        }
        return {};
    };
    auto find_clip_path = [&](const std::string& name) -> fs::path {
        if (!editing_ || name.empty()) return {};
        return editing_->root() / "clips" / fs::u8path(name);
    };

    while (scriptCursor_ < cameraScript_.size() &&
           cameraScript_[scriptCursor_].frame + scriptDelayFrames_ <= frame) {
        const auto& cmd = cameraScript_[scriptCursor_];
        {
            bool dirHandled = false, dirKeepWaiting = false;
            std::string dirDetail;
            const bool dirOk = director_run_script_command(cmd, frame, editsCurrent, dirHandled, dirKeepWaiting, dirDetail);
            if (dirKeepWaiting) return;
            if (dirHandled) {
                ++scriptCursor_;
                log_script("Camera test script f" + std::to_string(cmd.frame) +
                    " at Present " + std::to_string(frame) + " " +
                    camera_script_verb(cmd.kind) +
                    (dirOk ? " accepted" : " refused") + dirDetail);
                log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
                    (dirOk ? " ok" : " fail") +
                    " f=" + std::to_string(cmd.frame) +
                    " present=" + std::to_string(frame) + dirDetail);
                continue;
            }
        }
        if (cmd.kind == CameraTestCommand::export_wait) {
            if (!scriptWaitingExport_) {
                scriptWaitingExport_ = true;
                scriptWaitStartMs_ = GetTickCount64();
                scriptWaitStartFrame_ = frame;
            }
            // A minute without a new picture is too long. A long film with every picture made of eight is not.
            const uint64_t made = export_epoch_ != 0 && export_progress_ ? export_progress_->frames : 0;
            if (made != scriptWaitMade_) { scriptWaitMade_ = made; scriptWaitStartMs_ = GetTickCount64(); }
            const bool timedOut = (export_epoch_ != 0 || waitingExport_) && (GetTickCount64() - scriptWaitStartMs_ >= 60000);
            if ((export_epoch_ != 0 || waitingExport_) && !timedOut) return;
            ++scriptCursor_;
            const uint64_t waited = frame >= scriptWaitStartFrame_ ? (frame - scriptWaitStartFrame_) : 0;
            scriptDelayFrames_ += waited;
            scriptWaitingExport_ = false;
            const bool applied = !timedOut && lastExportPhase_ != "failed";
            std::error_code ec;
            bool exists = false;
            uint64_t bytes = 0;
            std::string stillField;
            if (!lastExportOutput_.empty()) {
                if (fs::is_directory(lastExportOutput_, ec) && !ec) {
                    const auto png = lastExportOutput_ / L"000001.png";
                    bytes = file_bytes(png, &exists);
                    if (exists) stillField = " still=" + png.u8string();
                } else {
                    bytes = file_bytes(lastExportOutput_, &exists);
                    if (exists && _wcsicmp(lastExportOutput_.extension().c_str(), L".png") == 0)
                        stillField = " still=" + lastExportOutput_.u8string();
                }
            }
            std::string testDetail =
                " waited_frames=" + std::to_string(waited) +
                " phase=" + (timedOut ? std::string("timeout") : (lastExportPhase_.empty() ? std::string("idle") : lastExportPhase_)) +
                " frames=" + std::to_string(lastExportFrames_) +
                " total=" + std::to_string(lastExportTotal_) +
                " exists=" + (exists ? "1" : "0") +
                " bytes=" + std::to_string(bytes) +
                " encoder=" + lastExportEncoder_ +
                stillField;
            // All of the above is the film before, when this one did not get done.
            if (timedOut) testDetail += " stood_at=" + std::to_string(made);
            if (!lastExportOutput_.empty()) testDetail += " output=" + lastExportOutput_.u8string();
            log_script("Camera test script f" + std::to_string(cmd.frame) +
                " at Present " + std::to_string(frame) + " " +
                camera_script_verb(cmd.kind) +
                (applied ? " accepted" : " refused") + testDetail);
            log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
                (applied ? " ok" : " fail") +
                " f=" + std::to_string(cmd.frame) +
                " present=" + std::to_string(frame) + testDetail);
            continue;
        }
        if (cmd.kind == CameraTestCommand::scene_still ||
            (cmd.kind == CameraTestCommand::still_save && sceneActive_.load())) {
            if (!scriptWaitingStill_) {
                if (!sceneActive_.load() || (!stillCaptureHook_ && !modules_->still_capture_available())) {
                    ++scriptCursor_;
                    const std::string status = !sceneActive_.load()
                        ? "3D Replay is not active."
                        : "GPU still capture unavailable.";
                    const std::string detail = " source=3d_scene status=" + status;
                    log_script("Camera test script f" + std::to_string(cmd.frame) +
                        " at Present " + std::to_string(frame) + " " +
                        camera_script_verb(cmd.kind) + " refused" + detail);
                    log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
                        " fail f=" + std::to_string(cmd.frame) +
                        " present=" + std::to_string(frame) + detail);
                    continue;
                }
                hasLastGpuStill_ = false;
                lastGpuStill_ = {};
                stillCapturePending_ = true;
                scriptWaitingStill_ = true;
                scriptStillWaitStartMs_ = GetTickCount64();
                scriptStillWaitStartFrame_ = frame;
                return;
            }
            const bool timedOut = !hasLastGpuStill_ && (GetTickCount64() - scriptStillWaitStartMs_ >= 10000);
            if (!hasLastGpuStill_ && !timedOut) return;
            const uint64_t waited = frame >= scriptStillWaitStartFrame_ ? (frame - scriptStillWaitStartFrame_) : 0;
            scriptDelayFrames_ += waited;
            scriptWaitingStill_ = false;
            ++scriptCursor_;
            const bool ok = hasLastGpuStill_ && lastGpuStill_.ok;
            bool exists = false;
            const auto bytes = ok ? file_bytes(lastGpuStill_.path, &exists) : 0;
            const bool applied = ok && exists && bytes > 0;
            std::string detail = " source=3d_scene clip=" + std::to_string(model_.activeClip) +
                " playhead=" + fmt_double(model_.playheadSeconds) +
                " size=" + std::to_string(lastGpuStill_.width) + "x" + std::to_string(lastGpuStill_.height) +
                " bytes=" + std::to_string(bytes) +
                " waited_frames=" + std::to_string(waited);
            if (!lastGpuStill_.path.empty()) detail += " path=" + lastGpuStill_.path.u8string();
            if (!applied) detail += " status=" + (timedOut ? std::string("timeout") : lastGpuStill_.error);
            log_script("Camera test script f" + std::to_string(cmd.frame) +
                " at Present " + std::to_string(frame) + " " +
                camera_script_verb(cmd.kind) + (applied ? " accepted" : " refused") + detail);
            log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
                (applied ? " ok" : " fail") +
                " f=" + std::to_string(cmd.frame) +
                " present=" + std::to_string(frame) + detail);
            continue;
        }
        if (cmd.kind == CameraTestCommand::scene_seek || cmd.kind == CameraTestCommand::scene_play) {
            auto puppets_ready = [](const scene::PuppetSummary& s) {
                return s.pending == 0 && (s.ready > 0 || s.total == 0);
            };
            auto puppets_all_failed = [](const scene::PuppetSummary& s) {
                return s.pending == 0 && s.total > 0 && s.ready == 0;
            };
            if (!scriptWaitingScene_) {
                if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
                scriptSceneBeforeSeconds_ = model_.playheadSeconds;
                if (sceneActive_.load() && model_.activeClip && sceneLease_ &&
                    sceneHost_->active_lease() == sceneLease_) {
                    if (cmd.kind == CameraTestCommand::scene_seek) {
                        ui::Command seekCmd{Action::seek};
                        seekCmd.clip = model_.activeClip;
                        seekCmd.project = model_.activeProject;
                        seekCmd.segment = model_.activeSegment;
                        seekCmd.value = cmd.value;
                        resumeNative_.store(false);
                        apply_edit_sync(seekCmd);
                        step_scene_replay(model_.playheadSeconds, true);
                    } else {
                        step_scene_replay(model_.playheadSeconds, false);
                    }
                    const auto sum = sceneHost_->summary();
                    if (sceneActive_.load() && sum.pending > 0) {
                        scriptWaitingScene_ = true;
                        scriptSceneWaitKind_ = cmd.kind;
                        scriptSceneWaitStartMs_ = GetTickCount64();
                        scriptSceneWaitStartFrame_ = frame;
                        model_.status = "Waiting for 3D Replay puppets (" +
                            std::to_string(sum.ready) + " ready, " +
                            std::to_string(sum.pending) + " loading)...";
                        return;
                    }
                }
            } else {
                if (sceneActive_.load() && !sceneSteppedThisFrame_) {
                    step_scene_replay(model_.playheadSeconds, false);
                }
                const auto sum = sceneHost_->summary();
                const uint64_t elapsedMs = GetTickCount64() - scriptSceneWaitStartMs_;
                const bool timedOut = sceneActive_.load() && sum.pending > 0 && elapsedMs >= sceneReadyTimeoutMs_;
                if (sceneActive_.load() && sum.pending > 0 && !timedOut) {
                    model_.status = "Waiting for 3D Replay puppets (" +
                        std::to_string(sum.ready) + " ready, " +
                        std::to_string(sum.pending) + " loading)...";
                    return;
                }
            }

            const bool wasWaiting = scriptWaitingScene_;
            const uint64_t waited = wasWaiting && frame >= scriptSceneWaitStartFrame_
                ? (frame - scriptSceneWaitStartFrame_) : 0;
            if (wasWaiting) {
                scriptDelayFrames_ += waited;
                scriptWaitingScene_ = false;
            }
            ++scriptCursor_;

            const auto sum = sceneHost_->summary();
            const bool leaseValid = sceneActive_.load() && model_.activeClip && sceneLease_ &&
                sceneHost_->active_lease() == sceneLease_;
            const bool timedOut = wasWaiting && leaseValid && sum.pending > 0 &&
                (GetTickCount64() - scriptSceneWaitStartMs_ >= sceneReadyTimeoutMs_);
            const bool readyOk = leaseValid && !timedOut && puppets_ready(sum);
            bool applied = false;

    const auto failReasons = sum.failed ? sum.format_failures() : std::string{};
    if (!leaseValid) {
        if (model_.status.empty())
            model_.status = "3D Replay is not active.";
    } else if (timedOut) {
        model_.status = "Timed out waiting for 3D Replay puppets (" +
            std::to_string(sum.ready) + " ready, " +
            std::to_string(sum.pending) + " loading, " +
            std::to_string(sum.failed) + " missing" +
            (sum.failed ? (": " + failReasons) : std::string{}) + ").";
    } else if (puppets_all_failed(sum)) {
        model_.status = "3D Replay puppets unavailable (0 ready, " +
            std::to_string(sum.failed) + " missing: " + failReasons + ").";
    } else {
        if (cmd.kind == CameraTestCommand::scene_play) {
            if (!model_.playing) {
                ui::Command toggle{Action::togglePlayback};
                toggle.clip = model_.activeClip;
                toggle.project = model_.activeProject;
                toggle.segment = model_.activeSegment;
                toggle.value = 1.0;
                resumeNative_.store(false);
                apply_edit_sync(toggle);
            }
            applied = readyOk && (editing_ ? model_.playing : true);
        } else {
            applied = readyOk;
        }
        if (applied) {
            model_.status = sum.failed > 0
                ? ("3D Replay active (" + std::to_string(sum.ready) + " ready, " +
                   std::to_string(sum.failed) + " missing: " + failReasons + ").")
                : "3D Replay active.";
        }
    }

    std::string testDetail;
    if (cmd.kind == CameraTestCommand::scene_seek) {
        testDetail =
            " lease=" + std::to_string(sum.lease_id) +
            " requested=" + fmt_double(cmd.value) +
            " before=" + fmt_double(scriptSceneBeforeSeconds_) +
            " after=" + fmt_double(model_.playheadSeconds) +
            " waited_frames=" + std::to_string(waited) +
            " timed_out=" + (timedOut ? "1" : "0") +
            " puppets_total=" + std::to_string(sum.total) +
            " puppets_ready=" + std::to_string(sum.ready) +
            " puppets_pending=" + std::to_string(sum.pending) +
            " puppets_failed=" + std::to_string(sum.failed) +
            " statuses=" + sum.format_statuses() +
            (sum.failed ? (" failures=" + failReasons) : std::string{}) +
            (sum.skipped_uncreatable ? (" skipped=" + std::to_string(sum.skipped_uncreatable)) : std::string{}) +
            " active=" + (sceneActive_.load() ? "1" : "0");
    } else {
        testDetail =
            " lease=" + std::to_string(sum.lease_id) +
            " playhead=" + fmt_double(model_.playheadSeconds) +
            " playing=" + (model_.playing ? "1" : "0") +
            " playback_pct=" + fmt_double(model_.playbackPercent, 1) +
            " waited_frames=" + std::to_string(waited) +
            " timed_out=" + (timedOut ? "1" : "0") +
            " puppets_total=" + std::to_string(sum.total) +
            " puppets_ready=" + std::to_string(sum.ready) +
            " puppets_pending=" + std::to_string(sum.pending) +
            " puppets_failed=" + std::to_string(sum.failed) +
            " statuses=" + sum.format_statuses() +
            (sum.failed ? (" failures=" + failReasons) : std::string{}) +
            (sum.skipped_uncreatable ? (" skipped=" + std::to_string(sum.skipped_uncreatable)) : std::string{}) +
            " active=" + (sceneActive_.load() ? "1" : "0");
    }
            if ((!applied || sum.failed > 0) && !model_.status.empty())
                testDetail += " status=" + model_.status;
            log_script("Camera test script f" + std::to_string(cmd.frame) +
                " at Present " + std::to_string(frame) + " " +
                camera_script_verb(cmd.kind) +
                (applied ? " accepted" : " refused") + testDetail);
            log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
                (applied ? " ok" : " fail") +
                " f=" + std::to_string(cmd.frame) +
                " present=" + std::to_string(frame) + testDetail);
            continue;
        }

        ++scriptCursor_;
        bool applied = false;
        std::string detail;
        std::string testDetail;
        switch (cmd.kind) {
        case CameraTestCommand::on:
            if (!frozenEpoch_.load() && !sceneFreecam_.load() && !directorFreecam_.load()) toggle_freeze();
            scriptGeneration_ = generation_.load();
            applied = scriptGeneration_ != 0;
            testDetail = " generation=" + std::to_string(scriptGeneration_);
            break;
        case CameraTestCommand::off:
            applied = release_freeze();
            scriptGeneration_ = 0;
            break;
        case CameraTestCommand::move:
            if (scriptGeneration_ && scriptGeneration_ == generation_.load()) {
                scriptMoveEnd_.store(scriptCursor_);
                applied = true;
            }
            testDetail = " dx=" + fmt_double(cmd.delta[0]) + " dy=" + fmt_double(cmd.delta[1]) +
                " dz=" + fmt_double(cmd.delta[2]) + " yaw=" + fmt_double(cmd.delta[3]);
            break;
        case CameraTestCommand::record_start:
            if (!model_.recording) applied = record(false) && model_.recording;
            else applied = true;
            detail = " status=" + model_.status;
            testDetail = " recording=" + std::string(model_.recording ? "1" : "0") + detail;
            break;
        case CameraTestCommand::record_stop:
            if (model_.recording) applied = record(false) && !model_.recording;
            detail = " status=" + model_.status;
            testDetail = " recording=" + std::string(model_.recording ? "1" : "0") + detail;
            break;
        case CameraTestCommand::record_save:
            applied = record(true);
            detail = " status=" + model_.status;
            testDetail = detail;
            break;
        case CameraTestCommand::record_stats: {
            char cost[96];
            std::snprintf(cost, sizeof(cost), " present_us_mean=%.1f present_us_most=%.0f",
                          recordTicks_ ? recordUsTotal_ / double(recordTicks_) : 0.0, recordUsMost_);
            testDetail = " " + modules_->recording_stats() + cost;
            applied = true;
            break;
        }
        case CameraTestCommand::editor_on:
            if (!visible_) resumeNative_.store(false);
            visible(true);
            if (editing_) editing_->request_scan();
            applied = visible_;
            testDetail = " visible=" + std::string(visible_ ? "1" : "0");
            break;
        case CameraTestCommand::editor_page:
            applied = editor_.show(cmd.text) && visible_;
            if (applied && cmd.text == "movies") submit(ui::Command{Action::refreshMovies});
            if (applied && cmd.text == "director") submit(ui::Command{Action::directorRefreshScenes});
            testDetail = " page=" + cmd.text + " visible=" + (visible_ ? "1" : "0");
            break;
        case CameraTestCommand::editor_off:
            visible(false);
            applied = !visible_;
            testDetail = " visible=" + std::string(visible_ ? "1" : "0");
            break;
        case CameraTestCommand::clip_open_latest:
        case CameraTestCommand::clip_reopen: {
            const bool isReopen = cmd.kind == CameraTestCommand::clip_reopen;
            const bool justSaved = model_.status != "Clip saved.";
            modules_->flush_saves(model_);
            drain_save_events(frame);
            if (justSaved && model_.status == "Clip saved.") bufferSavedUntil_ = now_ + 3000000;
            if (editing_) editsCurrent = editing_->refresh_sync(model_);
            if (!model_.clips.empty()) {
                const ui::Clip* chosen = &model_.clips.front();
                if (isReopen && lastScriptClipId_) {
                    for (const auto& c : model_.clips) {
                        if (c.id == lastScriptClipId_) { chosen = &c; break; }
                    }
                }
                const ui::Clip target = *chosen;
                ui::Command open{Action::openClip};
                open.clip = target.id;
                resumeNative_.store(false);
                apply_edit_sync(open);
                applied = editing_ ? (model_.activeClip == target.id && model_.status.empty()) : true;
                const bool hasThumb = static_cast<bool>(target.preview);
                const uint64_t tHash = hash_preview(target.preview);
                const auto clipPath = find_clip_path(target.name);
                const auto cBytes = file_bytes(clipPath);
                auto thumbPath = clipPath;
                if (!thumbPath.empty()) thumbPath.replace_extension(L".bmp");
                const auto tBytes = file_bytes(thumbPath);
                detail = " clip=" + std::to_string(target.id) + " name=" + target.name;
                if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
                testDetail =
                    " clip=" + std::to_string(target.id) +
                    " name=" + target.name +
                    " duration_s=" + fmt_double(target.durationSeconds) +
                    " trim_start=" + fmt_double(model_.trimStartSeconds) +
                    " trim_end=" + fmt_double(model_.trimEndSeconds) +
                    " has_thumb=" + (hasThumb ? "1" : "0") +
                    " thumb_w=" + std::to_string(hasThumb ? ui::GalleryPreview::width : 0) +
                    " thumb_h=" + std::to_string(hasThumb ? ui::GalleryPreview::height : 0) +
                    " thumb_hash=" + fmt_hex(tHash) +
                    " thumb_bytes=" + std::to_string(tBytes) +
                    " has_picture=" + (target.hasPicture ? "1" : "0") +
                    " picture_pct=" + fmt_double(target.pictureCoveragePercent >= 0.f ? double(target.pictureCoveragePercent) : 0.0, 1) +
                    " file_bytes=" + std::to_string(cBytes) +
                    " clips=" + std::to_string(model_.clips.size());
                if (isReopen) {
                    const bool hadPrev = lastScriptClipId_ != 0;
                    const bool sameId = hadPrev && target.id == lastScriptClipId_;
                    const bool sameName = hadPrev && target.name == lastScriptClipName_;
                    const bool sameDur = hadPrev && std::abs(target.durationSeconds - lastScriptClipDuration_) < 1e-6;
                    const bool sameThumb = hadPrev && hasThumb == lastScriptClipHasThumb_ && tHash == lastScriptClipThumbHash_;
                    testDetail +=
                        " same_id=" + std::string(sameId ? "1" : "0") +
                        " same_name=" + std::string(sameName ? "1" : "0") +
                        " same_duration=" + std::string(sameDur ? "1" : "0") +
                        " same_thumb=" + std::string(sameThumb ? "1" : "0");
                }
                if (applied) {
                    lastScriptClipId_ = target.id;
                    lastScriptClipName_ = target.name;
                    lastScriptClipDuration_ = target.durationSeconds;
                    lastScriptClipHasThumb_ = hasThumb;
                    lastScriptClipThumbHash_ = tHash;
                }
            } else {
                detail = " clips=0";
                testDetail = " clips=0";
            }
            break;
        }
        case CameraTestCommand::play:
        case CameraTestCommand::pause: {
            if (editing_) editsCurrent = editing_->flush_sync(model_);
            const bool wantPlay = cmd.kind == CameraTestCommand::play;
            if (model_.activeClip) {
                if (model_.playing != wantPlay) {
                    ui::Command toggle{Action::togglePlayback};
                    toggle.clip = model_.activeClip;
                    toggle.project = model_.activeProject;
                    toggle.segment = model_.activeSegment;
                    toggle.value = wantPlay ? 1.0 : -1.0;
                    resumeNative_.store(false);
                    apply_edit_sync(toggle);
                }
                applied = editing_ ? (model_.playing == wantPlay) : true;
            }
            detail = " clip=" + std::to_string(model_.activeClip) +
                " playhead=" + fmt_double(model_.playheadSeconds) +
                " playing=" + (model_.playing ? "true" : "false");
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " segment=" + std::to_string(model_.activeSegment) +
                " playhead=" + fmt_double(model_.playheadSeconds) +
                " playing=" + (model_.playing ? "1" : "0") +
                " playback_pct=" + fmt_double(model_.playbackPercent, 1);
            break;
        }
        case CameraTestCommand::seek:
        case CameraTestCommand::scrub: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            const double before = model_.playheadSeconds;
            if (model_.activeClip) {
                if (cmd.kind == CameraTestCommand::scrub && model_.playing) {
                    ui::Command pauseCmd{Action::togglePlayback};
                    pauseCmd.clip = model_.activeClip;
                    pauseCmd.project = model_.activeProject;
                    pauseCmd.segment = model_.activeSegment;
                    apply_edit_sync(pauseCmd);
                }
                ui::Command seekCmd{Action::seek};
                seekCmd.clip = model_.activeClip;
                seekCmd.project = model_.activeProject;
                seekCmd.segment = model_.activeSegment;
                seekCmd.value = cmd.value;
                resumeNative_.store(false);
                apply_edit_sync(seekCmd);
                applied = editing_ ? model_.status.empty() : true;
            }
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " segment=" + std::to_string(model_.activeSegment) +
                " requested=" + fmt_double(cmd.value) +
                " before=" + fmt_double(before) +
                " after=" + fmt_double(model_.playheadSeconds) +
                " trim_start=" + fmt_double(model_.trimStartSeconds) +
                " trim_end=" + fmt_double(model_.trimEndSeconds) +
                " playing=" + (model_.playing ? "1" : "0");
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::step: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            const double before = model_.playheadSeconds;
            if (model_.activeClip) {
                const int count = std::abs(cmd.intArg);
                const double dir = cmd.intArg > 0 ? 1.0 : -1.0;
                bool ok = true;
                for (int i = 0; i < count && ok; ++i) {
                    ui::Command stepCmd{Action::stepFrame};
                    stepCmd.clip = model_.activeClip;
                    stepCmd.project = model_.activeProject;
                    stepCmd.segment = model_.activeSegment;
                    stepCmd.value = dir;
                    apply_edit_sync(stepCmd);
                    if (editing_ && !model_.status.empty()) ok = false;
                }
                applied = ok;
            }
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " segment=" + std::to_string(model_.activeSegment) +
                " delta=" + std::to_string(cmd.intArg) +
                " before=" + fmt_double(before) +
                " after=" + fmt_double(model_.playheadSeconds);
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::project_new: {
            if (editing_) {
                apply_edit_sync(ui::Command{Action::newProject});
                applied = model_.activeProject != 0 && model_.status.empty();
            }
            std::string projName;
            for (const auto& proj : model_.projects) {
                if (proj.id == model_.activeProject) { projName = proj.name; break; }
            }
            const auto projPath = find_project_path(model_.activeProject);
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " name=" + (projName.empty() ? std::string("none") : projName) +
                " projects=" + std::to_string(model_.projects.size());
            if (!projPath.empty()) testDetail += " path=" + projPath.u8string();
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::project_append_latest: {
            if (editing_ && model_.activeProject) {
                if (model_.clips.empty()) editsCurrent = editing_->refresh_sync(model_);
                if (!model_.clips.empty()) {
                    ui::Id clipId = model_.clips.front().id;
                    if (lastScriptClipId_) {
                        for (const auto& c : model_.clips) {
                            if (c.id == lastScriptClipId_) { clipId = c.id; break; }
                        }
                    }
                    const size_t before = model_.segments.size();
                    ui::Command appendCmd{Action::appendSegment};
                    appendCmd.project = model_.activeProject;
                    appendCmd.clip = clipId;
                    apply_edit_sync(appendCmd);
                    applied = model_.status.empty() && model_.segments.size() == before + 1;
                }
            }
            if (!model_.segments.empty()) {
                const auto& seg = model_.segments.back();
                testDetail = " project=" + std::to_string(model_.activeProject) +
                    " segment=" + std::to_string(seg.id) +
                    " seg_index=" + std::to_string(model_.segments.size() - 1) +
                    " segments=" + std::to_string(model_.segments.size()) +
                    " clip=" + std::to_string(seg.clip) +
                    " in_s=" + fmt_double(seg.inSeconds) +
                    " out_s=" + fmt_double(seg.outSeconds) +
                    " total_s=" + fmt_double(project_total_seconds(model_));
            } else {
                testDetail = " project=" + std::to_string(model_.activeProject) + " segments=0";
            }
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::project_save: {
            if (editing_ && model_.activeProject) {
                ui::Command saveCmd{Action::saveProject};
                saveCmd.project = model_.activeProject;
                apply_edit_sync(saveCmd);
                applied = model_.status.empty() || model_.status == "Project saved.";
            }
            const auto projPath = find_project_path(model_.activeProject);
            const auto bytes = file_bytes(projPath);
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " segments=" + std::to_string(model_.segments.size()) +
                " total_s=" + fmt_double(project_total_seconds(model_)) +
                " bytes=" + std::to_string(bytes);
            if (!projPath.empty()) testDetail += " path=" + projPath.u8string();
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::project_reopen: {
            const ui::Id projId = model_.activeProject;
            if (editing_ && projId) {
                ui::Command openCmd{Action::openProject};
                openCmd.project = projId;
                apply_edit_sync(openCmd);
                applied = model_.status.empty() && model_.activeProject == projId;
            }
            std::string trims;
            for (size_t i = 0; i < model_.segments.size(); ++i) {
                if (i) trims += ",";
                trims += fmt_double(model_.segments[i].inSeconds) + "-" + fmt_double(model_.segments[i].outSeconds);
            }
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " segments=" + std::to_string(model_.segments.size()) +
                " total_s=" + fmt_double(project_total_seconds(model_)) +
                " music_tracks=" + std::to_string(model_.projectAudio.music.size()) +
                " duck=" + (model_.projectAudio.duck_music ? "1" : "0") +
                " trims=" + (trims.empty() ? std::string("none") : trims);
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::segment_open: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            if (editing_ && model_.activeProject && idx < model_.segments.size()) {
                const ui::Id segId = model_.segments[idx].id;
                ui::Command openCmd{Action::openSegment};
                openCmd.project = model_.activeProject;
                openCmd.segment = segId;
                resumeNative_.store(false);
                apply_edit_sync(openCmd);
                applied = model_.status.empty() && model_.activeSegment == segId;
            }
            std::string speeds;
            for (size_t i = 0; i < model_.markers.size(); ++i) {
                if (i) speeds += ",";
                speeds += fmt_double(model_.markers[i].speedPercent, 1);
            }
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " segment=" + std::to_string(model_.activeSegment) +
                " seg_index=" + std::to_string(idx) +
                " clip=" + std::to_string(model_.activeClip) +
                " in_s=" + fmt_double(model_.trimStartSeconds) +
                " out_s=" + fmt_double(model_.trimEndSeconds) +
                " markers=" + std::to_string(model_.markers.size()) +
                " speeds=" + (speeds.empty() ? std::string("none") : speeds) +
                " cues=" + std::to_string(model_.cues.size());
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::segment_trim: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            if (editing_ && model_.activeProject && idx < model_.segments.size()) {
                const ui::Id segId = model_.segments[idx].id;
                if (model_.activeSegment != segId) {
                    ui::Command openCmd{Action::openSegment};
                    openCmd.project = model_.activeProject;
                    openCmd.segment = segId;
                    apply_edit_sync(openCmd);
                }
                if (model_.activeSegment == segId) {
                    ui::Command startCmd{Action::setTrimStart};
                    startCmd.clip = model_.activeClip;
                    startCmd.project = model_.activeProject;
                    startCmd.segment = segId;
                    startCmd.value = cmd.value;
                    ui::Command endCmd{Action::setTrimEnd};
                    endCmd.clip = model_.activeClip;
                    endCmd.project = model_.activeProject;
                    endCmd.segment = segId;
                    endCmd.value = cmd.value2;
                    if (cmd.value2 > model_.trimEndSeconds) {
                        apply_edit_sync(endCmd);
                        if (model_.status.empty()) apply_edit_sync(startCmd);
                    } else {
                        apply_edit_sync(startCmd);
                        if (model_.status.empty()) apply_edit_sync(endCmd);
                    }
                    applied = model_.status.empty() && idx < model_.segments.size() &&
                        std::abs(model_.segments[idx].inSeconds - cmd.value) < 0.002 &&
                        std::abs(model_.segments[idx].outSeconds - cmd.value2) < 0.002;
                }
            }
            const double inS = idx < model_.segments.size() ? model_.segments[idx].inSeconds : 0.0;
            const double outS = idx < model_.segments.size() ? model_.segments[idx].outSeconds : 0.0;
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " segment=" + std::to_string(idx < model_.segments.size() ? model_.segments[idx].id : 0) +
                " seg_index=" + std::to_string(idx) +
                " in_s=" + fmt_double(inS) +
                " out_s=" + fmt_double(outS) +
                " seg_dur_s=" + fmt_double(std::max(0.0, outS - inS)) +
                " total_s=" + fmt_double(project_total_seconds(model_));
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::segment_split: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            if (editing_ && model_.activeProject && idx < model_.segments.size()) {
                const size_t before = model_.segments.size();
                ui::Command splitCmd{Action::splitSegment};
                splitCmd.project = model_.activeProject;
                splitCmd.segment = model_.segments[idx].id;
                splitCmd.value = cmd.value;
                apply_edit_sync(splitCmd);
                applied = model_.status.empty() && model_.segments.size() == before + 1;
            }
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " seg_index=" + std::to_string(idx) +
                " cut_s=" + fmt_double(cmd.value) +
                " segments=" + std::to_string(model_.segments.size()) +
                " total_s=" + fmt_double(project_total_seconds(model_));
            if (applied && idx + 1 < model_.segments.size()) {
                testDetail += " left=" + fmt_double(model_.segments[idx].inSeconds) + "-" + fmt_double(model_.segments[idx].outSeconds) +
                    " right=" + fmt_double(model_.segments[idx + 1].inSeconds) + "-" + fmt_double(model_.segments[idx + 1].outSeconds);
            }
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::segment_duplicate: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            if (editing_ && model_.activeProject && idx < model_.segments.size()) {
                const size_t before = model_.segments.size();
                ui::Command dupCmd{Action::duplicateSegment};
                dupCmd.project = model_.activeProject;
                dupCmd.segment = model_.segments[idx].id;
                apply_edit_sync(dupCmd);
                applied = model_.status.empty() && model_.segments.size() == before + 1;
            }
            const ui::Id newId = (applied && idx + 1 < model_.segments.size()) ? model_.segments[idx + 1].id : 0;
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " seg_index=" + std::to_string(idx) +
                " new_segment=" + std::to_string(newId) +
                " segments=" + std::to_string(model_.segments.size()) +
                " total_s=" + fmt_double(project_total_seconds(model_));
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::segment_move: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            const int delta = cmd.value > 0 ? 1 : -1;
            const int targetSigned = cmd.intArg + delta;
            if (editing_ && model_.activeProject && idx < model_.segments.size() &&
                targetSigned >= 0 && static_cast<size_t>(targetSigned) < model_.segments.size()) {
                const ui::Id movedId = model_.segments[idx].id;
                ui::Command moveCmd{Action::moveSegment};
                moveCmd.project = model_.activeProject;
                moveCmd.segment = movedId;
                moveCmd.value = cmd.value;
                apply_edit_sync(moveCmd);
                applied = model_.status.empty() &&
                    static_cast<size_t>(targetSigned) < model_.segments.size() &&
                    model_.segments[static_cast<size_t>(targetSigned)].id == movedId;
            }
            std::string order;
            for (size_t i = 0; i < model_.segments.size(); ++i) {
                if (i) order += ",";
                order += std::to_string(model_.segments[i].id);
            }
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " from=" + std::to_string(idx) +
                " to=" + std::to_string(targetSigned) +
                " segments=" + std::to_string(model_.segments.size()) +
                " order=" + (order.empty() ? std::string("none") : order);
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::marker_add: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            ui::Id addedId = 0;
            if (model_.activeClip) {
                std::set<ui::Id> existing;
                for (const auto& m : model_.markers) existing.insert(m.id);
                const size_t before = model_.markers.size();
                ui::Command addCmd{Action::addMarker};
                addCmd.clip = model_.activeClip;
                addCmd.project = model_.activeProject;
                addCmd.segment = model_.activeSegment;
                addCmd.value = cmd.value;
                addCmd.settings.speedPercent = static_cast<float>(cmd.value2);
                apply_edit_sync(addCmd);
                applied = editing_ ? (model_.status.empty() && model_.markers.size() == before + 1) : true;
                for (const auto& m : model_.markers) {
                    if (!existing.count(m.id)) { addedId = m.id; break; }
                }
            }
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " segment=" + std::to_string(model_.activeSegment) +
                " marker=" + std::to_string(addedId) +
                " seconds=" + fmt_double(cmd.value) +
                " speed=" + fmt_double(cmd.value2, 1) +
                " markers=" + std::to_string(model_.markers.size());
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::cue_title:
        case CameraTestCommand::cue_fade:
        case CameraTestCommand::cue_dissolve:
        case CameraTestCommand::cue_transition: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (model_.activeClip) {
                const size_t before = model_.cues.size();
                ui::Command addCmd{Action::addCue};
                addCmd.clip = model_.activeClip;
                addCmd.project = model_.activeProject;
                addCmd.segment = model_.activeSegment;
                addCmd.cue = {cmd.cueKind, cmd.beginMs, cmd.endMs,
                              cmd.kind == CameraTestCommand::cue_title ? cmd.text : std::string{},
                              cmd.kind == CameraTestCommand::cue_title ? cmd.cueStyle : format::CueStyle{}};
                apply_edit_sync(addCmd);
                applied = editing_ ? (model_.status.empty() && model_.cues.size() == before + 1) : true;
            }
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " segment=" + std::to_string(model_.activeSegment) +
                " kind=" + std::string(cue_kind_name(cmd.cueKind)) +
                " begin_ms=" + std::to_string(cmd.beginMs) +
                " end_ms=" + std::to_string(cmd.endMs) +
                " cues=" + std::to_string(model_.cues.size());
            if (cmd.kind == CameraTestCommand::cue_title) testDetail += " text=" + cmd.text;
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::music_add: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (editing_ && model_.activeProject) {
                const size_t before = model_.projectAudio.music.size();
                ui::Command mixCmd{Action::setProjectAudio};
                mixCmd.project = model_.activeProject;
                mixCmd.projectAudio = model_.projectAudio;
                mixCmd.projectAudio.music.push_back(format::MusicTrack{
                    cmd.text, 0, 0, cmd.durationMs, cmd.fadeInMs, cmd.fadeOutMs, cmd.gainPercent});
                apply_edit_sync(mixCmd);
                applied = model_.status.empty() && model_.projectAudio.music.size() == before + 1;
            }
            bool exists = false;
            const auto bytes = file_bytes(fs::u8path(cmd.text), &exists);
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " gain=" + std::to_string(cmd.gainPercent) +
                " fade_in_ms=" + std::to_string(cmd.fadeInMs) +
                " fade_out_ms=" + std::to_string(cmd.fadeOutMs) +
                " duration_ms=" + std::to_string(cmd.durationMs) +
                " tracks=" + std::to_string(model_.projectAudio.music.size()) +
                " exists=" + (exists ? "1" : "0") +
                " bytes=" + std::to_string(bytes) +
                " path=" + cmd.text;
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::music_duck: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (editing_ && model_.activeProject) {
                ui::Command mixCmd{Action::setProjectAudio};
                mixCmd.project = model_.activeProject;
                mixCmd.projectAudio = model_.projectAudio;
                mixCmd.projectAudio.duck_music = cmd.flag;
                apply_edit_sync(mixCmd);
                applied = model_.status.empty() && model_.projectAudio.duck_music == cmd.flag;
            }
            testDetail = " project=" + std::to_string(model_.activeProject) +
                " duck=" + (model_.projectAudio.duck_music ? "1" : "0");
            detail = testDetail;
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            break;
        }
        case CameraTestCommand::export_clip: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (model_.activeProject && !model_.segments.empty()) {
                ui::Command exp{Action::exportProject};
                exp.project = model_.activeProject;
                applied = export_selection(exp);
                detail = " project=" + std::to_string(model_.activeProject);
                if (applied && !exportOutput_.empty()) detail += " output=" + exportOutput_.u8string();
                else if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
                testDetail = " target=project" + detail;
            } else if (model_.activeClip) {
                ui::Command exp{Action::exportClip};
                exp.clip = model_.activeClip;
                applied = export_selection(exp);
                detail = " clip=" + std::to_string(model_.activeClip);
                if (applied && !exportOutput_.empty()) detail += " output=" + exportOutput_.u8string();
                else if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
                testDetail = " target=clip" + detail;
            } else {
                detail = " clip=0 status=No active clip.";
                testDetail = " target=clip" + detail;
            }
            break;
        }
        case CameraTestCommand::export_project: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (model_.activeProject && !model_.segments.empty()) {
                ui::Command exp{Action::exportProject};
                exp.project = model_.activeProject;
                applied = export_selection(exp);
            } else {
                model_.status = "No active project with segments.";
            }
            testDetail = " target=project project=" + std::to_string(model_.activeProject) +
                " segments=" + std::to_string(model_.segments.size()) +
                " total_s=" + fmt_double(project_total_seconds(model_)) +
                " music_tracks=" + std::to_string(model_.projectAudio.music.size());
            if (applied && !exportOutput_.empty()) testDetail += " output=" + exportOutput_.u8string();
            else if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::export_cancel: {
            const bool active = export_epoch_ != 0 && exporter_ != nullptr;
            const auto outputCopy = exportOutput_;
            if (active) {
                exporter_->cancel();
                applied = true;
            } else if (waitingExport_) {
                waitingExport_.reset();
                lastExportPhase_ = "cancelled";
                applied = true;
            }
            testDetail = " active=" + std::string(active ? "1" : "0");
            if (!outputCopy.empty()) testDetail += " output=" + outputCopy.u8string();
            detail = testDetail;
            break;
        }
        case CameraTestCommand::export_still: {
            stills::Result res;
            std::string err;
            bool usedEditing = false;
            applied = save_still_shared(res, err, usedEditing);
            testDetail = " clip=" + std::to_string(model_.activeClip) +
                " playhead=" + fmt_double(model_.playheadSeconds);
            if (applied) {
                lastExportPhase_ = "complete";
                lastExportOutput_ = res.path;
                lastExportFrames_ = 1;
                lastExportTotal_ = 1;
                bool exists = false;
                const auto bytes = file_bytes(res.path, &exists);
                if (!res.path.empty()) {
                    testDetail += " size=" + std::to_string(res.width) + "x" + std::to_string(res.height) +
                        " bytes=" + std::to_string(bytes) +
                        " output=" + res.path.u8string() +
                        " still=" + res.path.u8string();
                    log_script("TEST export_done ok present=" + std::to_string(frame) +
                        " phase=complete frames=1 total=1 exists=" + (exists ? "1" : "0") +
                        " bytes=" + std::to_string(bytes) +
                        " still=" + res.path.u8string() +
                        " output=" + res.path.u8string());
                }
            } else {
                lastExportPhase_ = "failed";
                lastExportOutput_.clear();
                lastExportFrames_ = 0;
                lastExportTotal_ = 1;
                if (!err.empty()) testDetail += " status=" + err;
                else if (!model_.status.empty()) testDetail += " status=" + model_.status;
            }
            detail = testDetail;
            break;
        }
        case CameraTestCommand::settings_set: {
            if (settingsWrite_.valid()) (void)settingsWrite_.get();
            if (!settingsPath_.empty()) {
                auto next = draft_;
                if (cmd.key == "language") next.language = cmd.text;
                else if (cmd.key == "fps") next.fps = cmd.intArg;
                else if (cmd.key == "codec") next.codec = cmd.intArg;
                else if (cmd.key == "buffer_seconds") next.bufferSeconds = cmd.intArg;
                else if (cmd.key == "capture_percent") next.capturePercent = cmd.intArg;
                else if (cmd.key == "preview_percent") next.previewPercent = cmd.intArg;
                else if (cmd.key == "scene_max_peds") next.sceneMaxPeds = cmd.intArg;
                else if (cmd.key == "scene_max_vehicles") next.sceneMaxVehicles = cmd.intArg;
                else if (cmd.key == "scene_max_props") next.sceneMaxProps = cmd.intArg;
                else if (cmd.key == "quality") next.quality = cmd.intArg;
                else if (cmd.key == "motion_blur") next.motionBlur = cmd.intArg;
                else if (cmd.key == "letterbox") next.letterbox = cmd.intArg;
                else if (cmd.key == "film_grain") next.filmGrain = cmd.intArg;
                else if (cmd.key == "export_chapters") next.exportChapters = (cmd.intArg != 0);
                else if (cmd.key == "ui_scale") next.uiScalePercent = cmd.intArg;
                else if (cmd.key == "rec_indicator") next.recIndicator = cmd.intArg;
                const auto res = settings::save(settingsPath_, next);
                if (res == settings::Result::ok) {
                    draft_ = next;
                    if (langDir_.empty()) langDir_ = settingsPath_.parent_path() / L"ReplayEditor/lang";
                    apply_active_settings(next);
                    applied = true;
                } else {
                    model_.status = "Could not save ReplayEditor.settings.";
                }
            } else {
                model_.status = "Settings path unavailable.";
            }
            testDetail = " key=" + cmd.key + " value=" + cmd.text;
            if (!settingsPath_.empty()) testDetail += " path=" + settingsPath_.u8string();
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::settings_readback: {
            if (settingsWrite_.valid()) (void)settingsWrite_.get();
            settings::Values disk;
            settings::Result res = settings::Result::missing;
            if (!settingsPath_.empty()) {
                res = settings::load(settingsPath_, disk);
                applied = (res == settings::Result::ok);
            }
            const bool matchesDraft = applied &&
                disk.language == draft_.language &&
                disk.fps == draft_.fps &&
                disk.codec == draft_.codec &&
                disk.bufferSeconds == draft_.bufferSeconds &&
                disk.capturePercent == draft_.capturePercent &&
                disk.previewPercent == draft_.previewPercent &&
                disk.sceneMaxPeds == draft_.sceneMaxPeds &&
                disk.sceneMaxVehicles == draft_.sceneMaxVehicles &&
                disk.sceneMaxProps == draft_.sceneMaxProps &&
                disk.quality == draft_.quality &&
                disk.motionBlur == draft_.motionBlur &&
                disk.letterbox == draft_.letterbox &&
                disk.filmGrain == draft_.filmGrain &&
                disk.exportChapters == draft_.exportChapters &&
                disk.uiScalePercent == draft_.uiScalePercent &&
                disk.recIndicator == draft_.recIndicator;
            const auto bytes = file_bytes(settingsPath_);
            const char* codecName = (disk.codec >= 0 && static_cast<size_t>(disk.codec) < std::size(settings::codecs))
                ? settings::codecs[disk.codec] : "invalid";
            const char* translatedClips = label("home.recorded_clips", "Recorded Clips");
            testDetail =
                " language=" + disk.language +
                " fps=" + std::to_string(disk.fps) +
                " codec=" + std::string(codecName) +
                " buffer_seconds=" + std::to_string(disk.bufferSeconds) +
                " capture_percent=" + std::to_string(disk.capturePercent) +
                " preview_percent=" + std::to_string(disk.previewPercent) +
                " matches_draft=" + (matchesDraft ? "1" : "0") +
                " scene_max_peds=" + std::to_string(disk.sceneMaxPeds) +
                " scene_max_vehicles=" + std::to_string(disk.sceneMaxVehicles) +
                " scene_max_props=" + std::to_string(disk.sceneMaxProps) +
                " quality=" + std::to_string(disk.quality) +
                " motion_blur=" + std::to_string(disk.motionBlur) +
                " letterbox=" + std::to_string(disk.letterbox) +
                " film_grain=" + std::to_string(disk.filmGrain) +
                " ui_scale=" + std::to_string(disk.uiScalePercent) +
                " ui_label=" + std::string(translatedClips ? translatedClips : "") +
                " bytes=" + std::to_string(bytes);
            if (!settingsPath_.empty()) testDetail += " path=" + settingsPath_.u8string();
            detail = testDetail;
            break;
        }
        case CameraTestCommand::export_wait:
            break;
        case CameraTestCommand::still_save: {
            stills::Result res;
            std::string err;
            bool usedEditing = false;
            applied = save_still_shared(res, err, usedEditing);
            if (usedEditing) {
                if (applied) {
                    const auto bytes = file_bytes(res.path);
                    detail = " path=" + res.path.u8string() +
                             " size=" + std::to_string(res.width) + "x" + std::to_string(res.height);
                    testDetail = " clip=" + std::to_string(model_.activeClip) +
                                 " playhead=" + fmt_double(model_.playheadSeconds) +
                                 " size=" + std::to_string(res.width) + "x" + std::to_string(res.height) +
                                 " bytes=" + std::to_string(bytes) +
                                 " path=" + res.path.u8string();
                } else {
                    detail = " status=" + err;
                    testDetail = " clip=" + std::to_string(model_.activeClip) + " status=" + err;
                }
            } else if (applied) {
                detail = " clip=" + std::to_string(model_.activeClip);
                testDetail = detail;
            } else {
                detail = " clip=0 status=" + err;
                testDetail = detail;
            }
            break;
        }
        case CameraTestCommand::movies_list: {
            if (editing_) editsCurrent = editing_->refresh_sync(model_);
            applied = true;
            detail = " count=" + std::to_string(model_.movies.size());
            if (!model_.movies.empty()) {
                detail += " names=";
                for (size_t i = 0; i < model_.movies.size(); ++i) {
                    if (i) detail.push_back(',');
                    for (char ch : model_.movies[i].name)
                        detail.push_back((ch == '\r' || ch == '\n') ? ' ' : ch);
                }
            }
            testDetail = detail;
            break;
        }
        case CameraTestCommand::audio_lanes: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (editing_ && !model_.activeProject) {
                const auto prevClip = model_.activeClip;
                ui::Command makeProj{Action::newProject};
                modules_->edit(makeProj, model_);
                editing_->edit(makeProj, model_);
                editsCurrent = editing_->flush_sync(model_);
                if (model_.activeProject && prevClip) {
                    ui::Command append{Action::appendSegment};
                    append.project = model_.activeProject;
                    append.clip = prevClip;
                    modules_->edit(append, model_);
                    editing_->edit(append, model_);
                    editsCurrent = editing_->flush_sync(model_);
                    if (!model_.segments.empty()) {
                        ui::Command openSeg{Action::openSegment};
                        openSeg.project = model_.activeProject;
                        openSeg.segment = model_.segments.front().id;
                        modules_->edit(openSeg, model_);
                        editing_->edit(openSeg, model_);
                        editsCurrent = editing_->flush_sync(model_);
                    }
                }
            }
            if (model_.activeProject) {
                auto next = model_.projectAudio;
                const auto prevScore = next.music.size();
                const auto prevAmb = next.ambience.size();
                const auto prevFx = next.effects.size();
                next.music.push_back({cmd.paths[0], 0, 0, 5000, 100, 100, 100});
                next.ambience.push_back({cmd.paths[1], 0, 5000, 0, 0, 100, 100, 100, 100});
                next.effects.push_back({cmd.paths[2], 500, 0, 0, 0, 0, 100});
                try {
                    format::validate_audio_mix(next);
                    ui::Command setMix{Action::setProjectAudio};
                    setMix.project = model_.activeProject;
                    setMix.projectAudio = std::move(next);
                    modules_->edit(setMix, model_);
                    if (editing_) {
                        editing_->edit(setMix, model_);
                        editsCurrent = editing_->flush_sync(model_);
                        ui::Command saveProj{Action::saveProject};
                        saveProj.project = model_.activeProject;
                        editing_->edit(saveProj, model_);
                        editsCurrent = editing_->flush_sync(model_);
                        applied = model_.projectAudio.music.size() == prevScore + 1 &&
                                  model_.projectAudio.ambience.size() == prevAmb + 1 &&
                                  model_.projectAudio.effects.size() == prevFx + 1;
                    } else {
                        applied = true;
                    }
                } catch (const std::exception& e) {
                    model_.status = e.what();
                    applied = false;
                }
            }
            detail = " project=" + std::to_string(model_.activeProject) +
                " score=" + std::to_string(model_.projectAudio.music.size()) +
                " ambience=" + std::to_string(model_.projectAudio.ambience.size()) +
                " effects=" + std::to_string(model_.projectAudio.effects.size());
            if (!applied && !model_.status.empty()) detail += " status=" + model_.status;
            testDetail = detail;
            break;
        }
        case CameraTestCommand::look:
        case CameraTestCommand::dolly_add:
        case CameraTestCommand::dolly_export:
        case CameraTestCommand::dolly_world:
        case CameraTestCommand::dolly_length:
            applied = run_frozen_script_command(cmd, frame, detail);
            testDetail = detail;
            break;
        case CameraTestCommand::scene_enter: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            applied = enter_scene_replay();
            const auto sum = sceneHost_->summary();
            testDetail =
                " clip=" + std::to_string(model_.activeClip) +
                " has_track=" + (model_.clipHasSceneTrack ? "1" : "0") +
                " caps=" + fmt_hex(v4Api_ ? v4Api_->scene_capabilities : 0) +
                " lease=" + std::to_string(sum.lease_id) +
                " puppets_total=" + std::to_string(sum.total) +
                " puppets_ready=" + std::to_string(sum.ready) +
                " puppets_pending=" + std::to_string(sum.pending) +
                " puppets_failed=" + std::to_string(sum.failed) +
                " statuses=" + sum.format_statuses() +
                (sum.failed ? (" failures=" + sum.format_failures()) : std::string{}) +
                (sum.skipped_uncreatable ? (" skipped=" + std::to_string(sum.skipped_uncreatable)) : std::string{}) +
                " playhead=" + fmt_double(model_.playheadSeconds) +
                " active=" + (sceneActive_.load() ? "1" : "0");
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::scene_seek:
        case CameraTestCommand::scene_play:
            break;
        case CameraTestCommand::scene_pause: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (sceneActive_.load() && model_.activeClip && sceneLease_ &&
                sceneHost_->active_lease() == sceneLease_) {
                if (model_.playing) {
                    ui::Command toggle{Action::togglePlayback};
                    toggle.clip = model_.activeClip;
                    toggle.project = model_.activeProject;
                    toggle.segment = model_.activeSegment;
                    toggle.value = -1.0;
                    resumeNative_.store(false);
                    apply_edit_sync(toggle);
                }
                applied = (editing_ ? !model_.playing : true) &&
                          step_scene_replay(model_.playheadSeconds, false);
            }
            const auto sum = sceneHost_->summary();
            testDetail =
                " lease=" + std::to_string(sum.lease_id) +
                " playhead=" + fmt_double(model_.playheadSeconds) +
                " playing=" + (model_.playing ? "1" : "0") +
                " playback_pct=" + fmt_double(model_.playbackPercent, 1) +
                " puppets_total=" + std::to_string(sum.total) +
                " puppets_ready=" + std::to_string(sum.ready) +
                " puppets_pending=" + std::to_string(sum.pending) +
                " puppets_failed=" + std::to_string(sum.failed) +
                " statuses=" + sum.format_statuses() +
                (sum.failed ? (" failures=" + sum.format_failures()) : std::string{}) +
                (sum.skipped_uncreatable ? (" skipped=" + std::to_string(sum.skipped_uncreatable)) : std::string{}) +
                " active=" + (sceneActive_.load() ? "1" : "0");
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::scene_exit: {
            const auto prevLease = sceneLease_;
            const auto beforeSum = sceneHost_->summary();
            applied = exit_scene_replay();
            const auto afterSum = sceneHost_->summary();
            testDetail =
                " prev_lease=" + std::to_string(prevLease) +
                " lease=" + std::to_string(afterSum.lease_id) +
                " prev_puppets=" + std::to_string(beforeSum.total) +
                " puppets_total=" + std::to_string(afterSum.total) +
                " puppets_ready=" + std::to_string(afterSum.ready) +
                " puppets_pending=" + std::to_string(afterSum.pending) +
                " puppets_failed=" + std::to_string(afterSum.failed) +
                " statuses=" + afterSum.format_statuses() +
                " cleaned=" + ((afterSum.total == 0 && afterSum.lease_id == 0) ? "1" : "0") +
                " active=" + (sceneActive_.load() ? "1" : "0");
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::scene_export: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            applied = export_scene_clip();
            const auto sum = sceneHost_->summary();
            const auto sjob = std::atomic_load(&sceneExport_);
            testDetail =
                " clip=" + std::to_string(model_.activeClip) +
                " lease=" + std::to_string(sum.lease_id) +
                " total_frames=" + std::to_string(sjob ? sjob->totalFrames : 0) +
                " puppets_total=" + std::to_string(sum.total) +
                " puppets_ready=" + std::to_string(sum.ready) +
                " puppets_pending=" + std::to_string(sum.pending) +
                " puppets_failed=" + std::to_string(sum.failed) +
                " statuses=" + sum.format_statuses() +
                (sum.failed ? (" failures=" + sum.format_failures()) : std::string{}) +
                (sum.skipped_uncreatable ? (" skipped=" + std::to_string(sum.skipped_uncreatable)) : std::string{});
            if (applied && !exportOutput_.empty()) testDetail += " output=" + exportOutput_.u8string();
            else if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::actor_list: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            applied = model_.activeClip != 0 && model_.clipHasSceneTrack;
            std::string listStr;
            for (size_t i = 0; i < model_.sceneActors.size(); ++i) {
                const auto& a = model_.sceneActors[i];
                if (i) listStr += ",";
                const char* kind = a.isPlayer ? "player" : (a.kind == 1 ? "ped" : (a.kind == 2 ? "vehicle" : "prop"));
                listStr += std::to_string(i) + ":" + kind + ":" + std::to_string(a.id) +
                    ":0x" + fmt_hex(a.modelHash) + ":" + fmt_double(a.firstSeconds, 2) + "-" + fmt_double(a.lastSeconds, 2);
            }
            testDetail =
                " clip=" + std::to_string(model_.activeClip) +
                " count=" + std::to_string(model_.sceneActors.size()) +
                " selected=" + std::to_string(model_.selectedActor) +
                " actors=" + (listStr.empty() ? std::string("none") : listStr);
            detail = testDetail;
            break;
        }
        case CameraTestCommand::actor_pick: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            const ui::SceneActor* chosen = nullptr;
            size_t chosenIdx = 0;
            if (model_.activeClip && !model_.sceneActors.empty()) {
                if (cmd.text == "player") {
                    for (size_t i = 0; i < model_.sceneActors.size(); ++i) {
                        if (model_.sceneActors[i].isPlayer) { chosen = &model_.sceneActors[i]; chosenIdx = i; break; }
                    }
                    if (!chosen) { chosen = &model_.sceneActors.front(); chosenIdx = 0; }
                } else {
                    uint64_t num = 0;
                    auto r = std::from_chars(cmd.text.data(), cmd.text.data() + cmd.text.size(), num);
                    if (r.ec == std::errc{}) {
                        if (num < model_.sceneActors.size()) {
                            chosen = &model_.sceneActors[static_cast<size_t>(num)];
                            chosenIdx = static_cast<size_t>(num);
                        } else {
                            for (size_t i = 0; i < model_.sceneActors.size(); ++i) {
                                if (model_.sceneActors[i].id == num) { chosen = &model_.sceneActors[i]; chosenIdx = i; break; }
                            }
                        }
                    }
                }
            }
            if (chosen) {
                const ui::SceneActor copy = *chosen;
                ui::Command focusCmd{Action::focusActor};
                focusCmd.clip = model_.activeClip;
                focusCmd.project = model_.activeProject;
                focusCmd.segment = model_.activeSegment;
                focusCmd.actor = copy.id;
                apply_edit_sync(focusCmd);
                applied = model_.status.empty() && model_.selectedActor == copy.id;
                if (applied && sceneActive_.load()) {
                    step_scene_replay(model_.playheadSeconds, true);
                    focus_scene_actor(copy.id, model_.playheadSeconds);
                }
                const char* kind = copy.isPlayer ? "player" : (copy.kind == 1 ? "ped" : (copy.kind == 2 ? "vehicle" : "prop"));
                testDetail =
                    " index=" + std::to_string(chosenIdx) +
                    " actor=" + std::to_string(copy.id) +
                    " kind=" + kind +
                    " model=0x" + fmt_hex(copy.modelHash) +
                    " alive=" + fmt_double(copy.firstSeconds, 2) + "-" + fmt_double(copy.lastSeconds, 2) +
                    " playhead=" + fmt_double(model_.playheadSeconds);
            } else {
                testDetail = " arg=" + cmd.text + " count=" + std::to_string(model_.sceneActors.size());
            }
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::shot_add: {
            const ui::SceneActor* actor = nullptr;
            for (const auto& a : model_.sceneActors) {
                if ((cmd.text == "player" && a.isPlayer) || (cmd.text == "picked" && a.id == model_.selectedActor) ||
                    cmd.text == std::to_string(a.id)) { actor = &a; break; }
            }
            if (actor && model_.activeClip) {
                replay_editor::film::Subject subject;
                subject.target = {actor->id, 0};
                subject.vehicle = actor->kind == 2;
                subject.heading = actor->rotation.z;
                for (int i = 0; i < replay_editor::film::moveCount; ++i) {
                    const auto move = replay_editor::film::Move(i);
                    if (cmd.key != replay_editor::film::name(move)) continue;
                    ui::Command place{Action::setMarkers};
                    place.clip = model_.activeClip;
                    place.project = model_.activeProject;
                    place.segment = model_.activeSegment;
                    place.markers = replay_editor::film::place(model_.markers,
                        replay_editor::film::make(move, subject, cmd.value, cmd.value2, {}));
                    const auto wanted = place.markers.size();
                    if (sceneActive_.load()) {
                        std::lock_guard lock(sceneCameraMutex_);
                        sceneFocusPose_.reset();
                    }
                    apply_edit_sync(place);
                    applied = model_.status.empty() && model_.markers.size() == wanted;
                }
            }
            testDetail = " move=" + cmd.key + " actor=" + (actor ? std::to_string(actor->id) : std::string("none")) +
                " from=" + fmt_double(cmd.value) + " to=" + fmt_double(cmd.value2) +
                " markers=" + std::to_string(model_.markers.size());
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::marker3d_add: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            ui::Id addedId = 0;
            ui::Id resolvedActor = 0;
            auto resolve_actor = [&](const std::string& token) -> ui::Id {
                if (model_.sceneActors.empty()) return 0;
                if (token.empty() || token == "picked" || token == "selected") {
                    if (model_.selectedActor) return model_.selectedActor;
                    return model_.sceneActors.front().id;
                }
                if (token == "player") {
                    for (const auto& a : model_.sceneActors) if (a.isPlayer) return a.id;
                    return model_.sceneActors.front().id;
                }
                uint64_t num = 0;
                auto r = std::from_chars(token.data(), token.data() + token.size(), num);
                if (r.ec == std::errc{}) {
                    if (num < model_.sceneActors.size()) return model_.sceneActors[static_cast<size_t>(num)].id;
                    for (const auto& a : model_.sceneActors) if (a.id == num) return a.id;
                }
                return 0;
            };
            ui::Marker m{};
            m.speedPercent = static_cast<float>(cmd.speedArg);
            m.fieldOfView = static_cast<float>(cmd.fovArg);
            m.blurPercent = static_cast<float>(cmd.dofArg);
            m.shakePercent = static_cast<float>(cmd.shakeArg);
            m.presetDistanceMeters = static_cast<float>(cmd.distArg);
            m.rotationDegrees[0] = static_cast<float>(cmd.pitchArg);
            m.rotationDegrees[2] = static_cast<float>(cmd.yawArg);
            if (cmd.hasPosArg) std::copy_n(cmd.posArg.begin(), 3, m.position);
            if (cmd.blendArg == "cut") m.blend = ui::Blend::cut;
            else if (cmd.blendArg == "linear") m.blend = ui::Blend::linear;
            else if (cmd.blendArg == "smooth") m.blend = ui::Blend::smooth;
            else if (cmd.blendArg == "spline") m.blend = ui::Blend::spline;
            else if (cmd.blendArg == "ease") m.blend = ui::Blend::ease;
            else if (cmd.blendArg == "dolly") m.blend = ui::Blend::dolly;
            else if (cmd.blendArg == "film") { m.blend = ui::Blend::film; m.film.emplace().keepClear = true; }
            else m.blend = (cmd.key == "dolly") ? ui::Blend::dolly : ui::Blend::linear;

            uint64_t resolvedBone = 0;
            if (cmd.boneArg == "pelvis") resolvedBone = tracks::bone_id_pelvis;
            else if (cmd.boneArg == "spine") resolvedBone = tracks::bone_id_spine;
            else if (cmd.boneArg == "head") resolvedBone = tracks::bone_id_head;
            else if (cmd.boneArg == "hand_l") resolvedBone = tracks::bone_id_hand_l;
            else if (cmd.boneArg == "hand_r") resolvedBone = tracks::bone_id_hand_r;

            bool needsActor = false;
            bool isAttach = false;
            bool isTargetLookAt = false;
            if (cmd.key == "recorded" || cmd.key == "game") {
                m.camera = ui::Camera::recorded;
            } else if (cmd.key == "free" || cmd.key == "dolly") {
                m.camera = ui::Camera::free;
                if (!cmd.hasPosArg && generation_.load()) {
                    std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
                    if (lock && sampleGeneration_ == generation_.load()) {
                        std::copy_n(flightMarker_.position, 3, m.position);
                        std::copy_n(flightMarker_.rotationDegrees, 3, m.rotationDegrees);
                        if (cmd.fovArg == 60.0) m.fieldOfView = flightMarker_.fieldOfView;
                    }
                } else if (!cmd.hasPosArg) {
                    std::optional<freecam::camera::Pose> seedPose;
                    {
                        std::lock_guard lock(sceneCameraMutex_);
                        if (sceneFocusPose_ && freecam::camera::valid(*sceneFocusPose_)) seedPose = sceneFocusPose_;
                        else if (sceneRecordedCamera_ && freecam::camera::valid(*sceneRecordedCamera_)) seedPose = sceneRecordedCamera_;
                    }
                    if (!seedPose && model_.recordedCamera) {
                        m.position[0] = model_.recordedCamera->position.x;
                        m.position[1] = model_.recordedCamera->position.y;
                        m.position[2] = model_.recordedCamera->position.z;
                        m.rotationDegrees[0] = model_.recordedCamera->rotation.x;
                        m.rotationDegrees[1] = model_.recordedCamera->rotation.y;
                        m.rotationDegrees[2] = model_.recordedCamera->rotation.z;
                    } else if (seedPose) {
                        std::copy(seedPose->position.begin(), seedPose->position.end(), m.position);
                        const auto rot = freecam::Controller::angles(*seedPose);
                        m.rotationDegrees[0] = rot.x;
                        m.rotationDegrees[1] = rot.y;
                        m.rotationDegrees[2] = rot.z;
                        if (cmd.fovArg == 60.0) m.fieldOfView = seedPose->vertical_fov_degrees;
                    }
                }
                if (!cmd.text.empty()) {
                    resolvedActor = resolve_actor(cmd.text);
                    if (resolvedActor) m.lookAt = {resolvedActor, resolvedBone};
                }
            } else if (cmd.key == "orbit") {
                m.camera = ui::Camera::back;
                needsActor = true;
                if (cmd.yawArg == 0.0) m.rotationDegrees[2] = 35.0f;
                if (cmd.distArg == 3.0) m.presetDistanceMeters = 4.0f;
            } else if (cmd.key == "behind" || cmd.key == "back") {
                m.camera = ui::Camera::back;
                needsActor = true;
            } else if (cmd.key == "side") {
                m.camera = ui::Camera::side;
                needsActor = true;
            } else if (cmd.key == "front") {
                m.camera = ui::Camera::front;
                needsActor = true;
            } else if (cmd.key == "top") {
                m.camera = ui::Camera::top;
                needsActor = true;
            } else if (cmd.key == "target" || cmd.key == "look_at" || cmd.key == "lookat") {
                m.camera = ui::Camera::lookAt;
                needsActor = true;
                isTargetLookAt = true;
                if (!cmd.hasPosArg) { m.position[1] = -4.0f; m.position[2] = 1.5f; }
            } else if (cmd.key == "attach" || cmd.key == "attached") {
                m.camera = ui::Camera::attached;
                needsActor = true;
                isAttach = true;
                if (!cmd.hasPosArg) {
                    m.position[1] = resolvedBone ? -1.2f : -3.0f;
                    m.position[2] = resolvedBone ? 0.15f : 1.2f;
                }
            }

            bool actorOk = true;
            if (needsActor) {
                resolvedActor = resolve_actor(cmd.text);
                if (!resolvedActor) actorOk = false;
                else if (isAttach) m.attach = {resolvedActor, resolvedBone};
                else m.lookAt = {resolvedActor, resolvedBone};
            }
            if (isTargetLookAt && actorOk && resolvedActor) {
                // Camera::lookAt without attach uses m.position as world-space tripod coordinates.
                // Anchor the requested (or default) offset relative to the target actor's world
                // position at the marker timestamp so large world coordinates never pull the
                // camera toward the world origin (0,0,0).
                std::optional<std::array<float, 3>> anchorPos;
                std::shared_ptr<const tracks::SceneTrack> track = sceneTrack_;
                if (!track && editing_) track = editing_->active_scene_track();
                if (track && !track->empty()) {
                    SceneTrackResolver resolver(track.get());
                    if (auto xf = resolver.resolve_target({resolvedActor, resolvedBone}, cmd.value)) {
                        anchorPos = std::array<float, 3>{xf->position.x, xf->position.y, xf->position.z};
                    }
                }
                if (!anchorPos) {
                    for (const auto& a : model_.sceneActors) {
                        if (a.id == resolvedActor && a.position) {
                            anchorPos = std::array<float, 3>{
                                float((*a.position)[0]), float((*a.position)[1]), float((*a.position)[2])};
                            break;
                        }
                    }
                }
                if (!anchorPos && model_.recordedCamera) {
                    anchorPos = std::array<float, 3>{
                        model_.recordedCamera->position.x,
                        model_.recordedCamera->position.y,
                        model_.recordedCamera->position.z};
                }
                if (anchorPos) {
                    m.position[0] += (*anchorPos)[0];
                    m.position[1] += (*anchorPos)[1];
                    m.position[2] += (*anchorPos)[2];
                } else {
                    // Fallback: attach tripod offset to actor root rather than leaving near origin.
                    m.attach = {resolvedActor, 0};
                }
            }
            if (cmd.focusArg >= 0.0) m.focusMeters = static_cast<float>(cmd.focusArg);
            else m.focusMeters = (resolvedActor != 0) ? 0.0f : 5.0f;
            if (!cmd.shakePresetArg.empty()) {
                m.shakePreset = parse_shake_preset(cmd.shakePresetArg);
                if (m.shakePreset != ui::ShakePreset::none && m.shakePercent <= 0.f)
                    m.shakePercent = 35.f;
            }
            m.shakeFrequencyHz = static_cast<float>(cmd.shakeHzArg);
            m.shakeSeed = cmd.shakeSeedArg;

            if (model_.activeClip && actorOk) {
                std::set<ui::Id> existing;
                for (const auto& existingMarker : model_.markers) existing.insert(existingMarker.id);
                const size_t before = model_.markers.size();
                ui::Command addCmd{Action::addMarker};
                addCmd.clip = model_.activeClip;
                addCmd.project = model_.activeProject;
                addCmd.segment = model_.activeSegment;
                addCmd.value = cmd.value;
                addCmd.settings = m;
                if (sceneActive_.load()) {
                    std::lock_guard lock(sceneCameraMutex_);
                    sceneFocusPose_.reset();
                }
                apply_edit_sync(addCmd);
                applied = editing_ ? (model_.status.empty() && model_.markers.size() == before + 1) : true;
                for (const auto& cur : model_.markers) {
                    if (!existing.count(cur.id)) { addedId = cur.id; break; }
                }
            }
            testDetail =
                " clip=" + std::to_string(model_.activeClip) +
                " marker=" + std::to_string(addedId) +
                " seconds=" + fmt_double(cmd.value) +
                " mode=" + cmd.key +
                " actor=" + std::to_string(resolvedActor) +
                " speed=" + fmt_double(m.speedPercent, 1) +
                " focus=" + fmt_double(m.focusMeters, 2) +
                " dof=" + fmt_double(m.blurPercent, 1) +
                " shake=" + fmt_double(m.shakePercent, 1) +
                " markers=" + std::to_string(model_.markers.size());
            if (!applied && !actorOk) testDetail += " status=Actor not found.";
            else if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::segment_mode: {
            const auto idx = static_cast<size_t>(cmd.intArg);
            if (editing_ && model_.activeProject && idx < model_.segments.size()) {
                const ui::Id segId = model_.segments[idx].id;
                ui::Command modeCmd{Action::setSegmentMode};
                modeCmd.project = model_.activeProject;
                modeCmd.segment = segId;
                modeCmd.clip = model_.segments[idx].clip;
                modeCmd.value = cmd.flag ? 1.0 : 0.0;
                apply_edit_sync(modeCmd);
                applied = model_.status.empty() && idx < model_.segments.size() &&
                    model_.segments[idx].useSceneReplay == cmd.flag;
            }
            testDetail =
                " project=" + std::to_string(model_.activeProject) +
                " seg_index=" + std::to_string(idx) +
                " mode=" + (cmd.flag ? "3d" : "picture");
            if (idx < model_.segments.size())
                testDetail += " segment=" + std::to_string(model_.segments[idx].id) +
                    " has_3d=" + (model_.segments[idx].hasSceneTrack ? "1" : "0");
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::scene_still:
            break;
        case CameraTestCommand::export_options: {
            if (cmd.optPreset >= 0 && static_cast<size_t>(cmd.optPreset) < exporting::presets.size())
                model_.exportPreset = static_cast<exporting::Preset>(cmd.optPreset);
            if (cmd.optCodec >= 0 && static_cast<size_t>(cmd.optCodec) < std::size(settings::codecs)) {
                modules_->exportDefaults.codec = static_cast<exporting::Codec>(cmd.optCodec);
                activeSettings_.codec = cmd.optCodec;
                draft_.codec = cmd.optCodec;
            }
            if (cmd.optQuality >= 0 && static_cast<size_t>(cmd.optQuality) < std::size(settings::qualities)) {
                modules_->exportDefaults.quality = static_cast<exporting::Quality>(cmd.optQuality);
                activeSettings_.quality = cmd.optQuality;
                draft_.quality = cmd.optQuality;
            }
            if (cmd.optBlur >= 0 && static_cast<size_t>(cmd.optBlur) < std::size(settings::motionBlurs)) {
                modules_->exportDefaults.motionBlur = static_cast<exporting::MotionBlur>(cmd.optBlur);
                activeSettings_.motionBlur = cmd.optBlur;
                draft_.motionBlur = cmd.optBlur;
            }
            if (cmd.optLetterbox >= 0 && static_cast<size_t>(cmd.optLetterbox) < std::size(settings::letterboxes)) {
                modules_->exportDefaults.letterbox = static_cast<exporting::Letterbox>(cmd.optLetterbox);
                activeSettings_.letterbox = cmd.optLetterbox;
                draft_.letterbox = cmd.optLetterbox;
            }
            if (cmd.optGrain >= 0 && static_cast<size_t>(cmd.optGrain) < std::size(settings::filmGrains)) {
                modules_->exportDefaults.filmGrain = static_cast<exporting::FilmGrain>(cmd.optGrain);
                activeSettings_.filmGrain = cmd.optGrain;
                draft_.filmGrain = cmd.optGrain;
            }
            if (cmd.optSpeed >= 1) model_.exportSpeed = cmd.optSpeed;
            if (cmd.optSettle >= 0) filmSettle_ = unsigned(cmd.optSettle);
            if (cmd.optChapters >= 0) {
                const bool ch = cmd.optChapters != 0;
                modules_->exportDefaults.writeChapters = ch;
                activeSettings_.exportChapters = ch;
                draft_.exportChapters = ch;
            }
            applied = true;
            testDetail =
                " codec=" + std::string(exporting::codecName(modules_->exportDefaults.codec)) +
                " preset=" + std::to_string(static_cast<int>(model_.exportPreset)) +
                " quality=" + std::to_string(static_cast<int>(modules_->exportDefaults.quality)) +
                " blur=" + std::to_string(static_cast<int>(modules_->exportDefaults.motionBlur)) +
                " letterbox=" + std::to_string(static_cast<int>(modules_->exportDefaults.letterbox)) +
                " grain=" + std::to_string(static_cast<int>(modules_->exportDefaults.filmGrain)) +
                " settle=" + std::to_string(filmSettle_) +
                " chapters=" + (modules_->exportDefaults.writeChapters ? "1" : "0");
            detail = testDetail;
            break;
        }
        case CameraTestCommand::world_set: {
            ui::Command change{Action::setClipWorld, model_.activeClip};
            change.world = cmd.worldArg;
            applied = model_.activeClip != 0;
            if (applied) apply_edit_sync(change);
            applied = applied && model_.clipWorld == cmd.worldArg;
            testDetail = " time=" + std::to_string(model_.clipWorld.setTime ? model_.clipWorld.minute : -1) +
                " weather=" + std::to_string(model_.clipWorld.weather) +
                " scene=" + (sceneActive_.load() ? "1" : "0");
            detail = testDetail;
            break;
        }
        case CameraTestCommand::filter_set: {
            model_.exportGrade = cmd.gradeArg;
            applied = true;
            testDetail =
                " look=" + cmd.text +
                " intensity=" + fmt_double(model_.exportGrade.intensity, 2) +
                " sat=" + fmt_double(model_.exportGrade.saturation, 2) +
                " contrast=" + fmt_double(model_.exportGrade.contrast, 2) +
                " brightness=" + fmt_double(model_.exportGrade.brightness, 2) +
                " vignette=" + fmt_double(model_.exportGrade.vignette, 2);
            detail = testDetail;
            break;
        }
        case CameraTestCommand::film: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            applied = run_film_step(cmd, testDetail);
            if (editing_) editsCurrent = false;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::first_use:
            applied = run_first_use_step(cmd, testDetail);
            if (editing_) editsCurrent = false;
            detail = testDetail;
            break;
        case CameraTestCommand::help_toggle: {
            help_ = cmd.flag;
            model_.helpVisible = help_;
            applied = true;
            testDetail = std::string(" visible=") + (help_ ? "1" : "0");
            detail = testDetail;
            break;
        }
        case CameraTestCommand::edit_undo:
        case CameraTestCommand::edit_redo: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (model_.activeClip) {
                ui::Command editCmd{cmd.kind == CameraTestCommand::edit_undo ? Action::undoEdit : Action::redoEdit};
                editCmd.clip = model_.activeClip;
                editCmd.project = model_.activeProject;
                editCmd.segment = model_.activeSegment;
                apply_edit_sync(editCmd);
                applied = editing_ ? (model_.status == "Undid last edit." || model_.status == "Redid edit.") : true;
            }
            testDetail =
                " markers=" + std::to_string(model_.markers.size()) +
                " cues=" + std::to_string(model_.cues.size()) +
                " can_undo=" + (model_.canUndo ? "1" : "0") +
                " can_redo=" + (model_.canRedo ? "1" : "0");
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::project_rename: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (editing_ && model_.activeProject) {
                ui::Command ren{Action::renameProject};
                ren.project = model_.activeProject;
                ren.text = cmd.text;
                apply_edit_sync(ren);
                applied = model_.status.rfind("Project renamed to ", 0) == 0;
            }
            testDetail = " project=" + std::to_string(model_.activeProject) + " name=" + cmd.text;
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        case CameraTestCommand::clip_thumbnail: {
            if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
            if (editing_ && model_.activeClip) {
                ui::Command th{Action::setThumbnail};
                th.clip = model_.activeClip;
                th.project = model_.activeProject;
                th.segment = model_.activeSegment;
                apply_edit_sync(th);
                applied = model_.status == "Thumbnail updated from current frame.";
            }
            testDetail = " clip=" + std::to_string(model_.activeClip);
            if (!applied && !model_.status.empty()) testDetail += " status=" + model_.status;
            detail = testDetail;
            break;
        }
        }
        log_script("Camera test script f" + std::to_string(cmd.frame) +
            " at Present " + std::to_string(frame) + " " +
            camera_script_verb(cmd.kind) +
            (applied ? " accepted" : " refused") + detail);
        log_script(std::string("TEST ") + camera_script_test_tag(cmd.kind) +
            (applied ? " ok" : " fail") +
            " f=" + std::to_string(cmd.frame) +
            " present=" + std::to_string(frame) + testDetail);
    }
}

void Controller::toggle_freeze() {
    if (directorActive_.load()) {
        if (directorFreecam_.load()) { release_freeze(); return; }
        if (!hasPreView_ || !session_ || !epoch_ || epoch_() != session_ || export_epoch_) {
            model_.status = "Director free camera requires v3 pre-view camera in an active local session.";
            return;
        }
        viewFailed_.store(false);
        scriptMoveBegin_.store(scriptCursor_);
        scriptMoveEnd_.store(scriptCursor_);
        flightSpeedScale_.store(1.0f);
        pendingFov_.store(0.f);
        apply_flight_settings(activeSettings_);
        directorFreecam_.store(true);
        generation_.store(++nextGeneration_);
        hotkeys_.input.capture_flight(nextGeneration_);
        model_.status = "Director free camera active.";
        return;
    }
    if (sceneActive_.load()) {
        if (sceneFreecam_.load()) { release_freeze(); return; }
        if (!hasPreView_ || !session_ || !epoch_ || epoch_() != session_ || export_epoch_) {
            model_.status = "3D Replay free camera requires v3 pre-view camera in an active local session.";
            return;
        }
        viewFailed_.store(false);
        scriptMoveBegin_.store(scriptCursor_);
        scriptMoveEnd_.store(scriptCursor_);
        flightSpeedScale_.store(1.0f);
        pendingFov_.store(0.f);
        apply_flight_settings(activeSettings_);
        sceneFreecam_.store(true);
        generation_.store(++nextGeneration_);
        hotkeys_.input.capture_flight(nextGeneration_);
        model_.status = "3D Replay free camera active.";
        return;
    }
    if (frozenEpoch_.load()) { release_freeze(); return; }
    if (!clock_ || !hotkeys_.input.focused() || !session_ || epoch_()!=session_ || verifiedViewEpoch_.load()!=session_ ||
        !recent_view() || export_epoch_) {
        model_.status="Freeze requires an available v3 pre-view camera in a verified local session.";
        return;
    }
    if (!clock_(1,0)) { model_.status="Host refused clock pause."; return; }
    frozenEpoch_.store(session_);
    if (epoch_()!=session_) { release_freeze(); return; }
    viewFailed_.store(false);
    freezeFocus_=hotkeys_.input.focus_losses();
    scriptMoveBegin_.store(scriptCursor_);
    scriptMoveEnd_.store(scriptCursor_);
    reset_frozen_shot_state();
    apply_flight_settings(activeSettings_);
    generation_.store(++nextGeneration_);
    hotkeys_.input.capture_flight(nextGeneration_);
    model_.status="Frozen free camera active.";
}

bool Controller::frozen_view(uint64_t frame, XiaohuViewPose& view) {
    std::unique_lock viewLock(viewMutex_,std::try_to_lock);
    if (!viewLock) return false;
    namespace cam=freecam::camera;
    const auto vec=[](const float* p)->cam::Vec3 { return {p[0],p[1],p[2]}; };
    cam::Pose native{vec(view.right),vec(view.up),vec(view.back),vec(view.position),view.vertical_fov_degrees};
    const auto epoch=epoch_ ? epoch_() : 0;
    const bool eligible=epoch && cam::valid(native);
    verifiedViewEpoch_.store(eligible ? epoch : 0);
    lastViewMs_.store(GetTickCount64());
    const auto generation=generation_.load();
    const bool inScene = sceneActive_.load();
    const bool inDirector = directorActive_.load();
    if (eligible) {
        std::unique_lock dlock(directorCameraMutex_, std::try_to_lock);
        if (dlock) lastNativeCameraPose_ = native;
    }
    if (eligible && !generation && !inScene && !inDirector && sceneCapture_) {
        sceneCapture_->set_camera_hint(native, epoch);
    }
    auto publish=[&](const cam::Pose& pose){
        auto copy=[](const cam::Vec3& from,float* to){ std::copy(from.begin(),from.end(),to); };
        copy(pose.right,view.right); copy(pose.up,view.up); copy(pose.back,view.back);
        copy(cam::inside_world(pose.position),view.position); view.vertical_fov_degrees=pose.vertical_fov_degrees;
    };
    auto advance_flight=[&](uint64_t gen, float elapsed) -> std::optional<cam::Pose> {
        const auto end = scriptMoveEnd_.load();
        while (viewMoveCursor_ < end) {
            const auto& cmd = cameraScript_[viewMoveCursor_++];
            if (cmd.kind == CameraTestCommand::move) flight_.offset(cmd.delta);
            else if (cmd.kind == CameraTestCommand::look) flight_.look(cmd.delta[0], cmd.delta[1]);
        }
        const float requestedFov = pendingFov_.exchange(0.f);
        if (requestedFov > 0.f) flight_.set_fov(requestedFov);
        auto flightInput = hotkeys_.input.take_flight_input(gen);
        if (sceneFreecam_.load()) {
            // In a clip the side arrows move in time and Ctrl+Z takes a key back.
            flightInput.keys[0x25] = flightInput.keys[0x27] = false;
            if (flightInput.keys[0x11] || flightInput.keys[0xa2] || flightInput.keys[0xa3]) flightInput.keys['Z'] = false;
        }
        if (flightInput.wheelDelta != 0.f) {
            const bool altHeld = flightInput.keys[0x12] || flightInput.keys[0xa4] || flightInput.keys[0xa5];
            if (altHeld) {
                flight_.set_fov(freecam::apply_wheel_fov(flight_.fov(), flightInput.wheelDelta));
            } else {
                flightSpeedScale_.store(freecam::apply_wheel_speed(flightSpeedScale_.load(), flightInput.wheelDelta));
            }
        }
        const freecam::FlightConfig cfg{
            flightLookSens_.load(),
            flightInvertY_.load(),
            flightBaseSpeed_.load(),
            flightSpeedScale_.load(),
            flightSmoothing_.load()
        };
        const auto settings = freecam::build_flight_settings(cfg);
        const auto input = freecam::build_flight_input(flightInput, cfg.invertLookY);
        return flight_.advance(input, settings, elapsed);
    };
    if (inDirector) {
        if (!eligible || directorEpoch_.load() != epoch) return false;
        if (directorFreecam_.load() && generation) {
            const auto now = std::chrono::steady_clock::now();
            std::optional<cam::Pose> seedPose;
            if (cameraGeneration_ != generation) {
                std::lock_guard dl(directorCameraMutex_);
                if (lastDirectorFreecamPose_ && cam::valid(*lastDirectorFreecamPose_)) seedPose = lastDirectorFreecamPose_;
                else if (directorScene_.stagingCamera && cam::valid(*directorScene_.stagingCamera)) seedPose = directorScene_.stagingCamera;
            }
            if (cameraGeneration_ != generation) {
                const cam::Pose seed = seedPose ? *seedPose : native;
                if (!flight_.start(seed)) { viewFailed_.store(true); return false; }
                viewMoveCursor_ = scriptMoveBegin_.load();
                cameraGeneration_ = generation;
                previousView_ = now;
            }
            const float elapsed = std::chrono::duration<float>(now - previousView_).count();
            previousView_ = now;
            auto result = advance_flight(generation, elapsed);
            if (!result || !cam::valid(*result)) { viewFailed_.store(true); return false; }
            if (generation_.load() != generation || epoch_() != epoch) return false;
            const auto& pose = *result;
            publish(pose);
            if (sceneCapture_) sceneCapture_->set_camera_hint(pose, epoch);
            {
                std::lock_guard dl(directorCameraMutex_);
                lastDirectorFreecamPose_ = pose;
            }
            std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
            if (lock) {
                sampleGeneration_ = generation;
                flightMarker_.camera = ui::Camera::free;
                flightMarker_.blend = ui::Blend::linear;
                flightMarker_.fieldOfView = pose.vertical_fov_degrees;
                std::copy(pose.position.begin(), pose.position.end(), flightMarker_.position);
                const auto rotation = freecam::Controller::angles(pose);
                flightMarker_.rotationDegrees[0] = rotation.x;
                flightMarker_.rotationDegrees[1] = rotation.y;
                flightMarker_.rotationDegrees[2] = rotation.z;
            }
            return true;
        }
        // A take filmed with the game's own camera has a camera, too.
        if (sceneCapture_) sceneCapture_->set_camera_hint(native, epoch);
        return false;
    }
    if (inScene) {
        if (!eligible || sceneEpoch_.load() != epoch) return false;
        if (auto sjob = std::atomic_load(&sceneExport_)) {
            const auto staged = shown_view(sjob->sceneLease);
            const bool known = staged && staged->filmIndex != UINT64_MAX;
            const uint64_t idx = known ? staged->filmIndex : sjob->index.load();
            const auto* seg = sjob->segment_for(idx);
            if (!seg || !seg->is3d) return false;
            const double t = sjob->source_time_for(*seg, idx);
            std::optional<cam::Pose> result;
            ViewFocus focus;
            if (!seg->markers.empty()) {
                std::optional<cam::Pose> recCam;
                {
                    std::lock_guard lock(sceneCameraMutex_);
                    recCam = known ? staged->recorded : sjob->recordedCamera;
                }
                SceneTrackResolver resolver(seg->sceneTrack.get(), recCam, &sjob->lastValidTargets);
                auto sample = replay_editor::markers::evaluate(
                    seg->markers, t, resolver.scene(t), seg->spline);
                if (resolver.has_warning() && resolver.warning_key() != sjob->lastWarnKey) {
                    sjob->lastWarnKey = resolver.warning_key();
                    log_host("ReplayEditor export camera warning: " + resolver.warning());
                }
                if (sample) {
                    focus = focus_of(*sample, seg->markers, t);
                    result = replay_editor::markers::apply_shake(*sample, t);
                    if (cam::valid(*result)) {
                        std::lock_guard lock(sceneCameraMutex_);
                        sjob->lastValidPose = *result;
                    }
                } else if (const auto held = [&] {
                               std::lock_guard lock(sceneCameraMutex_);
                               return sjob->lastValidPose;
                           }(); held && cam::valid(*held)) {
                    if (sjob->lastWarnKey != "export_hold_last_valid_pose") {
                        sjob->lastWarnKey = "export_hold_last_valid_pose";
                        log_host("ReplayEditor export camera warning: marker target unresolved at t=" +
                                 fmt_double(t) + "; holding last valid pose");
                    }
                    result = held;
                }
            }
            if (!result) {
                std::lock_guard lock(sceneCameraMutex_);
                if (!sjob->isProjectExport && sjob->freecamPose) result = sjob->freecamPose;
                else if (sjob->recordedCamera) result = sjob->recordedCamera;
            }
            const cam::Pose pose = (result && cam::valid(*result)) ? *result : native;
            std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
            if (!lock || !sceneActive_.load() || epoch_() != epoch) return false;
            publish(pose);
            // People and cars of another moment: seen, but not filmed.
            if (known || !shownSerial_) sceneViews_[frame % sceneViews_.size()] = {sjob, frame, idx};
            note_view_focus(frame, focus);
            return true;
        }
        // While the shot plays the camera follows its keys, below. The flight waits.
        if (sceneFreecam_.load() && generation && !shotPreview_.load()) {
            const auto now = std::chrono::steady_clock::now();
            std::optional<cam::Pose> jumpPose;
            std::optional<cam::Pose> activeSceneSeed;
            std::optional<cam::Pose> recordedSeed;
            {
                std::lock_guard cl(sceneCameraMutex_);
                if (pendingSceneFlightPose_) {
                    jumpPose = *pendingSceneFlightPose_;
                    pendingSceneFlightPose_.reset();
                }
                if (cameraGeneration_ != generation && !jumpPose) {
                    if (sceneFocusPose_ && cam::valid(*sceneFocusPose_)) activeSceneSeed = sceneFocusPose_;
                    else if (sceneRecordedCamera_ && cam::valid(*sceneRecordedCamera_)) recordedSeed = sceneRecordedCamera_;
                }
            }
            if (cameraGeneration_ != generation && !jumpPose && !activeSceneSeed &&
                marker_epoch_.load() == epoch) {
                std::unique_lock mlock(marker_mutex_, std::try_to_lock);
                if (mlock && marker_epoch_.load() == epoch && marker_pose_ && cam::valid(*marker_pose_)) {
                    activeSceneSeed = *marker_pose_;
                }
            }
            if (!activeSceneSeed) activeSceneSeed = recordedSeed;
            if (cameraGeneration_ != generation || jumpPose) {
                const cam::Pose seed = jumpPose ? *jumpPose : (activeSceneSeed ? *activeSceneSeed : native);
                if (!flight_.start(seed)) { viewFailed_.store(true); return false; }
                if (cameraGeneration_ != generation) viewMoveCursor_ = scriptMoveBegin_.load();
                cameraGeneration_ = generation;
                previousView_ = now;
            }
            const float elapsed = std::chrono::duration<float>(now - previousView_).count();
            previousView_ = now;
            auto result = advance_flight(generation, elapsed);
            if (!result || !cam::valid(*result)) { viewFailed_.store(true); return false; }
            if (generation_.load() != generation || epoch_() != epoch) return false;
            const auto& pose = *result;
            publish(pose);
            note_live_focus(frame, pose);
            {
                std::lock_guard cl(sceneCameraMutex_);
                lastSceneFreecamPose_ = pose;
            }
            std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
            if (lock) {
                sampleGeneration_ = generation;
                flightMarker_.camera = ui::Camera::free;
                flightMarker_.blend = ui::Blend::linear;
                flightMarker_.fieldOfView = pose.vertical_fov_degrees;
                std::copy(pose.position.begin(), pose.position.end(), flightMarker_.position);
                const auto rotation = freecam::Controller::angles(pose);
                flightMarker_.rotationDegrees[0] = rotation.x;
                flightMarker_.rotationDegrees[1] = rotation.y;
                flightMarker_.rotationDegrees[2] = rotation.z;
            }
            return true;
        }
        {
            std::lock_guard cl(sceneCameraMutex_);
            if (sceneFocusPose_ && cam::valid(*sceneFocusPose_)) {
                publish(*sceneFocusPose_);
                return true;
            }
        }
        if (const auto staged = shown_view(sceneHost_->active_lease());
            staged && staged->filmIndex == UINT64_MAX && staged->pose && cam::valid(*staged->pose)) {
            publish(*staged->pose);
            if (staged->fromMarkers) note_live_focus(frame, *staged->pose);
            return true;
        }
        if (marker_epoch_.load() == epoch) {
            std::unique_lock lock(marker_mutex_, std::try_to_lock);
            if (lock && marker_epoch_.load() == epoch && marker_pose_ && cam::valid(*marker_pose_)) {
                publish(*marker_pose_);
                note_live_focus(frame, *marker_pose_);
                return true;
            }
        }
        {
            std::lock_guard cl(sceneCameraMutex_);
            if (sceneRecordedCamera_ && cam::valid(*sceneRecordedCamera_)) {
                publish(*sceneRecordedCamera_);
                return true;
            }
        }
        return false;
    }
    if (!generation) {
        if (!eligible) return false;
        auto playback=playback_pose(epoch);
        if (!playback || !cam::valid(*playback) || epoch!=epoch_() || generation_.load()) return false;
        publish(*playback);
        return true;
    }
    if (!eligible || !hotkeys_.input.focused() || frozenEpoch_.load()!=epoch) { viewFailed_.store(true); return false; }

    const auto now=std::chrono::steady_clock::now();
    if (cameraGeneration_!=generation) {
        if (!flight_.start(native)) { viewFailed_.store(true); return false; }
        viewMoveCursor_=scriptMoveBegin_.load();
        cameraGeneration_=generation;
        previousView_=now;
    }
    const float elapsed=std::chrono::duration<float>(now-previousView_).count();
    previousView_=now;
    std::optional<cam::Pose> result;
    auto job=std::atomic_load(&frozenExport_);
    const auto index=job ? job->index.load() : 0;
    bool moving=false;
    const bool filming=job && job->generation==generation;
    hold_player(filming && job->worldSpeed>0.f);
    if (filming) {
        moving=!world_stands_at(*job,index);
        (void)hotkeys_.input.take_flight_input(generation);
        auto sample=replay_editor::markers::evaluate(job->markers,job->start+index*job->secondsPerFrame,{},job->spline);
        if (sample) {
            result=sample->camera;
            note_view_focus(frame,focus_of(*sample,job->markers,job->start+index*job->secondsPerFrame));
        }
    } else if (frozenPreviewing_.load()) {
        (void)hotkeys_.input.take_flight_input(generation);
        auto dolly = std::atomic_load(&frozenDollyPath_);
        if (dolly && dolly->markers.size() >= 2 && dolly->durationSeconds > 0.0) {
            const double scrub = pendingPreviewScrub_.exchange(-1.0);
            double t = scrub >= 0.0 ? scrub : frozenPreviewTime_.load() + elapsed;
            if (!std::isfinite(t) || t < 0.0) t = 0.0;
            if (t >= dolly->durationSeconds) t = std::fmod(t, dolly->durationSeconds);
            frozenPreviewTime_.store(t);
            auto sample = replay_editor::markers::evaluate(dolly->markers, t, {}, dolly->spline);
            if (sample) {
                result = sample->camera;
                note_view_focus(frame, focus_of(*sample, dolly->markers, t));
            }
        } else {
            frozenPreviewing_.store(false);
        }
    } else if (marker_epoch_.load()==epoch) {
        std::unique_lock lock(marker_mutex_,std::try_to_lock);
        if (lock && marker_epoch_.load()==epoch) result=marker_pose_;
    }
    if (!result && !job) {
        result = advance_flight(generation, elapsed);
    }
    if (!result || !cam::valid(*result)) { viewFailed_.store(true); return false; }
    if (generation_.load()!=generation || epoch_()!=epoch) return false;
    const auto& pose=*result;
    std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
    if (job && !lock) return false;
    publish(pose);
    if (lock) {
        frozenViews_[frame % frozenViews_.size()]={job,frame,index,moving};
        sampleGeneration_=generation;
        flightMarker_.camera=ui::Camera::free;
        flightMarker_.blend=ui::Blend::linear;
        flightMarker_.fieldOfView=pose.vertical_fov_degrees;
        std::copy(pose.position.begin(),pose.position.end(),flightMarker_.position);
        // Decode the actual published orientation, including dolly playback.
        const auto rotation=freecam::Controller::angles(pose);
        flightMarker_.rotationDegrees[0]=rotation.x;
        flightMarker_.rotationDegrees[1]=rotation.y;
        flightMarker_.rotationDegrees[2]=rotation.z;
    }
    return true;
}

bool Controller::configure_frozen_export(ExportPlan& plan,const ui::Command& command) {
    if (model_.markers.empty() || std::any_of(model_.markers.begin(),model_.markers.end(),
        [](const ui::Marker& m){return m.camera!=ui::Camera::free || m.attach.entity || m.lookAt.entity;})) {
        model_.status="Place free-camera markers on the frozen shot before exporting.";
        return false;
    }
    double start=model_.trimStartSeconds;
    if (command.action==Action::exportProject) {
        if (model_.segments.size()!=1 || model_.segments.front().clip!=model_.activeClip) {
            model_.status="Open a single frozen shot to export its camera path.";
            return false;
        }
        start=model_.segments.front().inSeconds;
    }
    exporting::applyShutter(plan.settings);
    plan.settings.cropSideBars=true;
    auto job=std::make_shared<FrozenExport>();
    job->generation=generation_.load();
    job->markers=model_.markers;
    job->spline=model_.splineDefaults;
    job->start=start;
    job->secondsPerFrame=double(plan.settings.fpsDenominator)/plan.settings.fpsNumerator;
    job->worldSpeed=frozenStep_ ? frozenWorldSpeed_ : 0.f;
    const auto valid=[this,job,epoch=session_]{
        return epoch_ && epoch_()==epoch && generation_.load()==job->generation;
    };
    plan.settings.openPictures={};
    plan.clock={valid,[valid,job](unsigned,unsigned){
        if (!valid()) return false;
        ++job->index;
        return true;
    },[]{}};
    std::atomic_store(&frozenExport_,job);
    return true;
}

}
