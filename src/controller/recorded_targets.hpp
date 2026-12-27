// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/bone_targets.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/clip_format.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

namespace replay::controller {
namespace markers=replay_editor::markers;
namespace ui=replay_editor::ui;

inline markers::Transform pose_to_marker_transform(const replay_editor::camera::Pose& p) {
    const auto& b = p.back;
    const float h = std::hypot(b[0], b[1]);
    constexpr float deg = 57.2957795f;
    freecam::Vec3 angles{deg * std::atan2(-b[2], h), 0, 0};
    if (h > .00001f) {
        angles.z = deg * std::atan2(b[0], -b[1]);
        angles.y = deg * std::atan2(-p.right[2], p.up[2]);
    } else {
        angles.z = deg * std::atan2(p.right[1], p.right[0]);
    }
    return {{p.position[0], p.position[1], p.position[2]}, angles};
}

inline std::optional<markers::Transform> entity_to_marker_transform(const tracks::Transform& xf) {
    const auto& axes = xf.axes;
    // Title entity axes are right, forward, up. Camera rows are right, up, back.
    replay_editor::camera::Pose pose{
        axes[0], axes[2], {-axes[1][0], -axes[1][1], -axes[1][2]}, xf.position, 60.f};
    if (!replay_editor::camera::valid(pose)) return {};
    return pose_to_marker_transform(pose);
}

inline std::string format_scene_actor_name(std::uint64_t stable_id, std::uint64_t model_hash,
                                           std::uint32_t kind, std::uint32_t entity_flags) {
    const bool is_player = (kind == 1) && ((entity_flags & 1u) != 0);
    char buf[96];
    if (is_player) {
        if (model_hash)
            std::snprintf(buf, sizeof(buf), "Player (0x%llx)", static_cast<unsigned long long>(model_hash));
        else
            std::snprintf(buf, sizeof(buf), "Player");
    } else {
        const char* kind_label = (kind == 1) ? "Ped" : (kind == 2) ? "Vehicle" : "Prop";
        if (model_hash)
            std::snprintf(buf, sizeof(buf), "%s #%llu (0x%llx)", kind_label,
                          static_cast<unsigned long long>(stable_id),
                          static_cast<unsigned long long>(model_hash));
        else
            std::snprintf(buf, sizeof(buf), "%s #%llu", kind_label,
                          static_cast<unsigned long long>(stable_id));
    }
    return buf;
}

// Evaluates recorded camera and actor transforms directly from a SceneTrack at any clip timestamp.
// Used identically by 3D Replay interactive preview and fixed-step 3D export.
class SceneTrackResolver {
public:
    using TargetCache = std::map<std::pair<ui::Id, ui::Id>, markers::Transform>;

    explicit SceneTrackResolver(const tracks::SceneTrack* track = nullptr,
                                std::optional<replay_editor::camera::Pose> fallback_recorded = {},
                                TargetCache* last_valid = nullptr)
        : track_(track), fallback_recorded_(fallback_recorded), last_valid_(last_valid) {}

    bool sample_frame(double seconds, const tracks::Frame*& out) {
        if (!track_ || track_->empty() || !std::isfinite(seconds)) return false;
        const auto us = static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6)));
        if (cached_us_ != us) {
            cached_ok_ = track_->sample_at(us, cached_frame_);
            cached_us_ = us;
        }
        if (!cached_ok_) return false;
        out = &cached_frame_;
        return true;
    }

    std::optional<markers::Transform> resolve_target(ui::TargetBinding binding, double seconds) {
        if (!binding.entity) return {};
        const std::pair<ui::Id, ui::Id> key{binding.entity, binding.bone};
        const std::pair<ui::Id, ui::Id> rootKey{binding.entity, 0};
        auto remember = [&](const markers::Transform& xf, bool isRootFallback = false) {
            if (!last_valid_) return;
            (*last_valid_)[isRootFallback ? rootKey : key] = xf;
            if (!binding.bone) (*last_valid_)[rootKey] = xf;
        };

        const tracks::Frame* f = nullptr;
        if (sample_frame(seconds, f)) {
            if (auto exact = scene::resolve_frame_target(*f, track_, binding)) {
                remember(*exact);
                return exact;
            }
            if (binding.bone) {
                if (auto root = scene::resolve_frame_target(*f, track_, {binding.entity, 0})) {
                    record_warning(binding, seconds, "bone_missing_fallback_root");
                    remember(*root, true);
                    return root;
                }
            }
        }

        // Target absent at this timestamp: hold last valid transform (never origin).
        if (last_valid_) {
            if (auto it = last_valid_->find(key); it != last_valid_->end()) {
                record_warning(binding, seconds, "target_absent_hold_last");
                return it->second;
            }
            if (binding.bone) {
                if (auto it = last_valid_->find(rootKey); it != last_valid_->end()) {
                    record_warning(binding, seconds, "target_absent_hold_last_root");
                    return it->second;
                }
            }
        }

        // No prior cached transform yet: clamp to the actor's nearest alive timestamp in the track.
        if (track_ && !track_->empty() && std::isfinite(seconds)) {
            const auto us = static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6)));
            const auto actors = track_->list_actors();
            for (const auto& a : actors) {
                if (a.stable_id != binding.entity) continue;
                const auto clampedUs = std::clamp(us, a.first_us, a.last_us);
                tracks::Frame clampedFrame;
                if (track_->sample_at(clampedUs, clampedFrame)) {
                    if (auto exact = scene::resolve_frame_target(clampedFrame, track_, binding)) {
                        record_warning(binding, seconds, "target_absent_clamp_alive");
                        remember(*exact);
                        return exact;
                    }
                    if (binding.bone) {
                        if (auto root = scene::resolve_frame_target(clampedFrame, track_, {binding.entity, 0})) {
                            record_warning(binding, seconds, "target_absent_clamp_alive_root");
                            remember(*root, true);
                            return root;
                        }
                    }
                }
                break;
            }
        }

        record_warning(binding, seconds, "target_not_found");
        return {};
    }

    const tracks::SceneTrack& scene_track() const noexcept { return *track_; }
    const std::string& warning() const noexcept { return warning_; }
    const std::string& warning_key() const noexcept { return warning_key_; }
    bool has_warning() const noexcept { return !warning_.empty(); }

    markers::Scene scene(double seconds) {
        markers::Scene out;
        const tracks::Frame* f = nullptr;
        if (sample_frame(seconds, f) && f->camera && replay_editor::camera::valid(*f->camera)) {
            out.recorded = pose_to_marker_transform(*f->camera);
        } else if (fallback_recorded_ && replay_editor::camera::valid(*fallback_recorded_)) {
            out.recorded = pose_to_marker_transform(*fallback_recorded_);
        }
        out.target = [](void* ctx, ui::TargetBinding b, double t) -> std::optional<markers::Transform> {
            return static_cast<SceneTrackResolver*>(ctx)->resolve_target(b, t);
        };
        if (track_ && !track_->empty()) scene::attach_scene_track<SceneTrackResolver>(out);
        out.context = this;
        return out;
    }

private:
    void record_warning(ui::TargetBinding binding, double seconds, const char* reason) {
        if (!warning_.empty()) return;
        char kbuf[96];
        std::snprintf(kbuf, sizeof(kbuf), "%llu:%llu:%s",
                      static_cast<unsigned long long>(binding.entity),
                      static_cast<unsigned long long>(binding.bone),
                      reason);
        warning_key_ = kbuf;
        char mbuf[192];
        std::snprintf(mbuf, sizeof(mbuf),
                      "target_resolve %s actor=%llu bone=0x%llx t=%.3f",
                      reason,
                      static_cast<unsigned long long>(binding.entity),
                      static_cast<unsigned long long>(binding.bone),
                      std::isfinite(seconds) ? seconds : 0.0);
        warning_ = mbuf;
    }

    const tracks::SceneTrack* track_{};
    std::optional<replay_editor::camera::Pose> fallback_recorded_;
    TargetCache* last_valid_{};
    std::uint64_t cached_us_{UINT64_MAX};
    bool cached_ok_{false};
    tracks::Frame cached_frame_{};
    std::string warning_;
    std::string warning_key_;
};

// Index offsets instead of borrowing payload pointers. Saving edits can move tracks.
class RecordedTargets {
    struct Record { uint64_t us; uint32_t offset, bytes; };
    std::vector<Record> records_;
    // Shared with whoever plays the clip: one copy of the recording, and of what is decoded of it.
    std::shared_ptr<const tracks::SceneTrack> sceneTrack_ = no_track();
    static const std::shared_ptr<const tracks::SceneTrack>& no_track() {
        static const auto none = std::make_shared<const tracks::SceneTrack>();
        return none;
    }
    std::vector<tracks::SceneTrack::ActorSummary> actorSummaries_;
    uint64_t cachedSceneUs_{UINT64_MAX};
    size_t track_{}, cached_=SIZE_MAX;
    std::optional<replay_editor::camera::Pose> camera_;
    std::map<ui::Id,markers::Transform> transforms_;
    std::map<std::pair<ui::Id,ui::Id>,markers::Transform> boneTransforms_;
    std::vector<ui::CameraTarget> names_;

    static markers::Transform transform(const replay_editor::camera::Pose& p) {
        return scene::camera_pose_to_target(p);
    }
    template<class Entries>
    void collect_scene(const Entries& entries, std::uint32_t sceneFlags,
                       std::map<ui::Id, std::vector<ui::NamedTarget>>& bonesByActor) {
        if (!entries) return;
        for (const auto& e : *entries) {
            auto xf = entity_to_marker_transform(e.transform);
            if (!xf) continue;
            const ui::Id id = e.stable_id ? e.stable_id : ui::Id(e.handle);
            if (!id) continue;
            transforms_[id] = *xf;
            if (!e.qts_bones.empty()) {
                auto& boneList = bonesByActor[id];
                boneList.clear();
                scene::populate_entity_bones(id, e.transform, e.bone_layout_id, e.qts_bones,
                                             sceneFlags, sceneTrack_.get(), boneList, boneTransforms_);
            }
        }
    }
public:
    const tracks::SceneTrack& scene_track() const noexcept { return *sceneTrack_; }
    // Null for a clip without a 3D recording.
    std::shared_ptr<const tracks::SceneTrack> shared_scene_track() const {
        return sceneTrack_->empty() ? nullptr : sceneTrack_;
    }
    void index(const format::Clip& clip) {
        *this={};
        // Prefer seekable ETRK v2/v3 SceneTrack for interpolated entity and bone targeting.
        tracks::SceneTrack parsed;
        if (tracks::SceneTrack::parse(clip, parsed) && !parsed.empty()) {
            actorSummaries_ = parsed.list_actors();
            sceneTrack_ = std::make_shared<const tracks::SceneTrack>(std::move(parsed));
            return;
        }
        for (size_t i=0;i<clip.tracks.size();++i) {
            const auto& t=clip.tracks[i];
            if (t.tag!=format::fourcc('S','N','A','P') || t.version!=1) continue;
            track_=i;
            const auto& bytes=t.payload;
            for (size_t pos=0;pos<bytes.size();) {
                if (bytes.size()-pos<12) {records_.clear();break;}
                uint64_t us; uint32_t len;
                std::memcpy(&us,bytes.data()+pos,8); std::memcpy(&len,bytes.data()+pos+8,4);
                pos+=12;
                if (len>bytes.size()-pos || (!records_.empty() && us<records_.back().us)) {records_.clear();break;}
                // Unknown snapshots still mark a sample boundary. Do not
                // carry an actor or camera across a gap in the recorded data.
                bool known=len>=14 && !std::memcmp(bytes.data()+pos,"ETRK",4);
                if (known || records_.empty() || records_.back().bytes)
                    records_.push_back({us,uint32_t(pos),known ? len : 0});
                pos+=len;
            }
            break;
        }
    }
    void sample(const format::Clip& clip,double seconds,ui::Snapshot& snapshot) {
        auto us=uint64_t(std::max<long long>(0, std::llround(seconds*1000000)));
        if (!sceneTrack_->empty()) {
            if (us == cachedSceneUs_ && (!snapshot.sceneActors.empty() == !actorSummaries_.empty())) return;
            cachedSceneUs_ = us;
            camera_.reset(); transforms_.clear(); boneTransforms_.clear(); names_.clear();
            std::map<ui::Id, std::vector<ui::NamedTarget>> bonesByActor;
            tracks::Frame frame;
            if (sceneTrack_->sample_at(us, frame)) {
                camera_ = frame.camera;
                collect_scene(frame.characters, frame.scene_flags, bonesByActor);
                collect_scene(frame.vehicles, frame.scene_flags, bonesByActor);
                collect_scene(frame.props, frame.scene_flags, bonesByActor);
            }
            snapshot.recordedCamera = scene().recorded;
            snapshot.sceneActors.clear();
            snapshot.cameraTargets.clear();
            snapshot.sceneActors.reserve(actorSummaries_.size());
            snapshot.cameraTargets.reserve(actorSummaries_.size());
            for (const auto& a : actorSummaries_) {
                ui::SceneActor actor{};
                actor.id = a.stable_id;
                actor.modelHash = a.model_hash;
                actor.kind = a.kind;
                actor.isPlayer = (a.kind == 1) && ((a.entity_flags & 1u) != 0);
                actor.firstSeconds = a.first_us * 1e-6;
                actor.lastSeconds = a.last_us * 1e-6;
                actor.sampleCount = a.sample_count;
                actor.name = format_scene_actor_name(a.stable_id, a.model_hash, a.kind, a.entity_flags);
                ui::CameraTarget target{{actor.id, actor.name}, {}};
                if (auto bit = bonesByActor.find(actor.id); bit != bonesByActor.end()) {
                    target.bones = std::move(bit->second);
                }
                if (auto it = transforms_.find(actor.id); it != transforms_.end()) {
                    actor.aliveAtPlayhead = true;
                    const auto p = it->second.position;
                    actor.position = std::array<double, 3>{p.x, p.y, p.z};
                    actor.rotation = it->second.rotation;
                    target.position = actor.position;
                    target.rotation = actor.rotation;
                }
                snapshot.sceneActors.push_back(std::move(actor));
                snapshot.cameraTargets.push_back(std::move(target));
            }
            return;
        }
        snapshot.sceneActors.clear();
        auto next=std::upper_bound(records_.begin(),records_.end(),us,
            [](uint64_t t,const Record& r){return t<r.us;});
        size_t current=next==records_.begin() ? SIZE_MAX : size_t(next-records_.begin()-1);
        if (current==cached_) return;
        cached_=current;
        camera_.reset(); transforms_.clear(); boneTransforms_.clear(); names_.clear();
        if (current!=SIZE_MAX) {
            const auto& r=records_[current];
            tracks::Frame frame;
            if (r.bytes && tracks::decode(clip.tracks[track_].payload.data()+r.offset,r.bytes,frame)) {
                camera_=frame.camera;
                scene::populate_camera_targets(frame, nullptr, names_, transforms_, boneTransforms_);
            }
        }
        snapshot.recordedCamera=scene().recorded;
        snapshot.cameraTargets=names_;
    }
    auto camera() const {return camera_;}
    double step(double seconds,bool forward) const {
        if (!sceneTrack_->empty()) return sceneTrack_->step_seconds(seconds, forward);
        if (records_.empty()) return seconds+(forward ? 1. : -1.)/30.;
        auto us=uint64_t(std::llround(seconds*1000000));
        if (forward) {
            auto it=std::upper_bound(records_.begin(),records_.end(),us,[](auto t,const Record& r){return t<r.us;});
            return it==records_.end() ? seconds : it->us*.000001;
        }
        auto it=std::lower_bound(records_.begin(),records_.end(),us,[](const Record& r,auto t){return r.us<t;});
        return it==records_.begin() ? 0. : std::prev(it)->us*.000001;
    }
    std::optional<markers::Transform> target(ui::TargetBinding binding, double seconds) const {
        if (!binding.entity) return {};
        if (!sceneTrack_->empty()) {
            const auto us = uint64_t(std::max<long long>(0, std::llround(seconds * 1000000)));
            if (us == cachedSceneUs_) {
                if (!binding.bone) {
                    auto found = transforms_.find(binding.entity);
                    if (found != transforms_.end()) return found->second;
                } else {
                    auto bfound = boneTransforms_.find({binding.entity, binding.bone});
                    if (bfound != boneTransforms_.end()) return bfound->second;
                }
            }
            return scene::resolve_scene_track_target(*sceneTrack_, binding, seconds);
        }
        if (binding.bone) {
            auto bfound = boneTransforms_.find({binding.entity, binding.bone});
            return bfound == boneTransforms_.end() ? std::nullopt : std::optional<markers::Transform>(bfound->second);
        }
        auto found=transforms_.find(binding.entity);
        if (found==transforms_.end()) return {};
        return found->second;
    }
    markers::Scene scene() {
        markers::Scene out;
        if(camera_) out.recorded=transform(*camera_);
        out.target=[](void* ctx,ui::TargetBinding b,double s){
            return static_cast<RecordedTargets*>(ctx)->target(b, s);
        };
        if (!sceneTrack_->empty()) scene::attach_scene_track<RecordedTargets>(out);
        out.context=this;
        return out;
    }
};
}
