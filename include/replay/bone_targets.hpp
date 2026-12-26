// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/bone_space.hpp"
#include "replay/entity_tracks.hpp"
#include "replay_editor/markers.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace replay::scene {

namespace markers = replay_editor::markers;
namespace ui = replay_editor::ui;

inline ui::Id entity_target_id(std::uint64_t generation, unsigned channel, std::uint32_t handle) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (auto v : {generation, std::uint64_t(channel), std::uint64_t(handle)}) {
        for (unsigned i = 0; i < 8; ++i) {
            h ^= static_cast<std::uint8_t>(v >> (8 * i));
            h *= 1099511628211ULL;
        }
    }
    return h;
}

inline markers::Transform camera_pose_to_target(const replay_editor::camera::Pose& p) noexcept {
    const auto& b = p.back;
    const float h = std::hypot(b[0], b[1]);
    constexpr float deg = 57.2957795f;
    freecam::Vec3 angles{deg * std::atan2(-b[2], h), 0.f, 0.f};
    if (h > .00001f) {
        angles.z = deg * std::atan2(b[0], -b[1]);
        angles.y = deg * std::atan2(-p.right[2], p.up[2]);
    } else {
        angles.z = deg * std::atan2(p.right[1], p.right[0]);
    }
    return {{p.position[0], p.position[1], p.position[2]}, angles};
}

inline std::optional<markers::Transform> entity_world_target(const tracks::Transform& xf) noexcept {
    const auto& axes = xf.axes;
    // Title entity axes are right, forward, up. Camera rows are right, up, back.
    replay_editor::camera::Pose pose{
        axes[0], axes[2], {-axes[1][0], -axes[1][1], -axes[1][2]}, xf.position, 60.f};
    if (!replay_editor::camera::valid(pose)) return std::nullopt;
    return camera_pose_to_target(pose);
}

// Compose an object-space (Bank 2) QTS bone with its owner entity's world transform.
// Uses pure orthonormal rotation for camera basis (ignores non-unit/signed scale).
inline std::optional<markers::Transform> bone_world_target(const tracks::Transform& owner_xf,
                                                           const tracks::BoneQts& bone) noexcept {
    for (float v : bone.quat) if (!std::isfinite(v)) return std::nullopt;
    for (float v : bone.trans) if (!std::isfinite(v)) return std::nullopt;

    const auto owner_q = tracks::basis_to_quat(owner_xf.axes);
    const float blen = std::sqrt(bone.quat[0]*bone.quat[0] + bone.quat[1]*bone.quat[1] +
                                 bone.quat[2]*bone.quat[2] + bone.quat[3]*bone.quat[3]);
    std::array<float, 4> bq{0.f, 0.f, 0.f, 1.f};
    if (std::isfinite(blen) && blen >= 1e-7f) {
        const float inv = 1.0f / blen;
        bq = {bone.quat[0] * inv, bone.quat[1] * inv, bone.quat[2] * inv, bone.quat[3] * inv};
    }

    const bone_space::Rotation rq_owner{owner_q[0], owner_q[1], owner_q[2], owner_q[3]};
    const bone_space::Rotation rq_bone{bq[0], bq[1], bq[2], bq[3]};
    const auto rq_world = bone_space::product(rq_owner, rq_bone);
    const std::array<float, 4> world_q{
        static_cast<float>(rq_world.x), static_cast<float>(rq_world.y),
        static_cast<float>(rq_world.z), static_cast<float>(rq_world.w)};

    // Transform object-space bone origin by owner world rows (row-vector convention).
    bone_space::Rows owner_rows{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            owner_rows[r][c] = owner_xf.axes[r][c];
    for (unsigned c = 0; c < 3; ++c) owner_rows[3][c] = owner_xf.position[c];

    const auto wp = bone_space::transform_point(owner_rows, {bone.trans[0], bone.trans[1], bone.trans[2]});
    tracks::Transform world_xf{};
    world_xf.axes = tracks::quat_to_basis(world_q);
    world_xf.position = {static_cast<float>(wp[0]), static_cast<float>(wp[1]), static_cast<float>(wp[2])};
    return entity_world_target(world_xf);
}

inline std::optional<std::size_t> resolve_bone_index(std::uint64_t bone_id,
                                                     const tracks::BoneLayout& layout,
                                                     std::size_t mapped_count) noexcept {
    std::uint16_t idx = tracks::bone_index_invalid;
    if (bone_id == tracks::bone_id_pelvis) idx = layout.pelvis_index;
    else if (bone_id == tracks::bone_id_spine) idx = layout.spine_index;
    else if (bone_id == tracks::bone_id_head) idx = layout.head_index;
    else if (bone_id == tracks::bone_id_hand_l) idx = layout.hand_l_index;
    else if (bone_id == tracks::bone_id_hand_r) idx = layout.hand_r_index;
    else if (bone_id >= tracks::bone_id_index_base) {
        const auto raw = bone_id - tracks::bone_id_index_base;
        if (raw < mapped_count) return static_cast<std::size_t>(raw);
        return std::nullopt;
    } else {
        return std::nullopt;
    }
    if (idx == tracks::bone_index_invalid || idx >= mapped_count) return std::nullopt;
    return static_cast<std::size_t>(idx);
}

inline tracks::BoneLayout resolve_entity_bone_layout(std::uint64_t layout_id,
                                                     const std::vector<tracks::BoneQts>& qts_bones,
                                                     std::uint32_t scene_flags,
                                                     const tracks::SceneTrack* track) noexcept {
    if (track && layout_id) {
        if (auto found = track->find_bone_layout(layout_id)) return *found;
    }
    return tracks::infer_bone_layout(layout_id, qts_bones, scene_flags);
}

inline void populate_entity_bones(
    ui::Id entity_id,
    const tracks::Transform& owner_xf,
    std::uint64_t bone_layout_id,
    const std::vector<tracks::BoneQts>& qts_bones,
    std::uint32_t scene_flags,
    const tracks::SceneTrack* track,
    std::vector<ui::NamedTarget>& out_bones,
    std::map<std::pair<ui::Id, ui::Id>, markers::Transform>& out_bone_transforms) {
    if (qts_bones.empty()) return;
    std::size_t off = 0, mapped = 0;
    tracks::accum_bones_span(qts_bones, scene_flags, off, mapped);
    const auto layout = resolve_entity_bone_layout(bone_layout_id, qts_bones, scene_flags, track);
    struct NamedSlot { std::uint64_t bone_id; const char* name; };
    constexpr NamedSlot slots[] = {
        {tracks::bone_id_head,   "Head"},
        {tracks::bone_id_spine,  "Spine"},
        {tracks::bone_id_hand_r, "Right Hand"},
        {tracks::bone_id_hand_l, "Left Hand"},
        {tracks::bone_id_pelvis, "Pelvis"}
    };
    for (const auto& slot : slots) {
        auto bidx = resolve_bone_index(slot.bone_id, layout, mapped);
        if (!bidx) continue;
        auto btf = bone_world_target(owner_xf, qts_bones[off + *bidx]);
        if (!btf) continue;
        out_bone_transforms.emplace(std::make_pair(entity_id, slot.bone_id), *btf);
        out_bones.push_back({slot.bone_id, slot.name});
    }
}

inline void populate_camera_targets(
    const tracks::Frame& frame,
    const tracks::SceneTrack* track,
    std::vector<ui::CameraTarget>& out_targets,
    std::map<ui::Id, markers::Transform>& out_entity_transforms,
    std::map<std::pair<ui::Id, ui::Id>, markers::Transform>& out_bone_transforms) {
    out_targets.clear();
    out_entity_transforms.clear();
    out_bone_transforms.clear();

    auto add_list = [&](const auto& entries, unsigned channel, const char* kind_name) {
        if (!entries) return;
        for (const auto& e : *entries) {
            auto root_tf = entity_world_target(e.transform);
            if (!root_tf) continue;
            const auto id = e.stable_id ? ui::Id(e.stable_id)
                                        : entity_target_id(frame.generation, channel, e.handle);
            if (!id || !out_entity_transforms.emplace(id, *root_tf).second) continue;

            std::string label = std::string(kind_name) + " " + std::to_string(e.handle);
            if (channel == 1 && (e.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER))
                label = "Player (" + label + ")";

            ui::CameraTarget target{};
            target.entity = {id, std::move(label)};
            target.position = std::array<double, 3>{root_tf->position.x, root_tf->position.y, root_tf->position.z};
            target.rotation = root_tf->rotation;

            populate_entity_bones(id, e.transform, e.bone_layout_id, e.qts_bones,
                                  frame.scene_flags, track, target.bones, out_bone_transforms);
            out_targets.push_back(std::move(target));
        }
    };

    add_list(frame.characters, 1, "Character");
    add_list(frame.vehicles, 2, "Vehicle");
    add_list(frame.props, 3, "Prop");
}

inline std::optional<markers::Transform> resolve_frame_target(
    const tracks::Frame& frame,
    const tracks::SceneTrack* track,
    ui::TargetBinding binding) noexcept {
    if (!binding.entity) return std::nullopt;

    auto try_list = [&](const auto& entries, unsigned channel) -> std::optional<markers::Transform> {
        if (!entries) return std::nullopt;
        for (const auto& e : *entries) {
            const auto legacy_id = entity_target_id(frame.generation, channel, e.handle);
            const bool match = (e.stable_id && e.stable_id == binding.entity) ||
                               (legacy_id == binding.entity) ||
                               (!e.stable_id && ui::Id(e.handle) == binding.entity);
            if (!match) continue;
            if (!binding.bone) return entity_world_target(e.transform);
            if (e.qts_bones.empty()) return std::nullopt;
            std::size_t off = 0, mapped = 0;
            tracks::accum_bones_span(e.qts_bones, frame.scene_flags, off, mapped);
            const auto layout = resolve_entity_bone_layout(
                e.bone_layout_id, e.qts_bones, frame.scene_flags, track);
            auto bidx = resolve_bone_index(binding.bone, layout, mapped);
            if (!bidx) return std::nullopt;
            return bone_world_target(e.transform, e.qts_bones[off + *bidx]);
        }
        return std::nullopt;
    };

    if (auto tf = try_list(frame.characters, 1)) return tf;
    if (auto tf = try_list(frame.vehicles, 2)) return tf;
    if (auto tf = try_list(frame.props, 3)) return tf;
    return std::nullopt;
}

inline std::optional<markers::Transform> resolve_scene_track_target(
    const tracks::SceneTrack& track,
    ui::TargetBinding binding,
    double seconds) {
    if (!binding.entity || track.empty() || !std::isfinite(seconds)) return std::nullopt;
    const auto us = static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6)));
    tracks::Frame frame;
    if (!track.sample_at(us, frame)) return std::nullopt;
    return resolve_frame_target(frame, &track, binding);
}

// One actor at any time of the track, without blending the whole scene around it.
inline std::optional<markers::Transform> resolve_scene_path(
    const tracks::SceneTrack& track, ui::TargetBinding binding, double seconds) {
    if (!std::isfinite(seconds)) return std::nullopt;
    tracks::SceneTrack::Around around;
    if (!track.frames_around(static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6))), around))
        return std::nullopt;
    const auto resolve = [&](const tracks::Frame& f) {
        auto found = resolve_frame_target(f, &track, binding);
        if (!found && binding.bone) found = resolve_frame_target(f, &track, {binding.entity, 0});
        return found;
    };
    const auto a = resolve(*around.before);
    if (around.mix <= 0.f || around.before == around.after) return a;
    const auto b = resolve(*around.after);
    if (!a || !b) return around.mix < .5f ? a : b;
    const float t = around.mix;
    const auto mix = [t](float x, float y) { return x + t*(y - x); };
    const auto turn = [t](float x, float y) { return x + t*std::remainder(y - x, 360.f); };
    const auto &p = *a, &q = *b;
    if (std::hypot(q.position.x-p.position.x, q.position.y-p.position.y, q.position.z-p.position.z) > 25.f)
        return t < .5f ? a : b; // teleported
    return markers::Transform{
        {mix(p.position.x, q.position.x), mix(p.position.y, q.position.y), mix(p.position.z, q.position.z)},
        {turn(p.rotation.x, q.rotation.x), turn(p.rotation.y, q.rotation.y), turn(p.rotation.z, q.rotation.z)}};
}

// People and vehicles that could stand between a camera and its subject, as boxes of the
// usual size. The subject, its passengers and what it sits in do not count.
inline float sweep_scene_actors(const tracks::SceneTrack& track, ui::Id subject, double seconds,
                                const replay_editor::camera::Vec3& from, const replay_editor::camera::Vec3& to,
                                float radius) {
    if (!std::isfinite(seconds)) return 1.f;
    tracks::SceneTrack::Around around;
    if (!track.frames_around(static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6))), around))
        return 1.f;
    const auto& frame = around.mix < .5f ? *around.before : *around.after;
    std::uint64_t carrier = 0;
    if (frame.characters)
        for (const auto& e : *frame.characters) if (e.stable_id == subject) carrier = e.parent_id;
    float open = 1.f;
    const auto test = [&](const auto& e, const replay_editor::camera::Vec3& half) {
        if (e.stable_id == subject || (e.parent_id && (e.parent_id == subject || e.parent_id == carrier)) ||
            (carrier && e.stable_id == carrier)) return;
        // Row vectors: axes are right, forward, up. Slab test in the actor's own frame.
        float enter = 0.f, leave = 1.f;
        bool startsInside = true;
        for (int axis = 0; axis < 3; ++axis) {
            float start = 0, along = 0;
            for (int i = 0; i < 3; ++i) {
                start += (from[i] - e.transform.position[i])*e.transform.axes[axis][i];
                along += (to[i] - from[i])*e.transform.axes[axis][i];
            }
            const float reach = half[axis] + radius;
            startsInside = startsInside && std::abs(start) < reach;
            if (std::abs(along) < 1e-6f) {
                if (std::abs(start) >= reach) return;
                continue;
            }
            const float a = (-reach - start)/along, b = (reach - start)/along;
            enter = std::max(enter, std::min(a, b));
            leave = std::min(leave, std::max(a, b));
            if (enter >= leave) return;
        }
        // Leaning on it: only matters if the camera would end up inside as well.
        if (startsInside && leave < 1.f) return;
        open = std::min(open, enter);
    };
    if (frame.characters)
        for (const auto& e : *frame.characters) if (!e.parent_id) test(e, {.35f, .35f, .95f});
    if (frame.vehicles)
        for (const auto& e : *frame.vehicles) test(e, {1.05f, 2.5f, .9f});
    return open;
}

inline std::optional<float> scene_actor_feet(const tracks::SceneTrack& track, ui::Id subject, double seconds) {
    if (!std::isfinite(seconds)) return std::nullopt;
    tracks::SceneTrack::Around around;
    if (!track.frames_around(static_cast<std::uint64_t>(std::max<long long>(0, std::llround(seconds * 1e6))), around))
        return std::nullopt;
    const auto& frame = *around.before;
    if (frame.characters) for (const auto& e : *frame.characters) if (e.stable_id == subject) return 1.f;
    if (frame.vehicles) for (const auto& e : *frame.vehicles) if (e.stable_id == subject) return .6f;
    return std::nullopt;
}

// Fill in everything a film move can use from a recorded scene. `Context::scene_track()` gives the track.
template<class Context>
inline void attach_scene_track(markers::Scene& scene) {
    scene.path = [](void* ctx, ui::TargetBinding b, double t) {
        return resolve_scene_path(static_cast<Context*>(ctx)->scene_track(), b, t);
    };
    scene.sweep = [](void* ctx, ui::Id subject, double t, const replay_editor::camera::Vec3& from,
                     const replay_editor::camera::Vec3& to, float radius) {
        return sweep_scene_actors(static_cast<Context*>(ctx)->scene_track(), subject, t, from, to, radius);
    };
    scene.feet = [](void* ctx, ui::Id subject, double t) {
        return scene_actor_feet(static_cast<Context*>(ctx)->scene_track(), subject, t);
    };
}

// Adapter exposing a SceneTrack as a replay_editor::markers::Scene resolving both roots and bones.
struct SceneTrackMarkerContext {
    const tracks::SceneTrack* track{};
    std::optional<markers::Transform> recorded;

    markers::Scene scene() {
        markers::Scene s{};
        s.recorded = recorded;
        s.context = this;
        s.target = [](void* ctx, ui::TargetBinding b, double seconds) -> std::optional<markers::Transform> {
            auto* self = static_cast<const SceneTrackMarkerContext*>(ctx);
            if (!self || !self->track) return std::nullopt;
            return resolve_scene_track_target(*self->track, b, seconds);
        };
        return s;
    }
};

} // namespace replay::scene
