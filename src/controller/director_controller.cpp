// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "editing.hpp"
#include "replay/director_runtime.hpp"
#include "replay/props.hpp"
#include "replay/v4_scene_host.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace replay::controller {
using Action = ui::Action;
namespace fs = std::filesystem;

namespace {
std::string fmt_f(double v, int prec = 2) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(prec) << v;
    return out.str();
}

std::string fmt_hex64(uint64_t v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "0x" << std::hex << v;
    return out.str();
}

std::string fmt_hex32(uint32_t v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "0x" << std::hex << std::setw(8) << std::setfill('0') << v;
    return out.str();
}
} // namespace

std::optional<world::Clock> Controller::director_live_clock() const {
    if (!sceneCapture_ || !session_) return std::nullopt;
    std::optional<world::Clock> clock;
    uint32_t wf = 0, wt = 0;
    float wb = 0.0f;
    if (sceneCapture_->latest_world(session_, clock, wf, wt, wb) && clock) {
        return clock;
    }
    return std::nullopt;
}

std::optional<director::WeatherSnapshot> Controller::director_live_weather() const {
    if (!sceneCapture_ || !session_) return std::nullopt;
    std::optional<world::Clock> clock;
    uint32_t wf = 0, wt = 0;
    float wb = 0.0f;
    if (sceneCapture_->latest_world(session_, clock, wf, wt, wb) && (wf != 0 || wt != 0)) {
        return director::WeatherSnapshot{wf, wt, wb};
    }
    return std::nullopt;
}

std::optional<freecam::camera::Pose> Controller::director_current_camera() {
    std::lock_guard lock(directorCameraMutex_);
    if (directorFreecam_.load() && lastDirectorFreecamPose_ &&
        replay_editor::camera::valid(*lastDirectorFreecamPose_)) {
        return lastDirectorFreecamPose_;
    }
    if (lastNativeCameraPose_ && replay_editor::camera::valid(*lastNativeCameraPose_)) {
        return lastNativeCameraPose_;
    }
    if (directorScene_.stagingCamera && replay_editor::camera::valid(*directorScene_.stagingCamera)) {
        return directorScene_.stagingCamera;
    }
    return std::nullopt;
}

std::array<float, 3> Controller::director_seed_position() {
    if (auto cam = director_current_camera()) {
        return director::camera_placement_position(*cam, 3.5f);
    }
    if (sceneCapture_ && session_) {
        tracks::Frame live{};
        if (sceneCapture_->latest(session_, live, nullptr, false)) {
            if (live.characters) {
                for (const auto& c : *live.characters) {
                    if ((c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) &&
                        director::valid_world_position(c.transform.position)) {
                        return {c.transform.position[0], c.transform.position[1] + 2.0f, c.transform.position[2]};
                    }
                }
            }
            if (live.camera && director::valid_world_position(live.camera->position)) {
                return director::camera_placement_position(*live.camera, 3.5f);
            }
        }
    }
    if (editing_) {
        if (auto track = editing_->active_scene_track(); track && !track->empty()) {
            tracks::Frame f{};
            const uint64_t tUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(model_.playheadSeconds * 1e6)));
            if (track->sample_at(tUs, f)) {
                if (f.characters) {
                    for (const auto& c : *f.characters) {
                        if (director::valid_world_position(c.transform.position))
                            return c.transform.position;
                    }
                }
            }
        }
    }
    return {0.0f, 3.5f, 1.0f};
}

void Controller::director_refresh_saved_scenes() {
    const fs::path root = editing_ ? editing_->root() : default_edit_root();
    directorSavedScenes_ = director::list_scenes(root);
    directorSavedScenesLoaded_ = true;
}

// Props known by sight are on the shelf from the start; those this version of the game does not
// have are taken off as soon as the host can be asked.
void Controller::director_offer_known_props() {
    if (directorKnownPropsAsked_) return;
    bool asked = directorRuntime_ && directorRuntime_->supports_props();
    if (!asked && directorKnownPropsShown_) return;
    directorKnownPropsShown_ = true;
    for (const auto& known : props::catalog()) {
        director::CastModelEntry e{};
        e.kind = XIAOHU_ACTOR_PROP;
        e.modelHash = known.model_hash;
        e.source = "known";
        if (asked) {
            const auto answer = directorRuntime_->query_model_valid(e.kind, e.modelHash);
            if (answer < 0) asked = false; // no world yet: ask again next time
            else e.validation = answer == 1 ? director::ValidationState::valid
                                            : director::ValidationState::invalid;
        }
        director::upsert_cast_model(directorCast_, e);
    }
    directorKnownPropsAsked_ = asked;
}

// Sets new props down once they stand in the world, and takes over where they came to rest.
void Controller::director_settle_props() {
    if (!directorRuntime_) return;
    if (!directorSnapWanted_.empty()) {
        const auto sum = directorRuntime_->summary();
        for (auto it = directorSnapWanted_.begin(); it != directorSnapWanted_.end();) {
            const auto* a = directorScene_.find_actor(*it);
            const auto st = std::find_if(sum.actors.begin(), sum.actors.end(),
                                         [&](const auto& s) { return s.actorId == *it; });
            const bool gone = !a || a->kind != XIAOHU_ACTOR_PROP || a->parentActorId ||
                              (st != sum.actors.end() && st->status < 0);
            if (gone) {
                it = directorSnapWanted_.erase(it);
            } else if (st != sum.actors.end() && st->status == 1) {
                std::string ignored;
                directorRuntime_->snap_to_ground(directorScene_, *it, ignored);
                it = directorSnapWanted_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& ev : directorRuntime_->take_snap_events()) {
        auto* a = directorScene_.find_actor(ev.actorId);
        if (!a) continue;
        const float before = a->position[2];
        if (ev.place && !a->parentActorId) {
            director::set_actor_transform(*a, *ev.place);
            directorNotice_.clear();
            model_.status = a->name + " stands on the ground.";
            lastDirectorSnap_ = " actor=" + std::to_string(a->id) + " ground=1 moved_z=" +
                fmt_f(a->position[2] - before) + " pos=" + fmt_f(a->position[0]) + "," +
                fmt_f(a->position[1]) + "," + fmt_f(a->position[2]);
        } else {
            directorNotice_ = "No ground within 10 metres below " + a->name +
                              ". Move it closer to the ground and try again.";
            model_.status = directorNotice_;
            lastDirectorSnap_ = " actor=" + std::to_string(a->id) + " ground=0";
        }
    }
}

void Controller::director_refresh_catalog() {
    director::ensure_default_cast(directorCast_);
    director_offer_known_props();

    // Drain any completed model validation events from the runtime.
    if (directorRuntime_) {
        directorRuntime_->poll_validation(session_);
        for (const auto& ev : directorRuntime_->take_validation_events()) {
            lastDirectorValidation_ = ev;
            director::CastModelEntry upd{};
            upd.kind = ev.kind;
            upd.modelHash = ev.modelHash;
            upd.clonePlayer = false;
            upd.source = "custom";
            upd.validation = ev.result;
            director::upsert_cast_model(directorCast_, upd);
        }
    }

    // Pull authoritative weather catalogue from host when XIAOHU_SCENE_DIRECTOR_QUERIES is advertised.
    if (directorRuntime_ && directorRuntime_->supports_list_weather_hashes() && !directorHostWeathersLoaded_) {
        std::vector<uint32_t> hostHashes;
        if (directorRuntime_->query_weather_hashes(hostHashes)) {
            directorHostWeathersLoaded_ = true;
            // Replace observed-only ("live"/"clip") weather entries with the authoritative host table,
            // preserving any user "custom" or loaded "scene" entries.
            std::vector<director::WeatherEntry> preserved;
            for (auto& w : directorWeathers_) {
                if (w.source == "custom" || w.source == "scene") preserved.push_back(std::move(w));
            }
            directorWeathers_.clear();
            for (uint32_t h : hostHashes) {
                director::upsert_weather_entry(directorWeathers_, {h, "Host " + fmt_hex32(h), "host"});
            }
            for (auto& w : preserved) {
                director::upsert_weather_entry(directorWeathers_, w);
            }
        }
    }

    // Pull models & observed weather hashes from live v4 scene capture snapshots.
    if (sceneCapture_ && session_) {
        const uint64_t rx = sceneCapture_->received_count();
        if (rx != directorCatalogCaptureCount_) {
            tracks::Frame live{};
            if (sceneCapture_->latest(session_, live, nullptr, false)) {
                directorCatalogCaptureCount_ = rx;
                std::vector<director::WeatherEntry> scratchWeathers;
                auto& weatherDst = directorHostWeathersLoaded_ ? scratchWeathers : directorWeathers_;
                director::collect_catalog_from_frame(live, "live", directorCast_, weatherDst);
            }
        }
    }

    // Pull models & observed weather hashes from the active clip's ETRK v2/v3/v4 scene track.
    if (editing_ && model_.activeClip != directorCatalogClipId_) {
        directorCatalogClipId_ = model_.activeClip;
        if (auto track = editing_->active_scene_track(); track && !track->empty()) {
            std::vector<director::WeatherEntry> scratchWeathers;
            auto& weatherDst = directorHostWeathersLoaded_ ? scratchWeathers : directorWeathers_;
            director::collect_catalog_from_track(*track, directorCast_, weatherDst);
        }
    }

    if (!directorSavedScenesLoaded_) {
        director_refresh_saved_scenes();
    }
    director_anim_tick();
}

void Controller::director_update_snapshot() {
    auto& d = model_.director;
    d.hostSupportsStaging = directorRuntime_ && directorRuntime_->supports_staging();
    d.hostSupportsPose = directorRuntime_ && directorRuntime_->supports_pose_override();
    d.hostSupportsAppearance = directorRuntime_ && directorRuntime_->supports_appearance();
    d.hostSupportsTheatre = directorRuntime_ &&
        (directorRuntime_->supports_world_theatre() || directorRuntime_->supports_theatre_isolation());
    d.hostSupportsProps = directorRuntime_ && directorRuntime_->supports_props();
    d.snapping = directorRuntime_ && directorRuntime_->snap_in_progress();
    d.rehearsing = directorActive_.load();
    d.actionRecording = directorActionRecording_ && model_.recording;
    d.freecamActive = directorFreecam_.load();
    d.validatingModel = directorRuntime_ && directorRuntime_->validation_in_progress();
    d.leaseId = directorRuntime_ ? directorRuntime_->lease_id() : 0;
    d.sceneName = directorScene_.name;
    d.savedScenes = directorSavedScenes_;
    d.selectedActor = directorSelectedActor_;

    d.weatherOverride = directorScene_.weather.overrideEnabled;
    d.weatherFrom = directorScene_.weather.weatherFrom;
    d.weatherTo = directorScene_.weather.weatherTo;
    d.weatherBlend = directorScene_.weather.blend;
    d.timeOverride = directorScene_.time.overrideEnabled;
    d.timeHour = directorScene_.time.hour;
    d.timeMinute = directorScene_.time.minute;
    d.pauseScripts = directorScene_.theatre.pauseScripts;
    d.suppressSpawns = directorScene_.theatre.suppressSpawns;
    d.freezeAmbient = directorScene_.theatre.freezeAmbient;
    d.hidePlayer = directorScene_.theatre.hidePlayer;

    d.castCatalog.clear();
    d.castCatalog.reserve(directorCast_.size());
    for (const auto& c : directorCast_) {
        d.castCatalog.push_back({
            c.kind, c.modelHash, c.clonePlayer, c.defaultOutfit,
            c.label, c.source, static_cast<int>(c.validation)
        });
    }

    d.weatherCatalog.clear();
    d.weatherCatalog.reserve(directorWeathers_.size());
    for (const auto& w : directorWeathers_) {
        d.weatherCatalog.push_back({w.hash, w.label, w.source});
    }

    director_anim_snapshot();

    director::StagingSummary sum{};
    if (directorRuntime_ && directorActive_.load()) {
        sum = directorRuntime_->summary();
    }
    d.puppetsTotal = static_cast<uint32_t>(sum.total);
    d.puppetsReady = static_cast<uint32_t>(sum.ready);
    d.puppetsPending = static_cast<uint32_t>(sum.pending);
    d.puppetsFailed = static_cast<uint32_t>(sum.failed);

    d.actors.clear();
    d.actors.reserve(directorScene_.actors.size());
    for (const auto& a : directorScene_.actors) {
        ui::DirectorActorView v{};
        v.id = a.id;
        v.name = a.name;
        v.kind = a.kind;
        v.modelHash = a.modelHash;
        v.clonePlayer = a.clonePlayer;
        v.visible = a.visible;
        v.position = a.position;
        v.headingDegrees = a.headingDegrees;
        v.pitchDegrees = a.pitchDegrees;
        v.rollDegrees = a.rollDegrees;
        v.outfitId = a.outfitId;
        if (a.appearance) {
            v.hasAppearance = (a.appearance->appear_flags != 0);
            v.primaryColor = a.appearance->primary_color;
            v.secondaryColor = a.appearance->secondary_color;
            v.dirtLevel = a.appearance->dirt_level;
        }
        v.parentActorId = a.parentActorId;
        v.seatOrSlot = a.seatOrSlot;
        v.attachOffset = a.attachOffset;
        v.attachDegrees = a.attachDegrees;
        v.hasPose = a.pose.active && !a.pose.bones.empty();
        v.poseLabel = a.pose.label;
        v.poseBoneCount = static_cast<uint32_t>(a.pose.bones.size());
        v.hasAnim = a.anim.active;
        v.animLabel = a.anim.label;
        v.animDict = a.anim.dictHash;
        v.animClip = a.anim.clipHash;
        v.animLoop = a.anim.loop;
        v.animHold = a.anim.holdLast;
        v.animRate = a.anim.rate;
        for (const auto& st : sum.actors) {
            if (st.actorId == a.id) {
                v.puppetStatus = st.status;
                v.puppetId = st.puppetId;
                v.statusDetail = st.detail;
                v.animState = st.animState;
                v.animRefusal = st.animRefusal;
                v.animPhase = st.animPhase;
                v.animLengthSeconds = st.animLengthSeconds;
                break;
            }
        }
        d.actors.push_back(std::move(v));
    }

    if (!d.hostSupportsStaging) {
        d.notice = "Host lacks v4 scene playback; Director scenes can be authored and saved offline.";
    } else if (!directorNotice_.empty()) {
        d.notice = directorNotice_;
    } else {
        d.notice.clear();
    }
}

bool Controller::director_rehearse() {
    if (directorActive_.load() && directorRuntime_ && directorRuntime_->active() &&
        directorEpoch_.load() == session_) {
        return director_step();
    }
    refresh_host_apis(/*allowInlineSubscribe=*/false);
    if (!session_ || !epoch_ || epoch_() != session_) {
        directorNotice_ = "Director rehearsal requires a verified local session.";
        model_.status = directorNotice_;
        return false;
    }
    if (!directorRuntime_ || !directorRuntime_->supports_staging()) {
        directorNotice_ = "Director rehearsal unavailable: host lacks v4 scene playback capability.";
        model_.status = directorNotice_;
        return false;
    }
    if (sceneActive_.load()) exit_scene_replay();
    if (frozenEpoch_.load()) release_freeze();

    std::string err;
    if (!directorRuntime_->rehearse(session_, directorScene_, director_live_clock(), err, director_live_weather())) {
        directorNotice_ = err;
        model_.status = err;
        return false;
    }
    directorEpoch_.store(session_);
    directorActive_.store(true);
    directorSteppedThisFrame_ = true;
    directorNotice_.clear();

    const auto sum = directorRuntime_->summary();
    if (sum.pending > 0) {
        model_.status = "Director rehearsing (" + std::to_string(sum.ready) + " ready, " +
            std::to_string(sum.pending) + " loading).";
    } else if (sum.failed > 0) {
        model_.status = "Director rehearsing (" + std::to_string(sum.ready) + " ready, " +
            std::to_string(sum.failed) + " failed: " + sum.format_failures() + ").";
    } else {
        model_.status = "Director rehearsing (" + std::to_string(sum.ready) + " staged).";
    }
    return true;
}

bool Controller::director_action() {
    if (!directorActive_.load()) {
        if (!director_rehearse()) return false;
    }
    if (!model_.canRecord) {
        directorNotice_ = "Action requires recording to be available in a local session.";
        model_.status = directorNotice_;
        return false;
    }
    if (!model_.recording) {
        if (!record(false)) {
            directorNotice_ = model_.status;
            return false;
        }
    }
    directorActionRecording_ = model_.recording;
    if (directorActionRecording_) {
        directorNotice_.clear();
        model_.status = "ACTION — recording staged Director scene.";
    }
    return directorActionRecording_;
}

bool Controller::director_cut() {
    if (!directorActionRecording_ && !(directorActive_.load() && model_.recording)) {
        model_.status = "Director Action is not recording.";
        return false;
    }
    bool ok = true;
    if (model_.recording) {
        ok = record(false);
    }
    directorActionRecording_ = false;
    if (ok) {
        model_.status = "Cut — Director take saved.";
    }
    return ok;
}

bool Controller::director_teardown() {
    scriptWaitingDirector_ = false;
    const bool wasRecording = directorActionRecording_ || (directorActive_.load() && model_.recording);
    directorActionRecording_ = false;
    if (wasRecording && model_.recording && session_ && epoch_ && epoch_() == session_) {
        record(false);
    }
    if (directorFreecam_.load()) {
        directorFreecam_.store(false);
        generation_.store(0);
        hotkeys_.input.capture_flight(0);
    }
    directorWindowBack_ = false;
    const bool wasActive = directorActive_.exchange(false);
    directorEpoch_.store(0);
    {
        std::lock_guard lock(directorCameraMutex_);
        lastDirectorFreecamPose_.reset();
    }
    directorSnapWanted_.clear();
    const bool runtimeTorn = directorRuntime_ ? directorRuntime_->teardown() : false;
    if (directorRuntime_) (void)directorRuntime_->take_snap_events();
    if (wasActive || runtimeTorn) {
        directorNotice_.clear();
        model_.status = "Director staging torn down; world restored.";
        return true;
    }
    return false;
}

bool Controller::director_step() {
    if (!directorActive_.load() || !directorRuntime_ || !directorRuntime_->active()) {
        if (directorActive_.load()) director_teardown();
        return false;
    }
    std::optional<world::Clock> liveClock;
    std::optional<director::WeatherSnapshot> liveWeather;
    if (sceneCapture_ && session_) {
        uint32_t wf = 0, wt = 0;
        float wb = 0.0f;
        if (sceneCapture_->latest_world(session_, liveClock, wf, wt, wb) && (wf != 0 || wt != 0)) {
            liveWeather = director::WeatherSnapshot{wf, wt, wb};
        }
    }
    const auto res = directorRuntime_->step(directorScene_, liveClock, liveWeather);
    director_settle_props();
    directorSteppedThisFrame_ = true;
    if (res == director::DirectorRuntime::StepResult::failed) {
        directorSnapWanted_.clear();
        director_teardown(); // clears the notice
        directorNotice_ = "Director staging lease lost; restored live world.";
        model_.status = directorNotice_;
        if (!visible_) say(directorNotice_); // flown or filmed without the window
        return false;
    }
    return true;
}

bool Controller::director_dispatch_action(const ui::Command& cmd) {
    const fs::path root = editing_ ? editing_->root() : default_edit_root();
    const auto& p = cmd.director;
    switch (cmd.action) {
    case Action::directorNewScene: {
        const std::string clean = director::sanitize_scene_name(p.name);
        {
            std::lock_guard lock(directorCameraMutex_);
            directorScene_ = director::DirectorScene{};
        }
        if (!clean.empty()) directorScene_.name = clean;
        directorSelectedActor_ = 0;
        directorSnapWanted_.clear();
        directorNotice_.clear();
        model_.status = "New Director scene draft created.";
        return true;
    }
    case Action::directorSaveScene: {
        if (!p.name.empty()) directorScene_.name = p.name;
        if (auto cam = director_current_camera()) {
            std::lock_guard lock(directorCameraMutex_);
            directorScene_.stagingCamera = cam;
        }
        fs::path outPath;
        std::string err;
        if (director::save_scene(root, directorScene_, outPath, err)) {
            directorScene_.name = director::sanitize_scene_name(directorScene_.name);
            director_refresh_saved_scenes();
            directorNotice_.clear();
            model_.status = "Saved Director scene \"" + directorScene_.name + "\".";
        } else {
            directorNotice_ = err;
            model_.status = err;
        }
        return true;
    }
    case Action::directorLoadScene: {
        director::DirectorScene loaded;
        std::string err;
        if (director::load_scene(root, p.name, loaded, err)) {
            { std::lock_guard lock(directorCameraMutex_); directorScene_ = std::move(loaded); }
            directorSelectedActor_ = directorScene_.actors.empty() ? 0 : directorScene_.actors.front().id;
            directorSnapWanted_.clear();
            for (const auto& a : directorScene_.actors) {
                if (!a.clonePlayer && a.modelHash != 0) {
                    director::upsert_cast_model(directorCast_, {
                        a.kind, a.modelHash, false, a.outfitId, a.name, "scene",
                        director::ValidationState::unverified
                    });
                }
            }
            if (directorScene_.weather.weatherFrom != 0) {
                director::upsert_weather_entry(directorWeathers_, {
                    directorScene_.weather.weatherFrom,
                    directorScene_.weather.label, "scene"
                });
            }
            directorNotice_.clear();
            model_.status = "Loaded Director scene \"" + directorScene_.name + "\".";
        } else {
            directorNotice_ = err;
            model_.status = err;
        }
        return true;
    }
    case Action::directorDeleteScene: {
        std::string err;
        if (director::delete_scene(root, p.name, err)) {
            director_refresh_saved_scenes();
            directorNotice_.clear();
            model_.status = "Deleted Director scene \"" + p.name + "\".";
        } else {
            directorNotice_ = err;
            model_.status = err;
        }
        return true;
    }
    case Action::directorRefreshScenes:
        director_refresh_saved_scenes();
        return true;
    case Action::directorAddActor: {
        director::DirectorActor actor{};
        actor.name = p.name;
        actor.kind = director::known_actor_kind(p.kind) ? p.kind : XIAOHU_ACTOR_PED;
        if (actor.kind == XIAOHU_ACTOR_PROP && !p.modelHash) {
            model_.status = "Choose a prop first.";
            return true;
        }
        actor.clonePlayer = p.clonePlayer && (actor.kind == XIAOHU_ACTOR_PED);
        actor.modelHash = actor.clonePlayer ? 0 : p.modelHash;
        actor.outfitId = p.outfitId;
        actor.visible = true;
        if (p.flag && director::valid_world_position(p.position)) {
            actor.position = p.position;
            actor.headingDegrees = p.headingDegrees;
        } else {
            actor.position = director_seed_position();
            if (auto cam = director_current_camera()) {
                actor.headingDegrees = director::camera_facing_heading_degrees(*cam, true);
            }
            // The camera has not moved since the last actor was added.
            actor.position = director::free_spot(directorScene_, actor.kind, actor.position, actor.headingDegrees);
        }
        const bool isProp = actor.kind == XIAOHU_ACTOR_PROP;
        const uint64_t id = directorScene_.add_actor(std::move(actor));
        if (id) {
            directorSelectedActor_ = id;
            if (isProp && p.onGround) directorSnapWanted_.insert(id);
            model_.status = isProp ? "Placed " + directorScene_.find_actor(id)->name + "."
                                   : "Added actor #" + std::to_string(id) + " to Director scene.";
        } else if (isProp) {
            model_.status = "No room for another prop: a scene takes 48 props, and 64 props, people and cars together.";
        } else {
            model_.status = "Director scene actor limit reached (64).";
        }
        return true;
    }
    case Action::directorRemoveActor: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        if (directorScene_.remove_actor(id)) {
            directorSnapWanted_.erase(id);
            if (directorSelectedActor_ == id) {
                directorSelectedActor_ = directorScene_.actors.empty() ? 0 : directorScene_.actors.front().id;
            }
            model_.status = "Removed actor #" + std::to_string(id) + ".";
        }
        return true;
    }
    case Action::directorSelectActor:
        if (directorScene_.find_actor(cmd.actor)) directorSelectedActor_ = cmd.actor;
        return true;
    case Action::directorUpdateActor: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        if (auto* a = directorScene_.find_actor(id)) {
            if (!p.name.empty()) a->name = p.name;
            a->kind = director::known_actor_kind(p.kind) ? p.kind : XIAOHU_ACTOR_PED;
            a->clonePlayer = p.clonePlayer && (a->kind == XIAOHU_ACTOR_PED);
            a->modelHash = a->clonePlayer ? 0 : p.modelHash;
            a->visible = p.visible;
            if (director::valid_world_position(p.position)) a->position = p.position;
            a->headingDegrees = p.headingDegrees;
            a->pitchDegrees = p.pitchDegrees;
            a->rollDegrees = p.rollDegrees;
            a->outfitId = p.outfitId;
            if (a->kind == XIAOHU_ACTOR_PROP) {
                for (unsigned k = 0; k < 3; ++k) {
                    if (std::isfinite(p.attachOffset[k])) a->attachOffset[k] = std::clamp(p.attachOffset[k], -5.0f, 5.0f);
                    if (std::isfinite(p.attachDegrees[k])) a->attachDegrees[k] = p.attachDegrees[k];
                }
                std::string why;
                if (!director::attach_prop(directorScene_, a->id, p.parentActorId, p.seatOrSlot, why)) {
                    directorNotice_ = why;
                    model_.status = why;
                }
                return true;
            }
            a->parentActorId = (p.parentActorId != a->id) ? p.parentActorId : 0;
            a->seatOrSlot = a->parentActorId ? p.seatOrSlot : -3;
            if (p.applyAppearance) {
                tracks::EntityAppearance ap = a->appearance.value_or(tracks::EntityAppearance{});
                if (a->kind == XIAOHU_ACTOR_VEHICLE) {
                    ap.appear_flags |= XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT;
                    ap.primary_color = p.primaryColor;
                    ap.secondary_color = p.secondaryColor;
                    ap.dirt_level = std::clamp(p.dirtLevel, 0.0f, 1.0f);
                } else if (a->outfitId != 0) {
                    ap.appear_flags |= XIAOHU_APPEAR_HAS_PED_OUTFIT;
                    ap.ped_outfit_id = a->outfitId;
                } else {
                    ap.appear_flags &= ~std::uint32_t(XIAOHU_APPEAR_HAS_PED_OUTFIT);
                    ap.ped_outfit_id = 0;
                }
                a->appearance = ap;
            }
        }
        return true;
    }
    case Action::directorPlaceActorAtCamera: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        auto* a = directorScene_.find_actor(id);
        auto cam = director_current_camera();
        if (!a) {
            model_.status = "Select a Director actor to place.";
            return true;
        }
        if (!cam) {
            model_.status = "Free camera pose unavailable for placement.";
            return true;
        }
        if (a->kind == XIAOHU_ACTOR_PROP) {
            // Placed somewhere is no longer held.
            a->parentActorId = 0;
            a->seatOrSlot = -3;
            if (p.onGround) directorSnapWanted_.insert(a->id);
        }
        const float dist = (cmd.value > 0.1) ? static_cast<float>(cmd.value) : 3.5f;
        a->position = director::camera_placement_position(*cam, dist);
        a->headingDegrees = director::camera_facing_heading_degrees(*cam, p.flag);
        { std::lock_guard lock(directorCameraMutex_); directorScene_.stagingCamera = cam; }
        model_.status = "Placed " + a->name + " at free camera (" +
            fmt_f(a->position[0], 1) + ", " + fmt_f(a->position[1], 1) + ", " + fmt_f(a->position[2], 1) + ").";
        return true;
    }
    case Action::directorCaptureActorPose: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        auto* a = directorScene_.find_actor(id);
        if (!a) {
            model_.status = "Select a Director actor first.";
            return true;
        }
        std::shared_ptr<const tracks::SceneTrack> track = sceneTrack_;
        if (!track && editing_) track = editing_->active_scene_track();
        if (!track || track->empty()) {
            model_.status = "Open a clip with an ETRK scene track to capture an actor pose.";
            return true;
        }
        const double tSec = (cmd.value >= 0.0) ? cmd.value : model_.playheadSeconds;
        const uint64_t tUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(tSec * 1e6)));
        tracks::Frame frameData{};
        if (!track->sample_at(tUs, frameData)) {
            model_.status = "Could not sample active clip at playhead.";
            return true;
        }
        std::string clipName;
        for (const auto& c : model_.clips) {
            if (c.id == model_.activeClip) { clipName = c.name; break; }
        }
        director::ActorPose pose{};
        std::string err;
        if (!director::capture_pose_from_frame(frameData, p.sourceClipActorId,
                                               p.sourceClipActorId == 0, tSec, clipName, pose, err)) {
            model_.status = err;
            return true;
        }
        a->pose = std::move(pose);
        a->anim = {}; // the two exclude each other: the later wish counts
        model_.status = "Captured pose (" + std::to_string(a->pose.bones.size()) + " bones) onto " + a->name + ".";
        return true;
    }
    case Action::directorClearActorPose: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        if (auto* a = directorScene_.find_actor(id)) {
            a->pose = {};
            model_.status = "Cleared pose on " + a->name + ".";
        }
        return true;
    }
    case Action::directorAddCustomModel: {
        director::CastModelEntry entry{};
        entry.kind = director::known_actor_kind(p.kind) ? p.kind : XIAOHU_ACTOR_PED;
        entry.modelHash = p.modelHash;
        entry.clonePlayer = false;
        entry.label = p.name;
        entry.source = "custom";
        entry.validation = director::ValidationState::unverified;
        if (director::upsert_cast_model(directorCast_, entry)) {
            model_.status = "Added custom model " + fmt_hex64(p.modelHash) + " to cast list.";
        } else {
            model_.status = "Model " + fmt_hex64(p.modelHash) + " is already in cast list or invalid.";
        }
        return true;
    }
    case Action::directorValidateModel: {
        refresh_host_apis(/*allowInlineSubscribe=*/false);
        director::CastModelEntry entry{};
        entry.kind = director::known_actor_kind(p.kind) ? p.kind : XIAOHU_ACTOR_PED;
        entry.modelHash = p.modelHash;
        entry.clonePlayer = false;
        entry.label = p.name;
        entry.source = "custom";
        entry.validation = director::ValidationState::validating;
        director::upsert_cast_model(directorCast_, entry);
        std::string err;
        if (!directorRuntime_ || !directorRuntime_->start_model_validation(
                session_, entry.kind, entry.modelHash, director_seed_position(), err)) {
            directorNotice_ = err.empty() ? "Model validation unavailable." : err;
            model_.status = directorNotice_;
            // No answer will come: not "checking" for ever.
            for (auto& m : directorCast_) {
                if (m.kind == entry.kind && m.modelHash == entry.modelHash && !m.clonePlayer &&
                    m.validation == director::ValidationState::validating)
                    m.validation = director::ValidationState::unverified;
            }
        } else {
            model_.status = "Validating model " + fmt_hex64(p.modelHash) + " with host...";
        }
        return true;
    }
    case Action::directorSnapProp: {
        const ui::Id id = cmd.actor ? cmd.actor : directorSelectedActor_;
        std::string why;
        if (!directorRuntime_ || !directorRuntime_->snap_to_ground(directorScene_, id, why)) {
            directorNotice_ = why.empty() ? "The game layer is not there." : why;
            model_.status = directorNotice_;
        }
        return true;
    }
    case Action::directorPickProp: {
        tracks::Frame live{};
        const auto cam = director_current_camera();
        if (!cam || !sceneCapture_ || !session_ || !sceneCapture_->latest(session_, live)) {
            model_.status = "Nothing to take: the game is not running a world the camera can see.";
            return true;
        }
        const auto hit = props::prop_in_view(live, cam->position,
                                             {-cam->back[0], -cam->back[1], -cam->back[2]});
        if (!hit) {
            model_.status = "No prop in the middle of the picture. Look straight at one, closer than 25 metres.";
            return true;
        }
        director::CastModelEntry e{};
        e.kind = XIAOHU_ACTOR_PROP;
        e.modelHash = (*live.props)[*hit].model_hash;
        e.source = "live";
        director::upsert_cast_model(directorCast_, e);
        ui::Command add{Action::directorAddActor};
        add.director.kind = XIAOHU_ACTOR_PROP;
        add.director.modelHash = e.modelHash;
        add.director.onGround = p.onGround;
        director_dispatch_action(add);
        return true;
    }
    case Action::directorSetWeather:
        directorScene_.weather.overrideEnabled = p.flag;
        directorScene_.weather.weatherFrom = p.weatherFrom;
        directorScene_.weather.weatherTo = p.weatherTo;
        directorScene_.weather.blend = std::clamp(p.weatherBlend, 0.0f, 1.0f);
        directorScene_.weather.label = p.name;
        if (p.weatherFrom != 0) {
            director::upsert_weather_entry(directorWeathers_, {p.weatherFrom, p.name, "custom"});
        }
        if (p.weatherTo != 0) {
            director::upsert_weather_entry(directorWeathers_, {p.weatherTo, {}, "custom"});
        }
        return true;
    case Action::directorSetTime:
        directorScene_.time.overrideEnabled = p.flag;
        directorScene_.time.hour = std::clamp(p.timeHour, 0, 23);
        directorScene_.time.minute = std::clamp(p.timeMinute, 0, 59);
        directorScene_.time.second = 0;
        return true;
    case Action::directorSetTheatre:
        directorScene_.theatre.pauseScripts = p.pauseScripts;
        directorScene_.theatre.suppressSpawns = p.suppressSpawns;
        directorScene_.theatre.freezeAmbient = p.freezeAmbient;
        directorScene_.theatre.hidePlayer = p.hidePlayer;
        return true;
    case Action::directorRehearse:
        director_rehearse();
        return true;
    case Action::directorAction:
        director_action();
        return true;
    case Action::directorCut:
        director_cut();
        return true;
    case Action::directorTeardown:
        director_teardown();
        return true;
    default:
        return director_anim_action(cmd);
    }
}

bool Controller::director_run_script_command(const CameraTestCommand& cmd,
                                             uint64_t frame,
                                             bool& editsCurrent,
                                             bool& handled,
                                             bool& keepWaiting,
                                             std::string& detail) {
    handled = false;
    keepWaiting = false;
    detail.clear();

    auto resolve_actor = [&](const CameraTestCommand& c) -> director::DirectorActor* {
        if (c.text == "selected" || c.u64Arg == 0) {
            if (auto* a = directorScene_.find_actor(directorSelectedActor_)) return a;
            if (!directorScene_.actors.empty()) return &directorScene_.actors.back();
            return nullptr;
        }
        return directorScene_.find_actor(c.u64Arg);
    };

    switch (cmd.kind) {
    case CameraTestCommand::director_new: {
        handled = true;
        ui::Command c{Action::directorNewScene};
        c.director.name = cmd.text;
        director_dispatch_action(c);
        detail = " name=" + directorScene_.name;
        return true;
    }
    case CameraTestCommand::director_cast: {
        handled = true;
        director_refresh_catalog();
        ui::Command c{Action::directorAddActor};
        c.director.name = cmd.text;
        c.director.outfitId = cmd.u32Arg;
        if (cmd.key == "player") {
            c.director.kind = XIAOHU_ACTOR_PED;
            c.director.clonePlayer = (cmd.u64Arg == 0);
            c.director.modelHash = cmd.u64Arg;
        } else if (cmd.key == "ped") {
            c.director.kind = XIAOHU_ACTOR_PED;
            c.director.clonePlayer = false;
            c.director.modelHash = cmd.u64Arg;
            if (c.director.modelHash == 0) {
                for (const auto& m : directorCast_) {
                    if (m.kind == XIAOHU_ACTOR_PED && !m.clonePlayer && m.modelHash != 0) {
                        c.director.modelHash = m.modelHash;
                        break;
                    }
                }
            }
            if (c.director.modelHash == 0) {
                detail = " reason=no_ped_model";
                return false;
            }
        } else if (cmd.key == "prop") {
            c.director.kind = XIAOHU_ACTOR_PROP;
            c.director.modelHash = cmd.u64Arg;
            c.director.onGround = cmd.flag;
            for (const auto& m : directorCast_) {
                if (c.director.modelHash) break;
                if (m.kind == XIAOHU_ACTOR_PROP && m.validation != director::ValidationState::invalid)
                    c.director.modelHash = m.modelHash;
            }
            if (c.director.modelHash == 0) {
                detail = " reason=no_prop_model";
                return false;
            }
        } else {
            c.director.kind = XIAOHU_ACTOR_VEHICLE;
            c.director.clonePlayer = false;
            c.director.modelHash = cmd.u64Arg;
            if (c.director.modelHash == 0) {
                for (const auto& m : directorCast_) {
                    if (m.kind == XIAOHU_ACTOR_VEHICLE && m.modelHash != 0) {
                        c.director.modelHash = m.modelHash;
                        break;
                    }
                }
            }
            if (c.director.modelHash == 0) {
                detail = " reason=no_vehicle_model";
                return false;
            }
        }
        if (cmd.hasPosArg) {
            c.director.flag = true;
            c.director.position = cmd.posArg;
            c.director.headingDegrees = static_cast<float>(cmd.yawArg);
        }
        const size_t before = directorScene_.actors.size();
        director_dispatch_action(c);
        if (directorScene_.actors.size() <= before) {
            detail = " reason=actor_limit";
            return false;
        }
        auto& added = directorScene_.actors.back();
        if (cmd.hasHeadingArg) added.headingDegrees = static_cast<float>(cmd.yawArg);
        detail = " actor=" + std::to_string(added.id) +
                 " kind=" + cmd.key +
                 " model=" + fmt_hex64(added.modelHash) +
                 " clone=" + (added.clonePlayer ? "1" : "0") +
                 " pos=" + fmt_f(added.position[0]) + "," + fmt_f(added.position[1]) + "," + fmt_f(added.position[2]) +
                 " heading=" + fmt_f(added.headingDegrees, 1);
        return true;
    }
    case CameraTestCommand::director_place: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        if (cmd.hasPosArg) {
            if (!director::valid_world_position(cmd.posArg)) {
                detail = " reason=invalid_pos";
                return false;
            }
            a->position = cmd.posArg;
            if (cmd.hasHeadingArg) a->headingDegrees = static_cast<float>(cmd.yawArg);
        } else {
            auto cam = director_current_camera();
            if (!cam) {
                detail = " reason=no_camera_pose";
                return false;
            }
            a->position = director::camera_placement_position(*cam, static_cast<float>(cmd.distArg));
            a->headingDegrees = cmd.hasHeadingArg
                ? static_cast<float>(cmd.yawArg)
                : director::camera_facing_heading_degrees(*cam, true);
            { std::lock_guard lock(directorCameraMutex_); directorScene_.stagingCamera = cam; }
        }
        detail = " actor=" + std::to_string(a->id) +
                 " pos=" + fmt_f(a->position[0]) + "," + fmt_f(a->position[1]) + "," + fmt_f(a->position[2]) +
                 " heading=" + fmt_f(a->headingDegrees, 1);
        return true;
    }
    case CameraTestCommand::director_heading: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        a->headingDegrees = static_cast<float>(cmd.yawArg);
        detail = " actor=" + std::to_string(a->id) + " heading=" + fmt_f(a->headingDegrees, 1);
        return true;
    }
    case CameraTestCommand::director_turn: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        a->position[2] += static_cast<float>(cmd.value);
        if (cmd.hasPosArg) {
            a->pitchDegrees = std::clamp(cmd.posArg[0], -89.0f, 89.0f);
            a->rollDegrees = cmd.posArg[1];
            a->headingDegrees = cmd.posArg[2];
        }
        detail = " actor=" + std::to_string(a->id) + " z=" + fmt_f(a->position[2]) +
                 " pitch=" + fmt_f(a->pitchDegrees, 1) + " roll=" + fmt_f(a->rollDegrees, 1) +
                 " heading=" + fmt_f(a->headingDegrees, 1);
        return true;
    }
    case CameraTestCommand::director_snap: {
        handled = true;
        if (!scriptWaitingDirector_) {
            lastDirectorSnap_.clear();
            directorNotice_.clear();
            auto* a = resolve_actor(cmd);
            ui::Command c{Action::directorSnapProp};
            c.actor = a ? a->id : 0;
            if (a) director_dispatch_action(c);
            if (!a || !directorNotice_.empty()) {
                detail = " ground=0 reason=" + (a ? directorNotice_ : std::string("actor_not_found"));
                return false;
            }
            scriptWaitingDirector_ = true;
            scriptDirectorWaitStartMs_ = GetTickCount64();
            scriptDirectorWaitStartFrame_ = frame;
            keepWaiting = true;
            return true;
        }
        if (directorActive_.load() && !directorSteppedThisFrame_) director_step();
        if (lastDirectorSnap_.empty() && directorActive_.load() &&
            GetTickCount64() - scriptDirectorWaitStartMs_ < sceneReadyTimeoutMs_) {
            keepWaiting = true;
            return true;
        }
        scriptDelayFrames_ += frame >= scriptDirectorWaitStartFrame_ ? (frame - scriptDirectorWaitStartFrame_) : 0;
        scriptWaitingDirector_ = false;
        detail = lastDirectorSnap_.empty() ? " ground=0 reason=no_answer" : lastDirectorSnap_;
        return detail.find("ground=1") != std::string::npos;
    }
    case CameraTestCommand::director_attach: {
        handled = true;
        auto* a = resolve_actor(cmd);
        const auto slot = props::parse_attach_slot(cmd.key);
        std::string why = a ? "" : "actor_not_found";
        const bool ok = a && director::attach_prop(directorScene_, a->id, cmd.u64Arg2,
            slot ? static_cast<int32_t>(*slot) : 0, why);
        if (ok && cmd.hasPosArg) a->attachOffset = cmd.posArg;
        detail = (a ? " actor=" + std::to_string(a->id) : std::string()) +
                 " holder=" + std::to_string(cmd.u64Arg2) + " slot=" + cmd.key;
        if (!ok) detail += " reason=" + why;
        return ok;
    }
    case CameraTestCommand::director_remove: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        ui::Command c{Action::directorRemoveActor};
        c.actor = a->id;
        detail = " actor=" + std::to_string(a->id);
        director_dispatch_action(c);
        detail += " actors=" + std::to_string(directorScene_.actors.size());
        return true;
    }
    case CameraTestCommand::director_pick: {
        handled = true;
        const size_t before = directorScene_.actors.size();
        ui::Command c{Action::directorPickProp};
        c.director.onGround = true;
        director_dispatch_action(c);
        const bool ok = directorScene_.actors.size() > before;
        detail = ok ? " actor=" + std::to_string(directorScene_.actors.back().id) +
                          " model=" + fmt_hex64(directorScene_.actors.back().modelHash) +
                          " name=" + directorScene_.actors.back().name
                    : " reason=" + model_.status;
        return ok;
    }
    case CameraTestCommand::director_pose: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        if (cmd.key == "clear") {
            a->pose = {};
            detail = " actor=" + std::to_string(a->id) + " bones=0";
            return true;
        }
        if (editing_ && !editsCurrent) editsCurrent = editing_->flush_sync(model_);
        ui::Command c{Action::directorCaptureActorPose};
        c.actor = a->id;
        c.value = cmd.hasTimeArg ? cmd.value : model_.playheadSeconds;
        c.director.sourceClipActorId = (cmd.key == "player") ? 0 : cmd.u64Arg2;
        director_dispatch_action(c);
        const bool ok = a->pose.active && !a->pose.bones.empty();
        detail = " actor=" + std::to_string(a->id) +
                 " bones=" + std::to_string(a->pose.bones.size()) +
                 " pose_flags=" + std::to_string(a->pose.poseFlags);
        if (!ok) detail += " reason=" + model_.status;
        return ok;
    }
    case CameraTestCommand::director_appearance: {
        handled = true;
        auto* a = resolve_actor(cmd);
        if (!a) {
            detail = " reason=actor_not_found";
            return false;
        }
        tracks::EntityAppearance ap = a->appearance.value_or(tracks::EntityAppearance{});
        if (cmd.flag) {
            a->outfitId = cmd.u32Arg;
            ap.appear_flags |= XIAOHU_APPEAR_HAS_PED_OUTFIT;
            ap.ped_outfit_id = cmd.u32Arg;
        }
        if (cmd.intArg >= 0) {
            ap.appear_flags |= XIAOHU_APPEAR_HAS_PAINT;
            ap.primary_color = static_cast<uint8_t>(cmd.intArg);
        }
        if (cmd.beginMs != UINT32_MAX) {
            ap.appear_flags |= XIAOHU_APPEAR_HAS_PAINT;
            ap.secondary_color = static_cast<uint8_t>(cmd.beginMs);
        }
        if (cmd.value >= 0.0) {
            ap.appear_flags |= XIAOHU_APPEAR_HAS_DIRT;
            ap.dirt_level = static_cast<float>(std::clamp(cmd.value, 0.0, 1.0));
        }
        a->appearance = ap;
        detail = " actor=" + std::to_string(a->id) + " flags=" + fmt_hex32(ap.appear_flags) +
                 " outfit=" + std::to_string(a->outfitId);
        return true;
    }
    case CameraTestCommand::director_weather: {
        handled = true;
        director_refresh_catalog();
        uint32_t wf = cmd.u32Arg;
        if (cmd.key == "observed" || cmd.key == "host") {
            if (!directorWeathers_.empty()) wf = directorWeathers_.front().hash;
            else {
                detail = " reason=no_weather_catalog";
                return false;
            }
        }
        ui::Command c{Action::directorSetWeather};
        c.director.flag = cmd.flag;
        c.director.weatherFrom = cmd.flag ? wf : 0;
        c.director.weatherTo = cmd.flag ? cmd.u32Arg2 : 0;
        c.director.weatherBlend = static_cast<float>(cmd.value);
        director_dispatch_action(c);
        detail = std::string(" enabled=") + (directorScene_.weather.overrideEnabled ? "1" : "0") +
                 " from=" + fmt_hex32(directorScene_.weather.weatherFrom) +
                 " to=" + fmt_hex32(directorScene_.weather.weatherTo) +
                 " blend=" + fmt_f(directorScene_.weather.blend, 2);
        return true;
    }
    case CameraTestCommand::director_time: {
        handled = true;
        ui::Command c{Action::directorSetTime};
        c.director.flag = cmd.flag;
        c.director.timeHour = static_cast<int>(cmd.u32Arg);
        c.director.timeMinute = static_cast<int>(cmd.u32Arg2);
        director_dispatch_action(c);
        detail = std::string(" enabled=") + (directorScene_.time.overrideEnabled ? "1" : "0") +
                 " time=" + std::to_string(directorScene_.time.hour) + ":" +
                 (directorScene_.time.minute < 10 ? "0" : "") + std::to_string(directorScene_.time.minute);
        return true;
    }
    case CameraTestCommand::director_save: {
        handled = true;
        const fs::path root = editing_ ? editing_->root() : default_edit_root();
        directorScene_.name = cmd.text;
        if (auto cam = director_current_camera()) {
            std::lock_guard lock(directorCameraMutex_);
            directorScene_.stagingCamera = cam;
        }
        fs::path outPath;
        std::string err;
        const bool ok = director::save_scene(root, directorScene_, outPath, err);
        if (ok) director_refresh_saved_scenes();
        detail = " name=" + directorScene_.name + " actors=" + std::to_string(directorScene_.actors.size()) +
                 (ok ? (" path=" + outPath.u8string()) : (" reason=" + err));
        return ok;
    }
    case CameraTestCommand::director_load: {
        handled = true;
        ui::Command c{Action::directorLoadScene};
        c.director.name = cmd.text;
        const std::string prevNotice = directorNotice_;
        directorNotice_.clear();
        director_dispatch_action(c);
        const bool ok = directorNotice_.empty();
        detail = " name=" + directorScene_.name + " actors=" + std::to_string(directorScene_.actors.size()) +
                 (ok ? "" : (" reason=" + directorNotice_));
        if (!ok && directorNotice_.empty()) directorNotice_ = prevNotice;
        return ok;
    }
    case CameraTestCommand::director_validate: {
        handled = true;
        if (!scriptWaitingDirector_) {
            lastDirectorValidation_.reset();
            ui::Command c{Action::directorValidateModel};
            c.director.kind = (cmd.key == "vehicle") ? XIAOHU_ACTOR_VEHICLE
                            : (cmd.key == "prop") ? XIAOHU_ACTOR_PROP : XIAOHU_ACTOR_PED;
            c.director.modelHash = cmd.u64Arg;
            directorNotice_.clear();
            director_dispatch_action(c);
            director_refresh_catalog();
            if (directorRuntime_ && directorRuntime_->validation_in_progress()) {
                scriptWaitingDirector_ = true;
                scriptDirectorWaitStartMs_ = GetTickCount64();
                scriptDirectorWaitStartFrame_ = frame;
                keepWaiting = true;
                return true;
            }
        } else {
            director_refresh_catalog();
            const uint64_t elapsedMs = GetTickCount64() - scriptDirectorWaitStartMs_;
            if (directorRuntime_ && directorRuntime_->validation_in_progress() && elapsedMs < sceneReadyTimeoutMs_) {
                keepWaiting = true;
                return true;
            }
            const uint64_t waited = frame >= scriptDirectorWaitStartFrame_ ? (frame - scriptDirectorWaitStartFrame_) : 0;
            scriptDelayFrames_ += waited;
            scriptWaitingDirector_ = false;
        }
        const bool haveResult = lastDirectorValidation_.has_value() &&
            lastDirectorValidation_->modelHash == cmd.u64Arg;
        const auto resState = haveResult ? lastDirectorValidation_->result : director::ValidationState::unverified;
        detail = " kind=" + cmd.key +
                 " model=" + fmt_hex64(cmd.u64Arg) +
                 " result=" + director::validation_state_str(resState);
        if (!haveResult && !directorNotice_.empty()) detail += " reason=" + directorNotice_;
        return haveResult && (resState == director::ValidationState::valid ||
                              resState == director::ValidationState::invalid);
    }
    case CameraTestCommand::director_rehearse: {
        handled = true;
        if (!scriptWaitingDirector_) {
            if (!director_rehearse()) {
                detail = " reason=" + model_.status;
                return false;
            }
            const auto sum = directorRuntime_->summary();
            if (directorActive_.load() && sum.pending > 0) {
                scriptWaitingDirector_ = true;
                scriptDirectorWaitStartMs_ = GetTickCount64();
                scriptDirectorWaitStartFrame_ = frame;
                keepWaiting = true;
                return true;
            }
        } else {
            if (directorActive_.load() && !directorSteppedThisFrame_) {
                director_step();
            }
            const auto sum = directorRuntime_->summary();
            const uint64_t elapsedMs = GetTickCount64() - scriptDirectorWaitStartMs_;
            if (directorActive_.load() && sum.pending > 0 && elapsedMs < sceneReadyTimeoutMs_) {
                keepWaiting = true;
                return true;
            }
            const uint64_t waited = frame >= scriptDirectorWaitStartFrame_ ? (frame - scriptDirectorWaitStartFrame_) : 0;
            scriptDelayFrames_ += waited;
            scriptWaitingDirector_ = false;
        }
        const auto sum = directorRuntime_->summary();
        const bool ok = directorActive_.load() && sum.pending == 0 && (sum.ready > 0 || sum.total == 0);
        detail = " lease=" + std::to_string(sum.leaseId) +
                 " actors=" + std::to_string(sum.total) +
                 " ready=" + std::to_string(sum.ready) +
                 " pending=" + std::to_string(sum.pending) +
                 " failed=" + std::to_string(sum.failed) +
                 " statuses=" + sum.format_statuses();
        if (sum.failed > 0) detail += " failures=" + sum.format_failures();
        return ok;
    }
    case CameraTestCommand::director_action: {
        handled = true;
        const bool ok = director_action();
        detail = std::string(" recording=") + (model_.recording ? "1" : "0") +
                 " lease=" + std::to_string(directorRuntime_ ? directorRuntime_->lease_id() : 0);
        if (!ok) detail += " reason=" + model_.status;
        return ok;
    }
    case CameraTestCommand::director_cut: {
        handled = true;
        const bool ok = director_cut();
        detail = std::string(" recording=") + (model_.recording ? "1" : "0") +
                 " still_rehearsing=" + (directorActive_.load() ? "1" : "0");
        if (!ok) detail += " reason=" + model_.status;
        return ok;
    }
    case CameraTestCommand::director_anim:
    case CameraTestCommand::director_anim_report:
        handled = true;
        return director_anim_script(cmd, frame, keepWaiting, detail);
    case CameraTestCommand::director_teardown: {
        handled = true;
        const bool torn = director_teardown();
        detail = std::string(" torn=") + (torn ? "1" : "0") +
                 " active=" + (directorActive_.load() ? "1" : "0") +
                 " recording=" + (model_.recording ? "1" : "0");
        return true;
    }
    default:
        return false;
    }
}

} // namespace replay::controller
