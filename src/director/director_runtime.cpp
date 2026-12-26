// SPDX-License-Identifier: GPL-3.0-only
#include "replay/director_runtime.hpp"
#include "replay/props.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>

namespace replay::director {

namespace {
XiaohuTransform to_host_transform(const tracks::Transform& t) noexcept {
    XiaohuTransform out{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            out.axes[r][c] = t.axes[r][c];
    for (unsigned i = 0; i < 3; ++i)
        out.pos[i] = t.position[i];
    return out;
}

XiaohuEntityAppearance to_host_appearance(const tracks::EntityAppearance& src) noexcept {
    XiaohuEntityAppearance out{};
    out.appear_flags = src.appear_flags;
    out.primary_color = src.primary_color;
    out.secondary_color = src.secondary_color;
    out.lights_byte = src.lights_byte;
    out.door_present_mask = src.door_present_mask;
    out.custom_color_rgba = src.custom_color_rgba;
    out.dirt_level = std::isfinite(src.dirt_level) ? std::clamp(src.dirt_level, 0.0f, 1.0f) : 0.0f;
    for (unsigned d = 0; d < 6; ++d) {
        out.door_open_ratios[d] = std::isfinite(src.door_open_ratios[d])
            ? std::clamp(src.door_open_ratios[d], 0.0f, 1.0f) : 0.0f;
    }
    out.tyre_burst_flags = src.tyre_burst_flags;
    out.ped_outfit_id = src.ped_outfit_id;
    return out;
}

const char* kind_label(std::uint32_t kind) noexcept {
    switch (kind) {
    case XIAOHU_ACTOR_PED: return "ped";
    case XIAOHU_ACTOR_VEHICLE: return "vehicle";
    case XIAOHU_ACTOR_PROP: return "prop";
    default: return "actor";
    }
}

std::optional<tracks::EntityAppearance> effective_appearance(const DirectorActor& actor) {
    if (actor.appearance && actor.appearance->appear_flags != 0) {
        tracks::EntityAppearance ap = *actor.appearance;
        if (actor.kind == XIAOHU_ACTOR_PED && actor.outfitId != 0 &&
            !(ap.appear_flags & XIAOHU_APPEAR_HAS_PED_OUTFIT)) {
            ap.appear_flags |= XIAOHU_APPEAR_HAS_PED_OUTFIT;
            ap.ped_outfit_id = actor.outfitId;
        }
        return ap;
    }
    if (actor.kind == XIAOHU_ACTOR_PED && actor.outfitId != 0) {
        tracks::EntityAppearance ap{};
        ap.appear_flags = XIAOHU_APPEAR_HAS_PED_OUTFIT;
        ap.ped_outfit_id = actor.outfitId;
        return ap;
    }
    return std::nullopt;
}
} // namespace

std::string StagingSummary::format_statuses() const {
    if (actors.empty()) return "none";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    for (std::size_t i = 0; i < actors.size(); ++i) {
        if (i) out << ',';
        out << actors[i].actorId << ':' << actors[i].puppetId << ':' << actors[i].status;
    }
    return out.str();
}

std::string StagingSummary::format_failures() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    bool any = false;
    for (const auto& a : actors) {
        if (a.status != -1) continue;
        if (any) out << ',';
        any = true;
        out << kind_label(a.kind) << '#' << a.actorId
            << ":0x" << std::hex << a.modelHash << std::dec
            << ':' << scene::puppet_failure_reason_str(a.failureReason);
    }
    return any ? out.str() : "none";
}

DirectorRuntime::DirectorRuntime(const XiaohuModApiV4* api) : api_(api) {}

DirectorRuntime::~DirectorRuntime() {
    teardown();
    cancel_probe();
}

void DirectorRuntime::set_api(const XiaohuModApiV4* api) noexcept {
    if (api == api_) return;
    teardown();
    cancel_probe();
    api_ = api;
}

void DirectorRuntime::set_max_creates_per_frame(std::uint32_t n) noexcept {
    maxCreatesPerFrame_ = std::clamp<std::uint32_t>(n, 1, 64);
}

bool DirectorRuntime::supports_staging() const noexcept {
    return api_ &&
           (api_->scene_capabilities & XIAOHU_SCENE_PUPPET_PLAYBACK) != 0 &&
           api_->scene_enter && api_->scene_exit &&
           api_->puppet_create && api_->puppet_status &&
           api_->puppet_destroy && api_->scene_apply_frame;
}

bool DirectorRuntime::supports_pose_override() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_POSE_OVERRIDE) != 0;
}

bool DirectorRuntime::supports_appearance() const noexcept {
    constexpr std::size_t kMinSize =
        offsetof(XiaohuModApiV4, puppet_set_appearance) + sizeof(api_->puppet_set_appearance);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_APPEARANCE) != 0 &&
           api_->puppet_set_appearance != nullptr;
}

bool DirectorRuntime::supports_vehicle_paint_ext() const noexcept {
    constexpr std::size_t kMinSize =
        offsetof(XiaohuModApiV4, puppet_set_vehicle_paint) + sizeof(api_->puppet_set_vehicle_paint);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_VEHICLE_PAINT_EXT) != 0 &&
           api_->puppet_set_vehicle_paint != nullptr;
}

bool DirectorRuntime::supports_world_theatre() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_WORLD_THEATRE) != 0;
}

bool DirectorRuntime::supports_theatre_isolation() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_THEATRE_ISOLATION) != 0;
}

bool DirectorRuntime::supports_query_model_valid() const noexcept {
    constexpr std::size_t kMinSize =
        offsetof(XiaohuModApiV4, query_model_valid) + sizeof(api_->query_model_valid);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_DIRECTOR_QUERIES) != 0 &&
           api_->query_model_valid != nullptr;
}

bool DirectorRuntime::supports_list_weather_hashes() const noexcept {
    constexpr std::size_t kMinSize =
        offsetof(XiaohuModApiV4, list_weather_hashes) + sizeof(api_->list_weather_hashes);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_DIRECTOR_QUERIES) != 0 &&
           api_->list_weather_hashes != nullptr;
}

bool DirectorRuntime::supports_calendar_restore() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_CALENDAR_RESTORE) != 0;
}

bool DirectorRuntime::supports_puppet_anim() const noexcept {
    return anim_api_supported(api_);
}

// Gives the host an animation once per revision and keeps its answer for the screen.
void DirectorRuntime::step_anim(const DirectorActor& actor, LivePuppet& lp) {
    if (actor.kind != XIAOHU_ACTOR_PED) return;
    if (!actor.anim.active) {
        if (lp.animRevision && supports_puppet_anim())
            api_->puppet_stop_clip(leaseId_, lp.puppetId, 0.25f);
        lp.animRevision = 0;
        lp.anim = {};
        return;
    }
    const std::uint32_t revision = std::max(1u, actor.anim.revision);
    if (lp.animRevision != revision) {
        lp.animRevision = revision;
        lp.anim = {};
        std::int32_t rc = -static_cast<std::int32_t>(XIAOHU_ANIM_UNSUPPORTED);
        if (!valid_anim(actor.anim)) {
            rc = -static_cast<std::int32_t>(XIAOHU_ANIM_BAD_REQUEST);
        } else if (supports_puppet_anim()) {
            XiaohuAnimRequest r{};
            r.size = sizeof(r);
            r.dict_hash = actor.anim.dictHash;
            r.clip_hash = actor.anim.clipHash;
            r.flags = actor.anim.loop ? XIAOHU_ANIM_LOOP
                : (actor.anim.holdLast ? XIAOHU_ANIM_HOLD_LAST_FRAME : 0u);
            r.blend_in_s = actor.anim.blendInSeconds;
            r.blend_out_s = actor.anim.blendOutSeconds;
            r.rate = actor.anim.rate;
            rc = api_->puppet_play_clip(leaseId_, lp.puppetId, &r);
        }
        lp.anim.state = rc == 1 ? XIAOHU_ANIM_LOADING : XIAOHU_ANIM_REFUSED;
        if (rc != 1) {
            // A clip that ran before must not run on under the name of this one.
            if (supports_puppet_anim()) api_->puppet_stop_clip(leaseId_, lp.puppetId, 0.25f);
            lp.anim.refusal = rc < 0 ? static_cast<std::uint32_t>(-rc) : XIAOHU_ANIM_UNSUPPORTED;
        }
        if (logger_) {
            std::ostringstream msg;
            msg.imbue(std::locale::classic());
            msg << "ReplayEditor director anim actor_id=" << actor.id << " puppet_id=" << lp.puppetId
                << " dict=0x" << std::hex << actor.anim.dictHash << " clip=0x" << actor.anim.clipHash
                << std::dec << " answer=" << rc;
            logger_(msg.str());
        }
        return;
    }
    if (lp.anim.state != XIAOHU_ANIM_REFUSED && supports_puppet_anim()) {
        XiaohuAnimStatus st{};
        st.size = sizeof(st);
        api_->puppet_clip_status(leaseId_, lp.puppetId, &st);
        lp.anim = st;
    }
}

bool DirectorRuntime::supports_props() const noexcept {
    constexpr std::size_t kMinSize =
        offsetof(XiaohuModApiV4, puppet_snap_result) + sizeof(api_->puppet_snap_result);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_PROP_PUPPETS) != 0 &&
           api_->puppet_snap_to_ground != nullptr && api_->puppet_snap_result != nullptr;
}

bool DirectorRuntime::snap_to_ground(const DirectorScene& scene, std::uint64_t actorId,
                                     std::string& error) {
    const auto* actor = scene.find_actor(actorId);
    if (!actor || actor->kind != XIAOHU_ACTOR_PROP) {
        error = "Only a prop can be set on the ground. Select a prop first.";
        return false;
    }
    if (actor->parentActorId) {
        error = "This prop is held by an actor. Take it out of the hand first.";
        return false;
    }
    const auto it = puppets_.find(actorId);
    if (!leaseId_ || it == puppets_.end() || it->second.state != PuppetState::ready) {
        error = "Start the rehearsal first: the ground is only there while the prop stands in the world.";
        return false;
    }
    if (!supports_props() || !api_->puppet_snap_to_ground(leaseId_, it->second.puppetId)) {
        error = "The game could not set this prop down.";
        return false;
    }
    snaps_[actorId] = 0;
    return true;
}

std::vector<DirectorRuntime::SnapEvent> DirectorRuntime::take_snap_events() {
    std::vector<SnapEvent> out;
    out.swap(snapEvents_);
    return out;
}

void DirectorRuntime::poll_snaps() {
    for (auto it = snaps_.begin(); it != snaps_.end();) {
        const auto pit = puppets_.find(it->first);
        std::int32_t answer = -1;
        XiaohuTransform place{};
        if (pit != puppets_.end() && pit->second.state == PuppetState::ready && supports_props())
            answer = api_->puppet_snap_result(leaseId_, pit->second.puppetId, &place);
        if (answer == 0 && ++it->second < 120) {
            ++it;
            continue;
        }
        SnapEvent ev{it->first, std::nullopt};
        if (answer == 1) {
            tracks::Transform tf{};
            for (unsigned r = 0; r < 3; ++r)
                for (unsigned c = 0; c < 3; ++c)
                    tf.axes[r][c] = place.axes[r][c];
            for (unsigned k = 0; k < 3; ++k) tf.position[k] = place.pos[k];
            if (valid_world_position(tf.position)) ev.place = tf;
        }
        snapEvents_.push_back(ev);
        it = snaps_.erase(it);
    }
}

std::int32_t DirectorRuntime::query_model_valid(std::uint32_t kind, std::uint64_t modelHash) const noexcept {
    if (!supports_query_model_valid() || modelHash == 0) return -1;
    if (!known_actor_kind(kind)) return 0;
    if (kind == XIAOHU_ACTOR_PROP && !supports_props()) return -1;
    return api_->query_model_valid(modelHash, kind);
}

bool DirectorRuntime::query_weather_hashes(std::vector<std::uint32_t>& out) const {
    out.clear();
    if (!supports_list_weather_hashes()) return false;
    const std::uint32_t total = api_->list_weather_hashes(nullptr, 0);
    if (total == 0) return false;
    const std::uint32_t cap = std::min<std::uint32_t>(total, 256u);
    std::vector<std::uint32_t> buf(cap, 0u);
    const std::uint32_t got = api_->list_weather_hashes(buf.data(), cap);
    const std::uint32_t n = std::min<std::uint32_t>(got, cap);
    out.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        if (buf[i] != 0 && std::find(out.begin(), out.end(), buf[i]) == out.end()) {
            out.push_back(buf[i]);
        }
    }
    return !out.empty();
}

void DirectorRuntime::record_model_validation(std::uint32_t kind, std::uint64_t modelHash,
                                              ValidationState state, const std::string& detail) {
    if (modelHash == 0) return;
    validationEvents_.push_back({kind, modelHash, state, detail});
}

std::vector<ModelValidationEvent> DirectorRuntime::take_validation_events() {
    std::vector<ModelValidationEvent> out;
    out.swap(validationEvents_);
    return out;
}

bool DirectorRuntime::rehearse(std::uint64_t sessionEpoch,
                               const DirectorScene& scene,
                               const std::optional<world::Clock>& liveClock,
                               std::string& error,
                               const std::optional<WeatherSnapshot>& liveWeather) {
    lastEnterStatus_ = XIAOHU_SCENE_ENTER_REFUSED;
    if (!sessionEpoch) {
        error = "Director staging requires a verified local session.";
        return false;
    }
    if (!supports_staging()) {
        error = "Host lacks v4 scene puppet playback capability.";
        return false;
    }
    if (leaseId_) {
        if (sessionEpoch_ == sessionEpoch) {
            const auto sr = step(scene, liveClock, liveWeather);
            if (sr == StepResult::failed) {
                error = "Director staging lease lost.";
                return false;
            }
            return true;
        }
        teardown();
    }
    // Cancel any standalone idle validation lease before acquiring the rehearsal lease.
    if (probe_ && probe_->ownsLease) cancel_probe();

    // Pre-validate cast models synchronously against host CModelInfo before entering rehearsal.
    if (supports_query_model_valid() && !scene.actors.empty()) {
        std::size_t validCount = 0;
        std::size_t invalidCount = 0;
        std::ostringstream badModels;
        badModels.imbue(std::locale::classic());
        for (const auto& a : scene.actors) {
            if (!a.id) continue;
            if (a.kind == XIAOHU_ACTOR_PED && a.clonePlayer) {
                ++validCount;
                continue;
            }
            if (a.modelHash == 0) {
                ++invalidCount;
                continue;
            }
            const std::int32_t qv = query_model_valid(a.kind, a.modelHash);
            if (qv == 1) {
                record_model_validation(a.kind, a.modelHash, ValidationState::valid,
                                        "host query_model_valid confirmed");
                ++validCount;
            } else if (qv == 0) {
                record_model_validation(a.kind, a.modelHash, ValidationState::invalid,
                                        "host query_model_valid rejected");
                if (invalidCount) badModels << ", ";
                badModels << "0x" << std::hex << a.modelHash << std::dec;
                ++invalidCount;
            } else {
                // World not ready (-1): allow rehearsal enter to probe/retry normally.
                ++validCount;
            }
        }
        if (validCount == 0 && invalidCount > 0) {
            error = "Director rehearsal refused: invalid cast model(s) (" + badModels.str() + ").";
            return false;
        }
    }

    const std::uint32_t theatreFlags = scene.theatre.to_host_flags(api_->scene_capabilities);
    std::uint64_t outLease = 0;
    const std::int32_t rc = api_->scene_enter(sessionEpoch, theatreFlags, &outLease);
    lastEnterStatus_ = rc;
    if (rc != XIAOHU_SCENE_ENTER_OK || !outLease) {
        if (rc == XIAOHU_SCENE_ENTER_NOT_READY) {
            error = "World is still loading; retry Director rehearsal shortly.";
        } else if (rc == -2) { // host: a mission is on
            error = "Director is not available during a mission. Finish or leave it first.";
        } else {
            error = "Host refused Director scene lease.";
        }
        return false;
    }
    leaseId_ = outLease;
    sessionEpoch_ = sessionEpoch;
    sampleSerial_ = 0;
    preRehearsalClock_ = liveClock;
    timeWasOverridden_ = false;
    preRehearsalWeather_ = liveWeather;
    weatherWasOverridden_ = false;
    puppets_.clear();
    actorOrder_.clear();

    if (logger_) {
        std::ostringstream msg;
        msg.imbue(std::locale::classic());
        msg << "ReplayEditor director rehearse lease=" << leaseId_
            << " actors=" << scene.actors.size()
            << " theatre_flags=0x" << std::hex << theatreFlags;
        logger_(msg.str());
    }

    const auto sr = step(scene, liveClock, liveWeather);
    if (sr == StepResult::failed) {
        teardown();
        error = "Director scene frame staging failed.";
        return false;
    }
    return true;
}

DirectorRuntime::StepResult DirectorRuntime::step(const DirectorScene& scene,
                                                  const std::optional<world::Clock>& liveClock,
                                                  const std::optional<WeatherSnapshot>& liveWeather) {
    if (!leaseId_ || !api_ || !api_->puppet_create || !api_->puppet_status || !api_->scene_apply_frame)
        return StepResult::failed;

    if (!preRehearsalClock_ && liveClock) preRehearsalClock_ = liveClock;
    if (!preRehearsalWeather_ && !weatherWasOverridden_ && liveWeather) preRehearsalWeather_ = liveWeather;

    // 0. Poll standalone/in-lease model validation probe if active.
    poll_validation(sessionEpoch_);

    // 1. Poll status of existing live puppets.
    for (auto& kv : puppets_) {
        auto& rec = kv.second;
        if (rec.state == PuppetState::failed || rec.state == PuppetState::queued || !rec.puppetId)
            continue;
        const std::int32_t st = api_->puppet_status(leaseId_, rec.puppetId);
        const auto prevState = rec.state;
        rec.lastStatus = st;
        if (st == 1) {
            rec.state = PuppetState::ready;
            if (prevState != PuppetState::ready && !rec.clonePlayer && rec.modelHash != 0) {
                record_model_validation(rec.kind, rec.modelHash, ValidationState::valid, "ready");
            }
        } else if (st == 0) {
            rec.state = PuppetState::pending;
        } else {
            if (api_->puppet_destroy) api_->puppet_destroy(leaseId_, rec.puppetId);
            rec.puppetId = 0;
            rec.state = PuppetState::failed;
            rec.lastStatus = -1;
            rec.failureReason = scene::PuppetFailureReason::status_failed;
            rec.failureDetail = "host puppet_status failed";
            if (!rec.clonePlayer && rec.modelHash != 0) {
                record_model_validation(rec.kind, rec.modelHash, ValidationState::invalid,
                                        "host rejected or failed model");
            }
        }
    }

    // 2. Sync puppets_ against scene.actors (destroy removed or re-cast actors).
    std::set<std::uint64_t> desiredIds;
    actorOrder_.clear();
    actorOrder_.reserve(scene.actors.size());
    for (const auto& a : scene.actors) {
        if (!a.id) continue;
        desiredIds.insert(a.id);
        actorOrder_.push_back(a.id);
    }

    for (auto it = puppets_.begin(); it != puppets_.end();) {
        const DirectorActor* actor = scene.find_actor(it->first);
        const bool removed = (actor == nullptr);
        const bool recast = actor && (actor->kind != it->second.kind ||
                                      actor->modelHash != it->second.modelHash ||
                                      actor->clonePlayer != it->second.clonePlayer);
        if (removed || recast) {
            if (it->second.puppetId && api_->puppet_destroy) {
                api_->puppet_destroy(leaseId_, it->second.puppetId);
            }
            it = puppets_.erase(it);
        } else {
            ++it;
        }
    }

    // 3. Enqueue newly added/re-cast actors and stagger puppet_create.
    for (const auto& a : scene.actors) {
        if (!a.id) continue;
        if (puppets_.find(a.id) != puppets_.end()) continue;
        LivePuppet lp{};
        lp.actorId = a.id;
        lp.kind = a.kind;
        lp.modelHash = a.modelHash;
        lp.clonePlayer = a.clonePlayer;
        const bool validModel = (a.kind == XIAOHU_ACTOR_PED && (a.clonePlayer || a.modelHash != 0)) ||
                                (known_actor_kind(a.kind) && a.modelHash != 0);
        if (a.kind == XIAOHU_ACTOR_PROP && !supports_props()) {
            lp.state = PuppetState::failed;
            lp.lastStatus = -1;
            lp.failureReason = scene::PuppetFailureReason::create_refused;
            lp.failureDetail = "this version of the game layer cannot place props; update it";
        } else if (!validModel || !valid_world_position(a.position)) {
            lp.state = PuppetState::failed;
            lp.lastStatus = -1;
            lp.failureReason = scene::PuppetFailureReason::create_refused;
            lp.failureDetail = validModel ? "invalid world coordinates" : "missing model hash";
        } else if (!a.clonePlayer && a.modelHash != 0 && supports_query_model_valid() &&
                   query_model_valid(a.kind, a.modelHash) == 0) {
            lp.state = PuppetState::failed;
            lp.lastStatus = -1;
            lp.failureReason = scene::PuppetFailureReason::create_refused;
            lp.failureDetail = "invalid model (host query_model_valid)";
            record_model_validation(a.kind, a.modelHash, ValidationState::invalid,
                                    "host query_model_valid rejected");
        } else {
            lp.state = PuppetState::queued;
            lp.lastStatus = 0;
        }
        puppets_.emplace(a.id, std::move(lp));
    }

    std::uint32_t createsThisFrame = 0;
    for (const auto& a : scene.actors) {
        if (createsThisFrame >= maxCreatesPerFrame_) break;
        auto it = puppets_.find(a.id);
        if (it == puppets_.end() || it->second.state != PuppetState::queued) continue;

        XiaohuPuppetDesc desc{};
        desc.size = sizeof(XiaohuPuppetDesc);
        desc.kind = a.kind;
        desc.model_hash = a.clonePlayer ? 0 : a.modelHash;
        desc.outfit_or_flags = a.outfitId;
        std::uint32_t dflags = 0;
        if (a.kind == XIAOHU_ACTOR_PED && a.clonePlayer) dflags |= XIAOHU_PUPPET_DESC_CLONE_PLAYER;
        if (a.kind == XIAOHU_ACTOR_PED && a.outfitId != 0) dflags |= XIAOHU_PUPPET_DESC_APPLY_OUTFIT;
        desc.desc_flags = dflags;
        desc.initial = to_host_transform(actor_transform(a));

        std::uint64_t pid = 0;
        const std::int32_t ok = api_->puppet_create(leaseId_, &desc, &pid);
        ++createsThisFrame;
        if (ok && pid) {
            it->second.puppetId = pid;
            const std::int32_t st = api_->puppet_status(leaseId_, pid);
            it->second.lastStatus = st;
            if (st == 1) {
                it->second.state = PuppetState::ready;
                if (!a.clonePlayer && a.modelHash != 0) {
                    record_model_validation(a.kind, a.modelHash, ValidationState::valid, "ready");
                }
            } else if (st == 0) {
                it->second.state = PuppetState::pending;
            } else {
                if (api_->puppet_destroy) api_->puppet_destroy(leaseId_, pid);
                it->second.puppetId = 0;
                it->second.state = PuppetState::failed;
                it->second.lastStatus = -1;
                it->second.failureReason = scene::PuppetFailureReason::status_failed;
                it->second.failureDetail = "host puppet_status failed";
                if (!a.clonePlayer && a.modelHash != 0) {
                    record_model_validation(a.kind, a.modelHash, ValidationState::invalid,
                                            "host rejected or failed model");
                }
            }
        } else {
            it->second.puppetId = 0;
            it->second.state = PuppetState::failed;
            it->second.lastStatus = -1;
            it->second.failureReason = scene::PuppetFailureReason::create_refused;
            it->second.failureDetail = "host puppet_create refused";
            if (!a.clonePlayer && a.modelHash != 0) {
                record_model_validation(a.kind, a.modelHash, ValidationState::invalid,
                                        "host puppet_create refused");
            }
        }
    }

    // 4. Build ready puppet map for vehicle seating + apply appearances + build pose list.
    std::map<std::uint64_t, std::uint64_t> actorToReadyPuppet;
    for (const auto& kv : puppets_) {
        if (kv.second.state == PuppetState::ready && kv.second.puppetId) {
            actorToReadyPuppet[kv.first] = kv.second.puppetId;
        }
    }

    const bool canAppear = supports_appearance();
    const bool canPose = supports_pose_override();

    std::vector<std::vector<XiaohuBoneQts>> boneBuffers;
    boneBuffers.reserve(scene.actors.size());
    std::vector<XiaohuPuppetPose> poses;
    poses.reserve(scene.actors.size() + 1);
    std::vector<const DirectorActor*> appliedActors;
    std::vector<LivePuppet*> appliedPuppets;

    for (const auto& a : scene.actors) {
        auto it = puppets_.find(a.id);
        if (it == puppets_.end() || it->second.state != PuppetState::ready || !it->second.puppetId)
            continue;
        auto& lp = it->second;

        if (canAppear) {
            if (auto ap = effective_appearance(a)) {
                if (!lp.appearanceApplied || lp.lastAppearance != *ap) {
                    const XiaohuEntityAppearance hostAp = to_host_appearance(*ap);
                    if (api_->puppet_set_appearance(leaseId_, lp.puppetId, &hostAp)) {
                        lp.lastAppearance = *ap;
                        lp.appearanceApplied = true;
                    }
                }
            }
        }

        step_anim(a, lp);

        XiaohuPuppetPose p{};
        p.puppet_id = lp.puppetId;
        p.visible = a.visible ? 1u : 0u;
        p.transform = to_host_transform(actor_transform(a));
        p.parent_puppet_id = 0;
        p.seat_or_slot = -3;
        std::uint64_t holder = 0;
        if (a.kind == XIAOHU_ACTOR_PROP && a.parentActorId != 0) {
            // Until its actor is there, a held prop is not seen lying about.
            const auto pit = actorToReadyPuppet.find(a.parentActorId);
            if (pit == actorToReadyPuppet.end()) p.visible = 0u;
            else holder = pit->second;
        }
        if (a.kind == XIAOHU_ACTOR_PED && a.parentActorId != 0) {
            auto pit = actorToReadyPuppet.find(a.parentActorId);
            if (pit != actorToReadyPuppet.end() && pit->second != lp.puppetId) {
                p.parent_puppet_id = pit->second;
                p.seat_or_slot = a.seatOrSlot;
            }
        }

        p.bone_count = 0;
        p.bones = nullptr;
        p.pose_flags = XIAOHU_PUPPET_POSE_AUTO;
        if (holder) {
            p.parent_puppet_id = holder;
            p.seat_or_slot = a.seatOrSlot;
            p.pose_flags = XIAOHU_PUPPET_POSE_PROP_ATTACH;
            p.transform = to_host_transform(attach_transform(a));
        }
        if (canPose && a.kind == XIAOHU_ACTOR_PED && a.pose.active && !a.pose.bones.empty() && a.pose.bones.size() <= max_pose_bones) {
            std::vector<XiaohuBoneQts> buf(a.pose.bones.size());
            bool okBones = true;
            for (std::size_t i = 0; i < a.pose.bones.size(); ++i) {
                const auto& src = a.pose.bones[i];
                for (unsigned k = 0; k < 4; ++k) buf[i].quat[k] = src.quat[k];
                for (unsigned k = 0; k < 3; ++k) buf[i].trans[k] = src.trans[k];
                buf[i].pad0 = 0.0f;
                for (unsigned k = 0; k < 3; ++k) buf[i].scale[k] = src.scale[k];
                buf[i].pad1 = 0.0f;
                for (float v : buf[i].quat) if (!std::isfinite(v)) okBones = false;
                for (float v : buf[i].trans) if (!std::isfinite(v)) okBones = false;
                for (float v : buf[i].scale) if (!std::isfinite(v)) okBones = false;
                if (!okBones) break;
            }
            if (okBones) {
                boneBuffers.push_back(std::move(buf));
                p.bone_count = static_cast<std::uint32_t>(boneBuffers.back().size());
                p.bones = boneBuffers.back().data();
                p.pose_flags = a.pose.poseFlags;
            }
        }
        poses.push_back(p);
        appliedActors.push_back(&a);
        appliedPuppets.push_back(&lp);
    }

    // Keep any in-lease model probe hidden so it never flashes in the scene.
    if (probe_ && !probe_->ownsLease && probe_->leaseId == leaseId_ && probe_->puppetId) {
        XiaohuPuppetPose hidden{};
        hidden.puppet_id = probe_->puppetId;
        hidden.visible = 0;
        hidden.seat_or_slot = -3;
        hidden.transform.axes[0][0] = 1.0f;
        hidden.transform.axes[1][1] = 1.0f;
        hidden.transform.axes[2][2] = 1.0f;
        poses.push_back(hidden);
    }

    // 5. Calendar & weather staging.
    std::array<std::int32_t, 8> calWords{};
    const std::int32_t* calPtr = nullptr;
    if (scene.time.overrideEnabled) {
        calWords = build_calendar_words(scene.time, preRehearsalClock_ ? preRehearsalClock_ : liveClock);
        calPtr = calWords.data();
        timeWasOverridden_ = true;
    } else if (timeWasOverridden_ && preRehearsalClock_) {
        const auto& c = *preRehearsalClock_;
        calWords = {c.weekday, c.day, c.month_zero_based, c.year,
                    c.hour, c.minute, c.second, c.millisecond};
        calPtr = calWords.data();
        timeWasOverridden_ = false;
    }

    std::uint32_t wf = 0, wt = 0;
    float wb = 0.0f;
    if (scene.weather.overrideEnabled && (scene.weather.weatherFrom != 0 || scene.weather.weatherTo != 0)) {
        wf = scene.weather.weatherFrom;
        wt = scene.weather.weatherTo;
        wb = std::clamp(std::isfinite(scene.weather.blend) ? scene.weather.blend : 0.0f, 0.0f, 1.0f);
        weatherWasOverridden_ = true;
    } else if (weatherWasOverridden_ && preRehearsalWeather_) {
        wf = preRehearsalWeather_->from;
        wt = preRehearsalWeather_->to;
        wb = std::clamp(std::isfinite(preRehearsalWeather_->blend) ? preRehearsalWeather_->blend : 0.0f,
                        0.0f, 1.0f);
        weatherWasOverridden_ = false;
    }

    const std::int32_t applied = api_->scene_apply_frame(
        leaseId_, ++sampleSerial_,
        poses.empty() ? nullptr : poses.data(),
        static_cast<std::uint32_t>(poses.size()),
        calPtr, wf, wt, wb);
    if (!applied) return StepResult::failed;

    if (logger_) {
        for (std::size_t i = 0; i < appliedPuppets.size(); ++i) {
            auto* lp = appliedPuppets[i];
            if (lp->firstApplyLogged) continue;
            lp->firstApplyLogged = true;
            const auto& pose = poses[i];
            std::ostringstream msg;
            msg.imbue(std::locale::classic());
            msg << std::fixed << std::setprecision(2)
                << "ReplayEditor director puppet first_apply puppet_id=" << lp->puppetId
                << " actor_id=" << lp->actorId
                << " kind=" << kind_label(lp->kind)
                << " model=0x" << std::hex << lp->modelHash << std::dec
                << " pos=" << pose.transform.pos[0] << ',' << pose.transform.pos[1] << ',' << pose.transform.pos[2]
                << " heading=" << appliedActors[i]->headingDegrees
                << " bones=" << pose.bone_count;
            logger_(msg.str());
        }
    }

    poll_snaps();

    bool anyPending = false;
    for (const auto& kv : puppets_) {
        if (kv.second.state == PuppetState::queued || kv.second.state == PuppetState::pending) {
            anyPending = true;
            break;
        }
    }
    return anyPending ? StepResult::pending : StepResult::ready;
}

bool DirectorRuntime::start_model_validation(std::uint64_t sessionEpoch,
                                             std::uint32_t kind,
                                             std::uint64_t modelHash,
                                             const std::array<float, 3>& probePos,
                                             std::string& error) {
    if (!known_actor_kind(kind)) {
        error = "Model validation supports people, vehicles and props only.";
        return false;
    }
    if (kind == XIAOHU_ACTOR_PROP && !supports_props()) {
        error = "This version of the game layer cannot place props. Update it to use them.";
        return false;
    }
    if (modelHash == 0) {
        error = "Model hash must be nonzero.";
        return false;
    }
    if (!sessionEpoch) {
        error = "Model validation requires a verified local session.";
        return false;
    }
    if (!supports_staging()) {
        error = "Host lacks v4 scene puppet playback capability for model validation.";
        return false;
    }
    if (probe_) {
        error = "Another model validation is already in progress.";
        return false;
    }

    // Prefer synchronous read-only CModelInfo validation when host advertises XIAOHU_SCENE_DIRECTOR_QUERIES.
    if (supports_query_model_valid()) {
        const std::int32_t qv = query_model_valid(kind, modelHash);
        if (qv == 1) {
            record_model_validation(kind, modelHash, ValidationState::valid,
                                    "host confirmed model (query)");
            return true;
        }
        if (qv == 0) {
            record_model_validation(kind, modelHash, ValidationState::invalid,
                                    "host rejected model (query)");
            return true;
        }
        // qv == -1: world not ready; fall back to probe path (which reports world not ready cleanly).
    }

    std::uint64_t targetLease = leaseId_;
    bool ownsLease = false;
    if (!targetLease) {
        std::uint64_t tempLease = 0;
        const std::int32_t rc = api_->scene_enter(sessionEpoch, XIAOHU_THEATRE_SAVE_GATE, &tempLease);
        if (rc != XIAOHU_SCENE_ENTER_OK || !tempLease) {
            error = (rc == XIAOHU_SCENE_ENTER_NOT_READY)
                ? "World is still loading; retry model validation shortly."
                : "Host refused temporary validation lease.";
            return false;
        }
        targetLease = tempLease;
        ownsLease = true;
    }

    XiaohuPuppetDesc desc{};
    desc.size = sizeof(XiaohuPuppetDesc);
    desc.kind = kind;
    desc.model_hash = modelHash;
    desc.initial.axes[0][0] = 1.0f;
    desc.initial.axes[1][1] = 1.0f;
    desc.initial.axes[2][2] = 1.0f;
    const auto safePos = valid_world_position(probePos) ? probePos : std::array<float, 3>{0.0f, 0.0f, 10.0f};
    desc.initial.pos[0] = safePos[0];
    desc.initial.pos[1] = safePos[1];
    desc.initial.pos[2] = safePos[2];

    std::uint64_t pid = 0;
    const std::int32_t ok = api_->puppet_create(targetLease, &desc, &pid);
    if (!ok || !pid) {
        if (ownsLease && api_->scene_exit) api_->scene_exit(targetLease);
        record_model_validation(kind, modelHash, ValidationState::invalid, "host refused puppet_create");
        return true; // Validation completed synchronously with invalid result.
    }

    probe_ = ModelProbe{kind, modelHash, targetLease, ownsLease, pid, 0};
    poll_validation(sessionEpoch);
    return true;
}

void DirectorRuntime::finish_probe(ValidationState state, const std::string& detail) {
    if (!probe_) return;
    const auto p = *probe_;
    probe_.reset();
    if (api_) {
        if (p.puppetId && api_->puppet_destroy) api_->puppet_destroy(p.leaseId, p.puppetId);
        if (p.ownsLease && p.leaseId && api_->scene_exit) api_->scene_exit(p.leaseId);
    }
    record_model_validation(p.kind, p.modelHash, state, detail);
}

void DirectorRuntime::cancel_probe() noexcept {
    if (!probe_) return;
    const auto p = *probe_;
    probe_.reset();
    if (api_) {
        if (p.puppetId && api_->puppet_destroy) api_->puppet_destroy(p.leaseId, p.puppetId);
        if (p.ownsLease && p.leaseId && api_->scene_exit) api_->scene_exit(p.leaseId);
    }
}

void DirectorRuntime::poll_validation(std::uint64_t currentEpoch) {
    if (!probe_) return;
    if (!api_ || !api_->puppet_status || !currentEpoch) {
        cancel_probe();
        return;
    }
    const std::int32_t st = api_->puppet_status(probe_->leaseId, probe_->puppetId);
    ++probe_->polls;
    if (st == 1) {
        finish_probe(ValidationState::valid, "host confirmed model");
    } else if (st < 0) {
        finish_probe(ValidationState::invalid, "host rejected model");
    } else if (probe_->polls >= 300) {
        finish_probe(ValidationState::invalid, "model load timed out");
    }
}

bool DirectorRuntime::teardown() noexcept {
    if (probe_ && !probe_->ownsLease) {
        cancel_probe();
    }
    if (!leaseId_) return false;
    const std::uint64_t closing = leaseId_;
    if (api_) {
        // Best-effort restore of pre-rehearsal calendar before exiting lease.
        if (api_->scene_apply_frame) {
            std::array<std::int32_t, 8> restoreCal{};
            const std::int32_t* calPtr = nullptr;
            if (timeWasOverridden_ && preRehearsalClock_) {
                const auto& c = *preRehearsalClock_;
                restoreCal = {c.weekday, c.day, c.month_zero_based, c.year,
                              c.hour, c.minute, c.second, c.millisecond};
                calPtr = restoreCal.data();
            }
            api_->scene_apply_frame(closing, ++sampleSerial_, nullptr, 0, calPtr, 0, 0, 0.0f);
        }
        if (api_->puppet_destroy) {
            for (auto& kv : puppets_) {
                if (kv.second.puppetId) {
                    api_->puppet_destroy(closing, kv.second.puppetId);
                    kv.second.puppetId = 0;
                }
            }
        }
    }
    for (const auto& kv : snaps_) snapEvents_.push_back({kv.first, std::nullopt});
    snaps_.clear();
    puppets_.clear();
    actorOrder_.clear();
    leaseId_ = 0;
    sessionEpoch_ = 0;
    timeWasOverridden_ = false;
    preRehearsalClock_.reset();
    weatherWasOverridden_ = false;
    preRehearsalWeather_.reset();
    if (api_ && api_->scene_exit) {
        api_->scene_exit(closing);
    }
    if (logger_) {
        std::ostringstream msg;
        msg.imbue(std::locale::classic());
        msg << "ReplayEditor director teardown lease=" << closing;
        logger_(msg.str());
    }
    return true;
}

StagingSummary DirectorRuntime::summary() const {
    StagingSummary s{};
    s.leaseId = leaseId_;
    s.sampleSerial = sampleSerial_;
    for (std::uint64_t id : actorOrder_) {
        auto it = puppets_.find(id);
        if (it == puppets_.end()) continue;
        const auto& lp = it->second;
        ++s.total;
        std::int32_t st = lp.lastStatus;
        if (lp.state == PuppetState::ready) { ++s.ready; st = 1; }
        else if (lp.state == PuppetState::pending) { ++s.pending; st = 0; }
        else if (lp.state == PuppetState::queued) { ++s.queued; ++s.pending; st = 0; }
        else { ++s.failed; st = -1; }
        s.actors.push_back({lp.actorId, lp.puppetId, lp.modelHash, lp.kind,
                            st, lp.failureReason, lp.failureDetail,
                            lp.anim.state, lp.anim.refusal, lp.anim.phase, lp.anim.length_s,
                            lp.animRevision});
    }
    return s;
}

} // namespace replay::director
