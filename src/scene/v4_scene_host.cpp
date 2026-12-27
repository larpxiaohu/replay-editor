// SPDX-License-Identifier: GPL-3.0-only
#include "replay/v4_scene_host.hpp"
#include "replay/props.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>

namespace replay::scene {

// Verify exact Win64 ABI v4 struct sizes and offsets against the layer's scene ABI v4 header.
static_assert(sizeof(XiaohuTransform) == 48, "XiaohuTransform ABI size mismatch");
static_assert(sizeof(XiaohuBoneQts) == 48, "XiaohuBoneQts ABI size mismatch");
static_assert(sizeof(XiaohuEntityAppearance) == 48, "XiaohuEntityAppearance ABI size mismatch");
static_assert(offsetof(XiaohuEntityAppearance, door_open_ratios) == 16, "XiaohuEntityAppearance::door_open_ratios offset");
static_assert(offsetof(XiaohuEntityAppearance, tyre_burst_flags) == 40, "XiaohuEntityAppearance::tyre_burst_flags offset");
static_assert(offsetof(XiaohuEntityAppearance, ped_outfit_id) == 44, "XiaohuEntityAppearance::ped_outfit_id offset");
static_assert(sizeof(XiaohuVehiclePaintExt) == 160, "XiaohuVehiclePaintExt ABI size mismatch");
static_assert(offsetof(XiaohuVehiclePaintExt, tint_scalar) == 28, "XiaohuVehiclePaintExt::tint_scalar offset");
static_assert(offsetof(XiaohuVehiclePaintExt, mod_hashes) == 64, "XiaohuVehiclePaintExt::mod_hashes offset");
static_assert(sizeof(XiaohuVehicleWheelState) == 72, "XiaohuVehicleWheelState ABI size mismatch");
static_assert(offsetof(XiaohuVehicleWheelState, steer_rad) == 4, "XiaohuVehicleWheelState::steer_rad offset");
static_assert(offsetof(XiaohuVehicleWheelState, spin_rad) == 36, "XiaohuVehicleWheelState::spin_rad offset");
static_assert(offsetof(XiaohuVehicleWheelState, angular_vel) == 68, "XiaohuVehicleWheelState::angular_vel offset");
static_assert(sizeof(XiaohuEntitySample) == 96, "XiaohuEntitySample ABI size mismatch");
static_assert(offsetof(XiaohuEntitySample, entity_flags) == 44, "XiaohuEntitySample::entity_flags offset");
static_assert(offsetof(XiaohuEntitySample, transform) == 48, "XiaohuEntitySample::transform offset");
static_assert(sizeof(XiaohuSceneSnapshot) == 152, "XiaohuSceneSnapshot ABI size mismatch");
static_assert(offsetof(XiaohuSceneSnapshot, entities) == 80, "XiaohuSceneSnapshot::entities offset");
static_assert(offsetof(XiaohuSceneSnapshot, bones) == 96, "XiaohuSceneSnapshot::bones offset");
static_assert(offsetof(XiaohuSceneSnapshot, entity_bone_layouts) == 104, "XiaohuSceneSnapshot::entity_bone_layouts offset");
static_assert(offsetof(XiaohuSceneSnapshot, appearance_count) == 112, "XiaohuSceneSnapshot::appearance_count offset");
static_assert(offsetof(XiaohuSceneSnapshot, appearances) == 120, "XiaohuSceneSnapshot::appearances offset");
static_assert(offsetof(XiaohuSceneSnapshot, vehicle_paints) == 128, "XiaohuSceneSnapshot::vehicle_paints offset");
static_assert(offsetof(XiaohuSceneSnapshot, vehicle_wheels) == 136, "XiaohuSceneSnapshot::vehicle_wheels offset");
static_assert(offsetof(XiaohuSceneSnapshot, capture_cost_us) == 144, "XiaohuSceneSnapshot::capture_cost_us offset");
static_assert(offsetof(XiaohuSceneSnapshot, prop_count) == 148, "XiaohuSceneSnapshot::prop_count offset");
static_assert(offsetof(XiaohuSceneSnapshot, parked_vehicle_count) == 150, "XiaohuSceneSnapshot::parked_vehicle_count offset");
static_assert(sizeof(XiaohuPuppetDesc) == 72, "XiaohuPuppetDesc ABI size mismatch");
static_assert(offsetof(XiaohuPuppetDesc, desc_flags) == 20, "XiaohuPuppetDesc::desc_flags offset");
static_assert(offsetof(XiaohuPuppetDesc, initial) == 24, "XiaohuPuppetDesc::initial offset");
static_assert(sizeof(XiaohuPuppetPose) == 88, "XiaohuPuppetPose ABI size mismatch");
static_assert(offsetof(XiaohuPuppetPose, parent_puppet_id) == 72, "XiaohuPuppetPose::parent_puppet_id offset");
static_assert(offsetof(XiaohuPuppetPose, seat_or_slot) == 80, "XiaohuPuppetPose::seat_or_slot offset");
static_assert(offsetof(XiaohuPuppetPose, pose_flags) == 84, "XiaohuPuppetPose::pose_flags offset");
static_assert(sizeof(XiaohuModApiV4) == 312, "XiaohuModApiV4 ABI size mismatch");
static_assert(offsetof(XiaohuModApiV4, scene_capabilities) == 144, "XiaohuModApiV4::scene_capabilities offset");
static_assert(offsetof(XiaohuModApiV4, puppet_set_appearance) == 208, "XiaohuModApiV4::puppet_set_appearance offset");
static_assert(offsetof(XiaohuModApiV4, puppet_set_vehicle_paint) == 216, "XiaohuModApiV4::puppet_set_vehicle_paint offset");
static_assert(offsetof(XiaohuModApiV4, query_model_valid) == 224, "XiaohuModApiV4::query_model_valid offset");
static_assert(offsetof(XiaohuModApiV4, list_weather_hashes) == 232, "XiaohuModApiV4::list_weather_hashes offset");
static_assert(offsetof(XiaohuModApiV4, puppet_play_anim) == 240, "XiaohuModApiV4::puppet_play_anim offset");
static_assert(offsetof(XiaohuModApiV4, puppet_snap_to_ground) == 248, "XiaohuModApiV4::puppet_snap_to_ground offset");
static_assert(offsetof(XiaohuModApiV4, puppet_play_clip) == 264, "XiaohuModApiV4::puppet_play_clip offset");
static_assert(offsetof(XiaohuModApiV4, anim_dict_exists) == 288, "XiaohuModApiV4::anim_dict_exists offset");
static_assert(offsetof(XiaohuModApiV4, anim_list_clips) == 304, "XiaohuModApiV4::anim_list_clips offset");

namespace {
constexpr float next_depth = 40.f; // metres below their place, until the clip they belong to begins
bool finite_transform(const XiaohuTransform& t) noexcept {
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            if (!std::isfinite(t.axes[r][c])) return false;
    for (unsigned i = 0; i < 3; ++i)
        if (!std::isfinite(t.pos[i])) return false;
    return true;
}

bool finite_bone(const XiaohuBoneQts& b) noexcept {
    for (float v : b.quat) if (!std::isfinite(v)) return false;
    for (float v : b.trans) if (!std::isfinite(v)) return false;
    for (float v : b.scale) if (!std::isfinite(v)) return false;
    return true;
}

bool finite_tracks_transform(const tracks::Transform& t) noexcept {
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            if (!std::isfinite(t.axes[r][c])) return false;
    for (float v : t.position)
        if (!std::isfinite(v)) return false;
    return true;
}

bool creatable_tracks_transform(const tracks::Transform& t) noexcept {
    if (!finite_tracks_transform(t)) return false;
    for (float v : t.position) {
        if (std::fabs(v) >= 16384.0f) return false;
    }
    for (unsigned r = 0; r < 3; ++r) {
        const float len2 = t.axes[r][0] * t.axes[r][0] +
                           t.axes[r][1] * t.axes[r][1] +
                           t.axes[r][2] * t.axes[r][2];
        if (!std::isfinite(len2) || len2 <= 0.01f || len2 >= 100.0f) return false; // the host's own limits
    }
    return true;
}

// Clips come from other players. The host writes these words into the game.
bool plausible_clock(const world::Clock& c) noexcept {
    return c.weekday >= 0 && c.weekday <= 7 && c.year >= 1901 && c.year < 2600 &&
           c.month_zero_based >= 0 && c.month_zero_based < 12 && c.day >= 1 && c.day <= 31 &&
           c.hour >= 0 && c.hour < 24 && c.minute >= 0 && c.minute < 60 &&
           c.second >= 0 && c.second < 60 && c.millisecond >= 0 && c.millisecond < 1000;
}

const char* actor_kind_label(std::uint32_t kind) noexcept {
    switch (kind) {
    case XIAOHU_ACTOR_PED: return "ped";
    case XIAOHU_ACTOR_VEHICLE: return "vehicle";
    case XIAOHU_ACTOR_PROP: return "prop";
    default: return "actor";
    }
}

bool finite_pos(const std::array<float, 3>& p) noexcept {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

double dist2_pos(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    const double dx = double(a[0]) - double(b[0]);
    const double dy = double(a[1]) - double(b[1]);
    const double dz = double(a[2]) - double(b[2]);
    return dx * dx + dy * dy + dz * dz;
}

tracks::Transform to_tracks_transform(const XiaohuTransform& t) noexcept {
    tracks::Transform out{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            out.axes[r][c] = t.axes[r][c];
    for (unsigned i = 0; i < 3; ++i)
        out.position[i] = t.pos[i];
    return out;
}

XiaohuTransform to_host_transform(const tracks::Transform& t) noexcept {
    XiaohuTransform out{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            out.axes[r][c] = t.axes[r][c];
    for (unsigned i = 0; i < 3; ++i)
        out.pos[i] = t.position[i];
    return out;
}

std::optional<tracks::EntityAppearance> to_tracks_appearance(const XiaohuEntityAppearance& src) noexcept {
    if (!src.appear_flags) return std::nullopt;
    tracks::EntityAppearance out{};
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

std::optional<tracks::VehiclePaintExt> to_tracks_paint_ext(const XiaohuVehiclePaintExt& src) noexcept {
    if (!src.paint_flags) return std::nullopt;
    tracks::VehiclePaintExt out{};
    out.paint_flags = src.paint_flags;
    out.color_combo_idx = src.color_combo_idx;
    out.paint_byte0 = src.paint_byte0;
    out.paint_byte2 = src.paint_byte2;
    out.livery_index = src.livery_index;
    out.entity_seed = src.entity_seed;
    out.mod_count = static_cast<std::uint8_t>(std::min<std::uint32_t>(src.mod_count, XIAOHU_VEHICLE_PAINT_MAX_MODS));
    out.color_combo_count = src.color_combo_count;
    out.variation_seed = src.variation_seed;
    out.palette_row_idx = src.palette_row_idx;
    out.kit_hash = src.kit_hash;
    out.preset_hash = src.preset_hash;
    out.tint_scalar = std::isfinite(src.tint_scalar) ? src.tint_scalar : 0.0f;
    for (unsigned k = 0; k < 3; ++k) {
        out.tint_vec_a[k] = std::isfinite(src.tint_vec_a[k]) ? src.tint_vec_a[k] : 0.0f;
        out.tint_vec_b[k] = std::isfinite(src.tint_vec_b[k]) ? src.tint_vec_b[k] : 0.0f;
    }
    out.livery_blend = std::isfinite(src.livery_blend) ? src.livery_blend : 0.0f;
    for (std::uint8_t m = 0; m < out.mod_count; ++m) {
        out.mod_hashes[m] = src.mod_hashes[m];
    }
    return out;
}

XiaohuVehiclePaintExt to_host_paint_ext(const tracks::VehiclePaintExt& src) noexcept {
    XiaohuVehiclePaintExt out{};
    out.paint_flags = src.paint_flags;
    out.color_combo_idx = src.color_combo_idx;
    out.paint_byte0 = src.paint_byte0;
    out.paint_byte2 = src.paint_byte2;
    out.livery_index = src.livery_index;
    out.entity_seed = src.entity_seed;
    out.mod_count = static_cast<std::uint8_t>(std::min<std::uint32_t>(src.mod_count, XIAOHU_VEHICLE_PAINT_MAX_MODS));
    out.color_combo_count = src.color_combo_count;
    out.variation_seed = src.variation_seed;
    out.palette_row_idx = src.palette_row_idx;
    out.kit_hash = src.kit_hash;
    out.preset_hash = src.preset_hash;
    out.tint_scalar = std::isfinite(src.tint_scalar) ? src.tint_scalar : 0.0f;
    for (unsigned k = 0; k < 3; ++k) {
        out.tint_vec_a[k] = std::isfinite(src.tint_vec_a[k]) ? src.tint_vec_a[k] : 0.0f;
        out.tint_vec_b[k] = std::isfinite(src.tint_vec_b[k]) ? src.tint_vec_b[k] : 0.0f;
    }
    out.livery_blend = std::isfinite(src.livery_blend) ? src.livery_blend : 0.0f;
    out.reserved = 0;
    for (std::uint8_t m = 0; m < out.mod_count; ++m) {
        out.mod_hashes[m] = src.mod_hashes[m];
    }
    return out;
}

std::optional<tracks::VehicleWheelState> to_tracks_wheel_state(const XiaohuVehicleWheelState& src) noexcept {
    if (!src.wheel_count || !src.wheel_flags) return std::nullopt;
    tracks::VehicleWheelState out{};
    out.wheel_count = static_cast<std::uint8_t>(std::min<std::uint32_t>(src.wheel_count, XIAOHU_VEHICLE_WHEEL_MAX));
    out.wheel_flags = src.wheel_flags;
    out.angular_vel = std::isfinite(src.angular_vel) ? src.angular_vel : 0.0f;
    for (std::uint8_t w = 0; w < out.wheel_count; ++w) {
        out.steer_rad[w] = std::isfinite(src.steer_rad[w]) ? src.steer_rad[w] : 0.0f;
        out.spin_rad[w] = std::isfinite(src.spin_rad[w]) ? src.spin_rad[w] : 0.0f;
    }
    return out;
}

// How the wheels of a recorded vehicle were, as XIAOHU_PUPPET_POSE_WHEELS wants it.
struct WheelsTold {
    std::uint64_t bits{};
    std::uint32_t flags{};
};

WheelsTold tell_wheels(const tracks::VehicleWheelState& w) noexcept {
    WheelsTold told{};
    if (!(w.wheel_flags & XIAOHU_WHEEL_HAS_STEER)) return told;
    const std::size_t count = std::min<std::size_t>(w.wheel_count, tracks::VehicleWheelState::max_wheels);
    // The wheel turned farthest is a front wheel. (Some are read back to front: near half a turn.)
    float steer = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
        if (std::fabs(w.steer_rad[i]) < 1.2f && std::fabs(w.steer_rad[i]) > std::fabs(steer)) steer = w.steer_rad[i];
    told.flags = XIAOHU_PUPPET_POSE_WHEELS;
    told.bits = static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(steer * 10000.0f)));
    if (!(w.wheel_flags & XIAOHU_WHEEL_SPIN_IS_RATE)) return told;
    told.flags |= XIAOHU_PUPPET_POSE_WHEEL_RATES;
    constexpr float pi = 3.1415926535897932385f;
    for (std::size_t i = 0; i < std::min<std::size_t>(count, 4); ++i) {
        const float rate = std::clamp((w.spin_rad[i] - pi) / XIAOHU_WHEEL_RATE_SCALE, -204.0f, 204.0f);
        const auto tenths = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(rate * 10.0f)));
        told.bits |= (tenths & 0xFFFu) << (16 + 12 * i);
    }
    return told;
}

std::uint32_t handle_from_stable(std::uint64_t stable_id) noexcept {
    const auto h = static_cast<std::uint32_t>(stable_id ^ (stable_id >> 32));
    return h ? h : 1u;
}

cam::Viewport default_viewport() noexcept {
    return cam::Viewport{
        {{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}},
        {1000.f, 0.1f, 60.f, 16.f / 9.f}
    };
}
} // namespace

// ---------------------------------------------------------------------------
// SceneCaptureBuffer
// ---------------------------------------------------------------------------

void SceneCaptureBuffer::ingest(const XiaohuSceneSnapshot& snapshot) noexcept {
    constexpr std::size_t min_snapshot_size = offsetof(XiaohuSceneSnapshot, entity_bone_layouts);
    if (snapshot.size < min_snapshot_size || !snapshot.session_epoch) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (snapshot.entity_count && !snapshot.entities) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (snapshot.bone_count && !snapshot.bones) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    constexpr std::size_t layouts_snapshot_size = offsetof(XiaohuSceneSnapshot, appearance_count);
    constexpr std::size_t appearance_snapshot_size = offsetof(XiaohuSceneSnapshot, vehicle_paints);
    constexpr std::size_t paint_crowd_snapshot_size = sizeof(XiaohuSceneSnapshot);
    if (!wanted_.load(std::memory_order_relaxed)) {
        received_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const bool has_layouts = snapshot.size >= layouts_snapshot_size &&
                             (snapshot.flags & XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS) != 0 &&
                             snapshot.entity_bone_layouts != nullptr;
    const bool has_appearances = snapshot.size >= appearance_snapshot_size &&
                                 (snapshot.flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) != 0 &&
                                 snapshot.appearances != nullptr &&
                                 snapshot.appearance_count > 0;
    const bool has_paint_ext = snapshot.size >= paint_crowd_snapshot_size &&
                               (snapshot.flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT) != 0 &&
                               snapshot.vehicle_paints != nullptr;
    const bool has_wheels = snapshot.size >= paint_crowd_snapshot_size &&
                            (snapshot.flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS) != 0 &&
                            snapshot.vehicle_wheels != nullptr;
    try {
        auto raw = take_buffer();
        const std::size_t count = std::min<std::size_t>(snapshot.entity_count, max_entities);
        raw->head_ = {};
        std::memcpy(&raw->head_, &snapshot, std::min<std::size_t>(snapshot.size, sizeof(snapshot)));
        raw->head_.entity_count = static_cast<std::uint32_t>(count);
        const auto fill = [](auto& dst, const auto* src, std::size_t n) {
            if (src && n) dst.assign(src, src + n);
            else dst.clear();
        };
        // Joints are kept only as far as the actors kept refer to them.
        std::size_t joints = 0;
        raw->player_ = false;
        raw->staged_ = staged_.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = snapshot.entities[i];
            raw->player_ = raw->player_ || (e.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0;
            if (e.bone_count) joints = std::max(joints, std::size_t(e.bone_offset) + e.bone_count);
        }
        joints = std::min<std::size_t>({joints, snapshot.bone_count, max_bones_per_sample});
        fill(raw->entities_, snapshot.entities, count);
        fill(raw->bones_, snapshot.bones, joints);
        fill(raw->layouts_, has_layouts ? snapshot.entity_bone_layouts : nullptr, count);
        fill(raw->appearances_, has_appearances ? snapshot.appearances : nullptr,
             std::min<std::size_t>(count, has_appearances ? snapshot.appearance_count : 0));
        fill(raw->paints_, has_paint_ext ? snapshot.vehicle_paints : nullptr, count);
        fill(raw->wheels_, has_wheels ? snapshot.vehicle_wheels : nullptr, count);
        raw->epoch = snapshot.session_epoch;
        raw->tick = snapshot.tick_id;
        raw->time_us = snapshot.timestamp_ns / 1000;
        std::shared_ptr<const RawScene> old; // released outside the lock
        {
            std::lock_guard lock(mutex_);
            raw->camera_ = camera_hint_ && camera_hint_epoch_ == snapshot.session_epoch ? camera_hint_ : std::nullopt;
            old = std::move(latest_);
            latest_ = std::move(raw);
        }
        received_.fetch_add(1, std::memory_order_relaxed);
    } catch (...) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
    }
}

void SceneCaptureBuffer::set_wanted(bool wanted) noexcept {
    if (wanted_.load(std::memory_order_relaxed) == wanted) return;
    if (wanted) { // What lies here is from before the break.
        std::lock_guard lock(mutex_);
        latest_.reset();
    }
    wanted_.store(wanted, std::memory_order_relaxed);
}

std::shared_ptr<RawScene> SceneCaptureBuffer::take_buffer() {
    for (auto& held : pool_)
        if (held.use_count() == 1) {
            std::atomic_thread_fence(std::memory_order_acquire);
            return held;
        }
    auto made = std::make_shared<RawScene>();
    if (pool_.size() < pool_limit) pool_.push_back(made);
    return made;
}

void RawScene::actors(std::vector<std::uint64_t>& out) const {
    for (const auto& e : entities_)
        if (e.stable_id && e.kind != XIAOHU_ACTOR_PROP && !(e.entity_flags & XIAOHU_ENTITY_IS_PUPPET))
            out.push_back(e.stable_id);
    std::sort(out.begin(), out.end());
}

namespace {
// The host can ask the game for a seat only if the person has a script handle; all
// others come as drivers. Two drivers in one car cannot be played back, so seats are
// worked out from where the people sit: -1 driver, 0 beside, 1 and 2 behind, 3 and up.
void settle_seats(std::vector<tracks::Character>& people, const std::vector<tracks::Vehicle>& cars) {
    std::unordered_map<std::uint64_t, std::vector<tracks::Character*>> riders;
    for (auto& c : people)
        if (c.parent_id && c.seat_or_slot >= -1) riders[c.parent_id].push_back(&c);
    for (auto& entry : riders) {
        const auto id = entry.first;
        auto& in = entry.second;
        if (std::count_if(in.begin(), in.end(), [](auto* c) { return c->seat_or_slot == -1; }) < 2) continue;
        const auto car = std::find_if(cars.begin(), cars.end(), [&](const auto& v) { return v.stable_id == id; });
        if (car == cars.end()) continue;
        struct Place { tracks::Character* who; float side, ahead; };
        std::vector<Place> places;
        std::vector<int> taken;
        for (auto* c : in) {
            if (c->seat_or_slot != -1) { taken.push_back(c->seat_or_slot); continue; }
            float side = 0, ahead = 0;
            for (unsigned k = 0; k < 3; ++k) {
                const float d = c->transform.position[k] - car->transform.position[k];
                side += d * car->transform.axes[0][k];
                ahead += d * car->transform.axes[1][k];
            }
            places.push_back({c, side, ahead});
        }
        const float front = std::max_element(places.begin(), places.end(),
            [](const auto& a, const auto& b) { return a.ahead < b.ahead; })->ahead;
        const auto in_front = [&](const Place& p) { return p.ahead > front - 0.5f; };
        // The driver sits in front on the left; then the others from front to back.
        std::sort(places.begin(), places.end(), [&](const Place& a, const Place& b) {
            if (in_front(a) != in_front(b)) return in_front(a);
            if (!in_front(a) && std::abs(a.ahead - b.ahead) > 0.5f) return a.ahead > b.ahead;
            return a.side < b.side;
        });
        const auto free = [&](int seat) { return std::find(taken.begin(), taken.end(), seat) == taken.end(); };
        for (std::size_t i = 0; i < places.size(); ++i) {
            int seat = !i ? -1 : in_front(places[i]) ? 0 : places[i].side < 0 ? 1 : 2;
            while (!free(seat)) ++seat;
            taken.push_back(seat);
            places[i].who->seat_or_slot = seat;
        }
    }
}
}

bool RawScene::read(tracks::Frame& out, bool joints) const {
    constexpr std::size_t paint_crowd_snapshot_size = sizeof(XiaohuSceneSnapshot);
    constexpr auto max_bones_per_sample = SceneCaptureBuffer::max_bones_per_sample;
    const auto& snapshot = head_;
    const bool has_layouts = !layouts_.empty(), has_appearances = !appearances_.empty(),
               has_paint_ext = !paints_.empty(), has_wheels = !wheels_.empty();
    try {
        tracks::Frame frame{};
        frame.camera = camera_;
        frame.generation = snapshot.session_epoch;
        frame.tick_id = snapshot.tick_id;
        frame.scene_flags = snapshot.flags;
        frame.has_v2_scene = true;
        if (snapshot.size >= paint_crowd_snapshot_size) {
            frame.capture_cost_us = snapshot.capture_cost_us;
            frame.prop_count = snapshot.prop_count;
            frame.parked_vehicle_count = snapshot.parked_vehicle_count;
        }

        if (snapshot.flags & XIAOHU_SNAPSHOT_HAS_CALENDAR) {
            frame.world.clock = world::Clock{
                snapshot.calendar[0], snapshot.calendar[1], snapshot.calendar[2], snapshot.calendar[3],
                snapshot.calendar[4], snapshot.calendar[5], snapshot.calendar[6], snapshot.calendar[7]
            };
        }
        if (snapshot.flags & XIAOHU_SNAPSHOT_HAS_WEATHER) {
            frame.weather_from = snapshot.weather_from;
            frame.weather_to = snapshot.weather_to;
            frame.weather_blend = std::isfinite(snapshot.weather_blend)
                ? std::clamp(snapshot.weather_blend, 0.0f, 1.0f) : 0.0f;
        }

        auto& chars = frame.characters.emplace();
        auto& vehs = frame.vehicles.emplace();
        auto& props = frame.props.emplace();

        const std::size_t count = entities_.size();
        // In a Director take the first actor with the player's model plays the player: only
        // so does the replay dress the double as the player is dressed.
        std::uint64_t lead = 0;
        if (staged_) {
            std::uint64_t model = 0;
            for (const auto& e : entities_)
                if (e.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) model = e.model_hash;
            for (const auto& e : entities_)
                if (!lead && model && e.kind == XIAOHU_ACTOR_PED && e.model_hash == model &&
                    (e.entity_flags & XIAOHU_ENTITY_IS_PUPPET))
                    lead = e.stable_id;
        }
        std::size_t bone_budget = max_bones_per_sample;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = entities_[i];
            const bool puppet = (e.entity_flags & XIAOHU_ENTITY_IS_PUPPET) != 0;
            const bool scenery = staged_ && e.kind == XIAOHU_ACTOR_PROP; // stands in the street anyway
            if (!e.stable_id || (puppet != staged_ && !scenery) || !finite_transform(e.transform))
                continue;

            std::vector<tracks::BoneQts> qts;
            std::uint64_t layout_id = has_layouts ? layouts_[i] : 0;
            if (joints && e.bone_count &&
                std::size_t(e.bone_offset) <= bones_.size() &&
                std::size_t(e.bone_count) <= bones_.size() - e.bone_offset &&
                e.bone_count <= bone_budget) {
                bool bones_ok = true;
                qts.resize(e.bone_count);
                for (std::uint32_t b = 0; b < e.bone_count; ++b) {
                    const auto& src = bones_[e.bone_offset + b];
                    if (!finite_bone(src)) { bones_ok = false; break; }
                    std::copy_n(src.quat, 4, qts[b].quat.begin());
                    std::copy_n(src.trans, 3, qts[b].trans.begin());
                    std::copy_n(src.scale, 3, qts[b].scale.begin());
                }
                if (bones_ok) {
                    bone_budget -= e.bone_count;
                    if (!layout_id) {
                        layout_id = tracks::fallback_bone_layout_id(
                            e.model_hash, e.kind, e.bone_count, snapshot.flags);
                    }
                } else {
                    qts.clear();
                    layout_id = 0;
                }
            } else {
                layout_id = 0;
            }

            std::optional<tracks::EntityAppearance> app;
            if (has_appearances && i < appearances_.size()) {
                app = to_tracks_appearance(appearances_[i]);
            }

            const std::uint32_t handle = handle_from_stable(e.stable_id);
            const auto xf = to_tracks_transform(e.transform);
            if (e.kind == XIAOHU_ACTOR_PED) {
                tracks::Character c;
                c.handle = handle;
                c.stable_id = e.stable_id;
                c.model_hash = e.model_hash;
                c.entity_flags = e.entity_flags;
                if (lead && e.stable_id == lead) c.entity_flags |= XIAOHU_ENTITY_IS_LOCAL_PLAYER;
                if ((e.entity_flags & XIAOHU_ENTITY_HAS_OUTFIT) || e.outfit_or_flags)
                    c.outfit = e.outfit_or_flags;
                c.parent_id = e.parent_id;
                c.seat_or_slot = e.seat_or_slot;
                c.transform = xf;
                c.bone_layout_id = layout_id;
                c.qts_bones = std::move(qts);
                c.appearance = app;
                chars.push_back(std::move(c));
            } else if (e.kind == XIAOHU_ACTOR_VEHICLE) {
                tracks::Vehicle v;
                v.handle = handle;
                v.stable_id = e.stable_id;
                v.model_hash = e.model_hash;
                v.outfit_or_flags = e.outfit_or_flags;
                if (e.entity_flags & XIAOHU_ENTITY_HAS_LIGHTS)
                    v.lights = static_cast<std::uint8_t>(e.outfit_or_flags & 0xffu);
                v.entity_flags = e.entity_flags;
                v.parent_id = e.parent_id;
                v.seat_or_slot = e.seat_or_slot;
                v.transform = xf;
                v.bone_layout_id = layout_id;
                v.qts_bones = std::move(qts);
                v.appearance = app;
                if (has_paint_ext) {
                    v.paint_ext = to_tracks_paint_ext(paints_[i]);
                }
                if (has_wheels) {
                    v.wheel_state = to_tracks_wheel_state(wheels_[i]);
                }
                vehs.push_back(std::move(v));
            } else if (e.kind == XIAOHU_ACTOR_PROP) {
                tracks::Prop p;
                p.handle = handle;
                p.stable_id = e.stable_id;
                p.model_hash = e.model_hash;
                p.outfit_or_flags = e.outfit_or_flags;
                p.entity_flags = e.entity_flags;
                p.parent_id = e.parent_id;
                p.seat_or_slot = e.seat_or_slot;
                p.transform = xf;
                p.bone_layout_id = layout_id;
                p.qts_bones = std::move(qts);
                p.appearance = app;
                props.push_back(std::move(p));
            }
        }

        settle_seats(chars, vehs);
        out = std::move(frame);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

void SceneCaptureBuffer::set_camera_hint(const replay_editor::camera::Pose& pose,
                                         std::uint64_t session_epoch) noexcept {
    if (!session_epoch || !replay_editor::camera::valid(pose)) return;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) return;
    camera_hint_ = pose;
    camera_hint_epoch_ = session_epoch;
}

bool SceneCaptureBuffer::latest(std::uint64_t expected_epoch, tracks::Frame& out,
                                std::uint64_t* timestamp_ns, bool joints) const {
    std::shared_ptr<const RawScene> held;
    {
        std::lock_guard lock(mutex_);
        held = latest_;
    }
    if (!expected_epoch || !held || held->epoch != expected_epoch || !held->read(out, joints)) return false;
    if (timestamp_ns) *timestamp_ns = held->head_.timestamp_ns;
    return true;
}

bool SceneCaptureBuffer::latest_world(std::uint64_t expected_epoch,
                                      std::optional<world::Clock>& clock,
                                      std::uint32_t& weather_from, std::uint32_t& weather_to,
                                      float& weather_blend) const noexcept {
    clock.reset();
    weather_from = weather_to = 0;
    weather_blend = 0.0f;
    std::shared_ptr<const RawScene> held;
    {
        std::lock_guard lock(mutex_);
        held = latest_;
    }
    if (!expected_epoch || !held || held->epoch != expected_epoch) return false;
    const auto& s = held->head_;
    if (s.flags & XIAOHU_SNAPSHOT_HAS_CALENDAR) {
        clock = world::Clock{s.calendar[0], s.calendar[1], s.calendar[2], s.calendar[3],
                             s.calendar[4], s.calendar[5], s.calendar[6], s.calendar[7]};
    }
    if (s.flags & XIAOHU_SNAPSHOT_HAS_WEATHER) {
        weather_from = s.weather_from;
        weather_to = s.weather_to;
        weather_blend = std::isfinite(s.weather_blend) ? std::clamp(s.weather_blend, 0.0f, 1.0f) : 0.0f;
    }
    return true;
}

std::shared_ptr<const SceneSample> SceneCaptureBuffer::latest_sample(std::uint64_t expected_epoch) const noexcept {
    if (!expected_epoch) return {};
    std::lock_guard lock(mutex_);
    if (!latest_ || latest_->epoch != expected_epoch) return {};
    return latest_;
}

bool SceneCaptureBuffer::has_data(std::uint64_t expected_epoch) const noexcept {
    if (!expected_epoch) return false;
    std::lock_guard lock(mutex_);
    return latest_ && latest_->epoch == expected_epoch;
}

void SceneCaptureBuffer::clear() noexcept {
    std::lock_guard lock(mutex_);
    latest_.reset();
    camera_hint_.reset();
    camera_hint_epoch_ = 0;
}

// ---------------------------------------------------------------------------
// PuppetSummary
// ---------------------------------------------------------------------------

bool host_takes_bones(const std::vector<XiaohuBoneQts>& bones) noexcept {
    std::size_t turned = 0;
    for (const auto& b : bones) {
        if (!finite_bone(b)) return false;
        for (float v : b.trans) if (std::fabs(v) >= 1024.0f) return false;
        for (float v : b.scale) if (std::fabs(v) >= 100.0f) return false;
        const float n = b.quat[0] * b.quat[0] + b.quat[1] * b.quat[1] + b.quat[2] * b.quat[2] + b.quat[3] * b.quat[3];
        turned += n >= 0.25f && n <= 4.0f;
    }
    return turned * 2 >= bones.size();
}

const char* puppet_failure_reason_str(PuppetFailureReason reason) noexcept {
    switch (reason) {
    case PuppetFailureReason::none: return "none";
    case PuppetFailureReason::create_refused: return "create_refused";
    case PuppetFailureReason::status_failed: return "status_failed";
    }
    return "unknown";
}

std::string PuppetSummary::format_statuses() const {
    if (entries.empty()) return "none";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i) out << ',';
        out << entries[i].puppet_id << ':' << entries[i].status;
    }
    return out.str();
}

std::string PuppetSummary::format_failures() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    bool any = false;
    for (const auto& e : entries) {
        if (e.status != -1) continue;
        if (any) out << ',';
        any = true;
        out << actor_kind_label(e.kind) << '#' << e.stable_id
            << ":0x" << std::hex << e.model_hash << std::dec
            << ':' << puppet_failure_reason_str(e.failure_reason);
    }
    return any ? out.str() : "none";
}

// ---------------------------------------------------------------------------
// V4CloneBackend
// ---------------------------------------------------------------------------

V4CloneBackend::V4CloneBackend(const XiaohuModApiV4* api) : api_(api) {}

SceneId V4CloneBackend::open() {
    if (!api_ || !lease_id_ || owner_) return 0;
    sealed_ = false;
    return owner_ = ++next_owner_;
}

bool V4CloneBackend::begin(SceneId id, const tracks::Frame& frame, std::uint64_t) {
    if (!api_ || !lease_id_ || id != owner_ || sealed_) return false;
    staged_.clear();
    frame_descs_.clear();
    stable_to_puppet_.clear();
    frame_scene_flags_ = frame.scene_flags;

    if (frame.world.clock && plausible_clock(*frame.world.clock)) {
        const auto& c = *frame.world.clock;
        has_calendar_ = true;
        calendar_ = {c.weekday, c.day, c.month_zero_based, c.year,
                     c.hour, c.minute, c.second, c.millisecond};
    } else {
        has_calendar_ = false;
    }
    weather_from_ = frame.weather_from;
    weather_to_ = frame.weather_to;
    weather_blend_ = std::isfinite(frame.weather_blend)
        ? std::clamp(frame.weather_blend, 0.0f, 1.0f) : 0.0f;

    if (frame.characters) {
        for (const auto& c : *frame.characters) {
            PendingDesc pd{};
            pd.stable_id = c.stable_id ? c.stable_id : std::uint64_t(c.handle);
            pd.desc.size = sizeof(XiaohuPuppetDesc);
            pd.desc.kind = XIAOHU_ACTOR_PED;
            pd.desc.model_hash = c.model_hash;
            pd.desc.outfit_or_flags = c.outfit.value_or(0);
            std::uint32_t dflags = 0;
            if ((c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) || c.model_hash == 0)
                dflags |= XIAOHU_PUPPET_DESC_CLONE_PLAYER;
            if (c.outfit.has_value() && ((c.entity_flags & XIAOHU_ENTITY_HAS_OUTFIT) || *c.outfit != 0))
                dflags |= XIAOHU_PUPPET_DESC_APPLY_OUTFIT;
            pd.desc.desc_flags = dflags;
            pd.desc.initial = to_host_transform(c.transform);
            frame_descs_[ActorKey{ActorKind::character, c.handle}] = pd;
        }
    }
    if (frame.vehicles) {
        for (const auto& v : *frame.vehicles) {
            PendingDesc pd{};
            pd.stable_id = v.stable_id ? v.stable_id : std::uint64_t(v.handle);
            pd.desc.size = sizeof(XiaohuPuppetDesc);
            pd.desc.kind = XIAOHU_ACTOR_VEHICLE;
            pd.desc.model_hash = v.model_hash;
            pd.desc.outfit_or_flags = v.lights ? std::uint32_t(*v.lights) : v.outfit_or_flags;
            pd.desc.desc_flags = 0;
            pd.desc.initial = to_host_transform(v.transform);
            frame_descs_[ActorKey{ActorKind::vehicle, v.handle}] = pd;
        }
    }
    if (frame.props) {
        for (const auto& p : *frame.props) {
            PendingDesc pd{};
            pd.stable_id = p.stable_id ? p.stable_id : std::uint64_t(p.handle);
            pd.desc.size = sizeof(XiaohuPuppetDesc);
            pd.desc.kind = XIAOHU_ACTOR_PROP;
            pd.desc.model_hash = p.model_hash;
            pd.desc.outfit_or_flags = p.outfit_or_flags;
            pd.desc.desc_flags = 0;
            pd.desc.initial = to_host_transform(p.transform);
            frame_descs_[ActorKey{ActorKind::prop, p.handle}] = pd;
        }
    }
    return true;
}

void V4CloneBackend::submit(Ticket ticket, ActorKey key) {
    PuppetRecord rec{};
    rec.key = key;
    auto desc_it = frame_descs_.find(key);
    XiaohuPuppetDesc desc{};
    desc.size = sizeof(XiaohuPuppetDesc);
    if (desc_it != frame_descs_.end()) {
        desc = desc_it->second.desc;
        rec.stable_id = desc_it->second.stable_id;
    } else {
        desc.kind = (key.first == ActorKind::character) ? XIAOHU_ACTOR_PED
                  : (key.first == ActorKind::vehicle) ? XIAOHU_ACTOR_VEHICLE
                  : XIAOHU_ACTOR_PROP;
        rec.stable_id = key.second;
    }
    rec.kind = desc.kind;

    // Register record before host dispatch so teardown always tracks the ticket.
    auto [it, inserted] = tickets_.emplace(std::make_pair(ticket.owner, ticket.serial), rec);
    if (!api_ || !api_->puppet_create || !lease_id_ || sealed_) {
        it->second.last_status = -1;
        return;
    }
    std::uint64_t puppet_id = 0;
    const std::int32_t ok = api_->puppet_create(lease_id_, &desc, &puppet_id);
    if (ok && puppet_id) {
        it->second.puppet_id = puppet_id;
        it->second.last_status = 0;
    } else {
        it->second.puppet_id = 0;
        it->second.last_status = -1;
    }
}

Delivery V4CloneBackend::resolve(Ticket ticket, ActorKey, Slot& slot) {
    auto it = tickets_.find(std::make_pair(ticket.owner, ticket.serial));
    if (it == tickets_.end() || !it->second.puppet_id || !api_ || !api_->puppet_status || !lease_id_)
        return Delivery::invalid;
    const std::int32_t st = api_->puppet_status(lease_id_, it->second.puppet_id);
    it->second.last_status = st;
    if (st == 0) return Delivery::pending;
    if (st == 1) {
        const std::uint64_t pid = it->second.puppet_id;
        slot.index = static_cast<std::uint32_t>(pid & 0xffffffffu);
        slot.generation = static_cast<std::uint32_t>((pid >> 32) ^ 0x1u);
        if (it->second.stable_id)
            stable_to_puppet_[it->second.stable_id] = pid;
        return Delivery::ready;
    }
    return Delivery::invalid;
}

bool V4CloneBackend::write_common(Ticket ticket, const tracks::Transform& xf,
                                  std::uint64_t parent_id, std::int32_t seat_or_slot,
                                  const std::vector<tracks::BoneQts>& qts_bones) {
    if (sealed_ || !lease_id_) return false;
    auto it = tickets_.find(std::make_pair(ticket.owner, ticket.serial));
    if (it == tickets_.end() || !it->second.puppet_id || it->second.disposed) return false;
    StagedActor actor{};
    actor.puppet_id = it->second.puppet_id;
    actor.parent_stable_id = parent_id;
    actor.seat_or_slot = seat_or_slot;
    actor.transform = to_host_transform(xf);
    if (!qts_bones.empty() && qts_bones.size() <= 1025 &&
        api_ && (api_->scene_capabilities & XIAOHU_SCENE_POSE_OVERRIDE)) {
        actor.bones.resize(qts_bones.size());
        for (std::size_t i = 0; i < qts_bones.size(); ++i) {
            const auto& src = qts_bones[i];
            float qlen = std::sqrt(src.quat[0]*src.quat[0] + src.quat[1]*src.quat[1] +
                                   src.quat[2]*src.quat[2] + src.quat[3]*src.quat[3]);
            if (!std::isfinite(qlen) || qlen < 1e-7f) {
                actor.bones[i].quat[0] = 0.0f;
                actor.bones[i].quat[1] = 0.0f;
                actor.bones[i].quat[2] = 0.0f;
                actor.bones[i].quat[3] = 1.0f;
            } else {
                const float inv = 1.0f / qlen;
                for (unsigned k = 0; k < 4; ++k) actor.bones[i].quat[k] = src.quat[k] * inv;
            }
            std::copy_n(src.trans.begin(), 3, actor.bones[i].trans);
            actor.bones[i].pad0 = 0.0f;
            std::copy_n(src.scale.begin(), 3, actor.bones[i].scale);
            actor.bones[i].pad1 = 0.0f;
        }
        if (!host_takes_bones(actor.bones)) actor.bones.clear();
    }
    staged_.push_back(std::move(actor));
    return true;
}

bool V4CloneBackend::write(Ticket ticket, Slot, const tracks::Character& c) {
    return write_common(ticket, c.transform, c.parent_id, c.seat_or_slot, c.qts_bones);
}

bool V4CloneBackend::write(Ticket ticket, Slot, const tracks::Vehicle& v) {
    return write_common(ticket, v.transform, v.parent_id, v.seat_or_slot, v.qts_bones);
}

bool V4CloneBackend::write(Ticket ticket, Slot, const tracks::Prop& p) {
    return write_common(ticket, p.transform, p.parent_id, p.seat_or_slot, p.qts_bones);
}

bool V4CloneBackend::publish(SceneId id) {
    if (!api_ || !api_->scene_apply_frame || !lease_id_ || id != owner_ || sealed_) return false;
    std::vector<XiaohuPuppetPose> poses;
    poses.reserve(staged_.size());
    for (const auto& a : staged_) {
        XiaohuPuppetPose p{};
        p.puppet_id = a.puppet_id;
        p.visible = 1;
        p.bone_count = static_cast<std::uint32_t>(a.bones.size());
        p.transform = a.transform;
        p.bones = a.bones.empty() ? nullptr : a.bones.data();
        if (a.parent_stable_id) {
            auto pit = stable_to_puppet_.find(a.parent_stable_id);
            if (pit != stable_to_puppet_.end()) {
                p.parent_puppet_id = pit->second;
                p.seat_or_slot = a.seat_or_slot;
            } else {
                p.parent_puppet_id = 0;
                p.seat_or_slot = -3;
            }
        } else {
            p.parent_puppet_id = 0;
            p.seat_or_slot = -3;
        }
        std::uint32_t pflags = XIAOHU_PUPPET_POSE_AUTO;
        if (!a.bones.empty()) {
            const bool has_local = (frame_scene_flags_ & XIAOHU_SNAPSHOT_HAS_BONES_LOCAL) != 0;
            const bool has_accum = (frame_scene_flags_ & XIAOHU_SNAPSHOT_HAS_BONES_ACCUM) != 0;
            if (has_local && has_accum && a.bones.size() >= 3 && (a.bones.size() % 2 == 1))
                pflags = XIAOHU_PUPPET_POSE_BONES_DUAL_BANK;
            else if (has_accum)
                pflags = XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY;
        }
        p.pose_flags = pflags;
        poses.push_back(p);
    }
    const std::int32_t* cal = has_calendar_ ? calendar_.data() : nullptr;
    const std::int32_t ok = api_->scene_apply_frame(
        lease_id_, ++sample_serial_,
        poses.empty() ? nullptr : poses.data(),
        static_cast<std::uint32_t>(poses.size()),
        cal, weather_from_, weather_to_, weather_blend_);
    return ok != 0;
}

bool V4CloneBackend::dispose(Ticket ticket, Slot) {
    auto it = tickets_.find(std::make_pair(ticket.owner, ticket.serial));
    if (it == tickets_.end()) return false;
    if (it->second.disposed) return true;
    it->second.disposed = true;
    const std::uint64_t pid = it->second.puppet_id;
    tickets_.erase(it);
    if (!pid || !api_ || !api_->puppet_destroy || !lease_id_) return false;
    return api_->puppet_destroy(lease_id_, pid) != 0;
}

void V4CloneBackend::seal(SceneId id) noexcept {
    if (id != owner_ || sealed_) return;
    sealed_ = true;
    // Immediately clear visible puppet poses before destroying puppets.
    if (api_ && api_->scene_apply_frame && lease_id_) {
        api_->scene_apply_frame(lease_id_, ++sample_serial_, nullptr, 0, nullptr, 0, 0, 0.0f);
    }
}

bool V4CloneBackend::drained(SceneId id) noexcept {
    if (id != owner_) return true;
    if (api_ && api_->puppet_destroy && lease_id_) {
        for (auto& kv : tickets_) {
            if (!kv.second.disposed && kv.second.puppet_id) {
                api_->puppet_destroy(lease_id_, kv.second.puppet_id);
                kv.second.disposed = true;
            }
        }
    }
    tickets_.clear();
    staged_.clear();
    frame_descs_.clear();
    stable_to_puppet_.clear();
    owner_ = 0;
    sealed_ = false;
    return true;
}

void V4CloneBackend::force_clear() noexcept {
    if (api_ && api_->puppet_destroy && lease_id_) {
        for (auto& kv : tickets_) {
            if (!kv.second.disposed && kv.second.puppet_id) {
                api_->puppet_destroy(lease_id_, kv.second.puppet_id);
                kv.second.disposed = true;
            }
        }
    }
    tickets_.clear();
    staged_.clear();
    frame_descs_.clear();
    stable_to_puppet_.clear();
    owner_ = 0;
    sealed_ = false;
}

PuppetSummary V4CloneBackend::summary() const {
    PuppetSummary s{};
    s.lease_id = lease_id_;
    s.sample_serial = sample_serial_;
    for (const auto& kv : tickets_) {
        const auto& rec = kv.second;
        if (rec.disposed) continue;
        std::int32_t st = rec.last_status;
        if (rec.puppet_id && api_ && api_->puppet_status && lease_id_)
            st = api_->puppet_status(lease_id_, rec.puppet_id);
        ++s.total;
        if (st == 1) ++s.ready;
        else if (st == 0) ++s.pending;
        else ++s.failed;
        s.entries.push_back({rec.puppet_id, rec.stable_id, 0, rec.kind, st,
                             st == -1 ? PuppetFailureReason::status_failed : PuppetFailureReason::none});
    }
    return s;
}

// ---------------------------------------------------------------------------
// V4SceneHost
// ---------------------------------------------------------------------------

V4SceneHost::V4SceneHost(const XiaohuModApiV4* api, PictureFallback fallback)
    : api_(api), fallback_(std::move(fallback)), backend_(api), owned_(backend_),
      native_(default_viewport()) {}

V4SceneHost::~V4SceneHost() {
    if (lease_) end(lease_);
}

void V4SceneHost::set_api(const XiaohuModApiV4* api) noexcept {
    if (lease_) end(lease_);
    api_ = api;
    backend_.set_api(api);
}

void V4SceneHost::set_budget(const PuppetBudget& budget) noexcept {
    budget_ = budget;
    budget_.max_nearby_peds = std::min<std::uint32_t>(budget_.max_nearby_peds, 128);
    budget_.max_nearby_vehicles = std::min<std::uint32_t>(budget_.max_nearby_vehicles, 128);
    budget_.max_nearby_props = std::min<std::uint32_t>(budget_.max_nearby_props, props::max_host_props);
    budget_.max_creates_per_frame = std::clamp<std::uint32_t>(budget_.max_creates_per_frame, 1, 128);
    budget_.max_total_puppets = std::clamp<std::uint32_t>(budget_.max_total_puppets, 1, 128);
}

bool V4SceneHost::supports_playback() const noexcept {
    return api_ &&
           (api_->scene_capabilities & XIAOHU_SCENE_PUPPET_PLAYBACK) != 0 &&
           api_->scene_enter && api_->scene_exit &&
           api_->puppet_create && api_->puppet_status &&
           api_->puppet_destroy && api_->scene_apply_frame;
}

bool V4SceneHost::supports_capture() const noexcept {
    return api_ &&
           (api_->scene_capabilities & XIAOHU_SCENE_ENTITY_CAPTURE) != 0 &&
           api_->on_scene_capture;
}

bool V4SceneHost::supports_pose_override() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_POSE_OVERRIDE) != 0;
}

bool V4SceneHost::supports_world_theatre() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_WORLD_THEATRE) != 0;
}

bool V4SceneHost::supports_appearance() const noexcept {
    constexpr std::size_t kMinAppearanceSize =
        offsetof(XiaohuModApiV4, puppet_set_appearance) + sizeof(api_->puppet_set_appearance);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinAppearanceSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_APPEARANCE) != 0 &&
           api_->puppet_set_appearance != nullptr;
}

bool V4SceneHost::supports_theatre_isolation() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_THEATRE_ISOLATION) != 0;
}

bool V4SceneHost::supports_vehicle_paint_ext() const noexcept {
    constexpr std::size_t kMinPaintExtSize =
        offsetof(XiaohuModApiV4, puppet_set_vehicle_paint) + sizeof(api_->puppet_set_vehicle_paint);
    return api_ &&
           api_->prefix.prefix.prefix.size >= kMinPaintExtSize &&
           (api_->scene_capabilities & XIAOHU_SCENE_VEHICLE_PAINT_EXT) != 0 &&
           api_->puppet_set_vehicle_paint != nullptr;
}

bool V4SceneHost::supports_crowds_and_props() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_CROWDS_AND_PROPS) != 0;
}

bool V4SceneHost::supports_prop_puppets() const noexcept {
    return api_ && (api_->scene_capabilities & XIAOHU_SCENE_PROP_PUPPETS) != 0;
}

std::uint32_t V4SceneHost::max_host_puppets() const noexcept {
    return supports_crowds_and_props() ? 128u : 64u;
}

bool V4SceneHost::show_recorded_picture(std::uint64_t time_us) noexcept {
    used_picture_fallback_ = true;
    published_view_.reset();
    try {
        return fallback_ ? fallback_(time_us) : false;
    } catch (...) {
        return false;
    }
}

Lease V4SceneHost::acquire(std::uint64_t session_epoch) noexcept {
    last_enter_status_ = XIAOHU_SCENE_ENTER_REFUSED;
    if (lease_ || !session_epoch || !supports_playback()) return 0;
    std::uint32_t theatre_flags = XIAOHU_THEATRE_SAVE_GATE;
    if (supports_world_theatre() || supports_theatre_isolation()) {
        theatre_flags |= XIAOHU_THEATRE_PAUSE_SCRIPTS |
                         XIAOHU_THEATRE_ZERO_DENSITY |
                         XIAOHU_THEATRE_HIDE_PLAYER;
    }
    if (supports_theatre_isolation()) {
        theatre_flags |= XIAOHU_THEATRE_SUPPRESS_SPAWNS |
                         XIAOHU_THEATRE_FREEZE_AMBIENT;
    }
    std::uint64_t out_lease = 0;
    const std::int32_t rc = api_->scene_enter(session_epoch, theatre_flags, &out_lease);
    last_enter_status_ = rc;
    if (rc != XIAOHU_SCENE_ENTER_OK || !out_lease)
        return 0;
    lease_ = out_lease;
    backend_.set_lease(lease_);
    interactive_active_ = false;
    interactive_generation_ = 0;
    interactive_serial_ = 0;
    film_told_us_.reset();
    interactive_puppets_.clear();
    interactive_order_.clear();
    used_picture_fallback_ = false;
    pose_finished_ = false;
    published_view_.reset();
    return lease_;
}

void V4SceneHost::end(Lease id) noexcept {
    if (!lease_ || id != lease_) return;
    drop_next();
    reset_interactive();
    interactive_player_.reset();
    prop_motion_.reset();
    owned_.poll_cleanup();
    backend_.force_clear();
    published_view_.reset();
    pose_finished_ = false;
    const Lease closing = lease_;
    lease_ = 0;
    backend_.set_lease(0);
    // Ensure OwnedPoseHost drains any entries that were pending at retire time.
    owned_.poll_cleanup();
    if (api_ && api_->scene_exit) api_->scene_exit(closing);
}

std::optional<MainView> V4SceneHost::start_view(Lease id, std::uint64_t, bool discontinuity) {
    if (!lease_ || id != lease_) return std::nullopt;
    if (discontinuity) ++tag_.epoch;
    ++tag_.serial;
    pose_finished_ = false;
    return MainView{tag_, native_, cam::title_hash, local_};
}

std::optional<sc::FrameTag> V4SceneHost::finished_pose(Lease id) {
    if (!lease_ || id != lease_ || !pose_finished_) return std::nullopt;
    return tag_;
}

bool V4SceneHost::publish(Lease id, const sc::RenderView& view) {
    if (!lease_ || id != lease_ || !sc::matches(tag_, view.tag)) return false;
    published_view_ = view;
    return true;
}

SceneId V4SceneHost::open_isolated_frozen_scene() {
    if (!lease_) return 0;
    return owned_.open_isolated_frozen_scene();
}

void V4SceneHost::retire(SceneId id) noexcept {
    owned_.retire(id);
    owned_.poll_cleanup();
    pose_finished_ = false;
}

bool V4SceneHost::begin(SceneId id, const tracks::Frame& frame, std::uint64_t time_us) {
    pose_finished_ = false;
    return owned_.begin(id, frame, time_us);
}

bool V4SceneHost::stage(SceneId id, const tracks::Character& a) {
    return owned_.stage(id, a);
}

bool V4SceneHost::stage(SceneId id, const tracks::Vehicle& a) {
    return owned_.stage(id, a);
}

bool V4SceneHost::stage(SceneId id, const tracks::Prop& a) {
    return owned_.stage(id, a);
}

bool V4SceneHost::pending(SceneId id) const noexcept {
    return owned_.pending(id);
}

bool V4SceneHost::finish(SceneId id) {
    const bool ok = owned_.finish(id);
    pose_finished_ = ok;
    return ok;
}

V4SceneHost::StepResult V4SceneHost::step_interactive(
    const tracks::Frame& frame,
    std::uint64_t time_us,
    bool discontinuity,
    const std::optional<std::array<float, 3>>& focus_override,
    const std::vector<std::uint64_t>& pinned_actors) {
    next_poses_.clear();
    film_us_ = time_us;
    if (next_wanted_ && lease_ && api_) {
        // The clip on screen comes first: only what it leaves over goes to the next one.
        const std::size_t cap = std::clamp<std::size_t>(budget_.max_total_puppets, 1, max_host_puppets());
        const std::size_t headroom = std::max<std::size_t>(1, budget_.max_creates_per_frame);
        next_room_ = cap > interactive_puppets_.size() && cap - interactive_puppets_.size() > headroom
            ? cap - interactive_puppets_.size() - headroom : 0;
        swap_next();
        making_next_ = true;
        if (next_room_) step_set(next_wanted_->frame, false, next_wanted_->focus, next_wanted_->pinned);
        else {
            if (api_->puppet_destroy)
                for (auto& kv : interactive_puppets_)
                    if (kv.second.puppet_id) api_->puppet_destroy(lease_, kv.second.puppet_id);
            interactive_puppets_.clear();
            interactive_order_.clear();
            backfill_pending_ = false;
        }
        making_next_ = false;
        swap_next();
    }
    return step_set(frame, discontinuity, focus_override, pinned_actors);
}

void V4SceneHost::swap_next() noexcept {
    std::swap(next_.puppets, interactive_puppets_);
    std::swap(next_.failed, failed_models_);
    std::swap(next_.order, interactive_order_);
    std::swap(next_.skipped, last_skipped_uncreatable_);
    std::swap(next_.backfill, backfill_pending_);
    std::swap(next_.generation, interactive_generation_);
}

void V4SceneHost::prepare_next(const tracks::Frame& first, const std::optional<std::array<float, 3>>& focus,
                               std::vector<std::uint64_t> pinned) {
    if (!lease_ || !first.generation) return;
    drop_next();
    next_wanted_.emplace(NextWanted{first, focus, std::move(pinned)});
}

void V4SceneHost::drop_next() noexcept {
    if (api_ && api_->puppet_destroy && lease_)
        for (auto& kv : next_.puppets)
            if (kv.second.puppet_id) api_->puppet_destroy(lease_, kv.second.puppet_id);
    next_ = {};
    next_wanted_.reset();
    next_poses_.clear();
}

bool V4SceneHost::adopt_next() noexcept {
    if (!lease_ || next_.puppets.empty()) { drop_next(); return false; }
    swap_next();
    drop_next(); // those of the clip that is over
    interactive_active_ = true;
    return true;
}

std::size_t V4SceneHost::next_ready() const noexcept {
    std::size_t n = 0;
    for (const auto& kv : next_.puppets) n += kv.second.state == PuppetState::ready;
    return n;
}

V4SceneHost::StepResult V4SceneHost::step_set(
    const tracks::Frame& frame,
    bool discontinuity,
    const std::optional<std::array<float, 3>>& focus_override,
    const std::vector<std::uint64_t>& pinned_actors) {
    if (!lease_ || !api_ || !api_->puppet_create || !api_->puppet_status || !api_->scene_apply_frame)
        return StepResult::failed;
    if (!frame.generation)
        return StepResult::failed;

    if (interactive_generation_ && interactive_generation_ != frame.generation) {
        reset_interactive();
    }
    interactive_generation_ = frame.generation;
    interactive_active_ = true;
    backfill_pending_ = false;
    if (!making_next_) {
        if (discontinuity) ++tag_.epoch;
        ++tag_.serial;
    }

    // 0. Poll status of existing live puppets first so any async failures immediately
    //    update failed_models_ before we select the next frame's budgeted candidates.
    for (auto& kv : interactive_puppets_) {
        auto& rec = kv.second;
        if (rec.state == PuppetState::failed || rec.state == PuppetState::queued || !rec.puppet_id)
            continue;
        const std::int32_t st = api_->puppet_status(lease_, rec.puppet_id);
        rec.last_status = st;
        if (st == 1) {
            rec.state = PuppetState::ready;
        } else if (st == 0) {
            rec.state = PuppetState::pending;
        } else {
            if (api_->puppet_destroy) api_->puppet_destroy(lease_, rec.puppet_id);
            rec.puppet_id = 0;
            rec.state = PuppetState::failed;
            rec.last_status = -1;
            rec.failure_reason = PuppetFailureReason::status_failed;
            failed_models_.emplace(FailedModelKey{rec.kind, rec.model_hash, rec.desc_flags},
                                   PuppetFailureReason::status_failed);
        }
    }

    // 1. Determine camera/playhead focus point for nearest-entity selection.
    std::array<float, 3> focus{0.f, 0.f, 0.f};
    bool has_focus = false;
    if (focus_override && finite_pos(*focus_override)) {
        focus = *focus_override;
        has_focus = true;
    } else if (frame.camera && finite_pos(frame.camera->position)) {
        focus = frame.camera->position;
        has_focus = true;
    }
    if (!has_focus && frame.characters) {
        for (const auto& c : *frame.characters) {
            if ((c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) && finite_tracks_transform(c.transform)) {
                focus = c.transform.position;
                has_focus = true;
                break;
            }
        }
        if (!has_focus) {
            for (const auto& c : *frame.characters) {
                if (finite_tracks_transform(c.transform)) {
                    focus = c.transform.position;
                    has_focus = true;
                    break;
                }
            }
        }
    }
    if (!has_focus && frame.vehicles) {
        for (const auto& v : *frame.vehicles) {
            if (finite_tracks_transform(v.transform)) {
                focus = v.transform.position;
                has_focus = true;
                break;
            }
        }
    }

    // 2. Select budgeted desired actors:
    //    (a) recorded player, (b) player's vehicle,
    //    (c) pinned camera-target actors (and their vehicles),
    //    (d) nearest N peds and nearest M vehicles (occupied & parked) to focus,
    //    (e) nearest K props strictly after people and vehicles (when host supports crowds/props),
    //    hard-capped at min(budget_.max_total_puppets, max_host_puppets()).
    struct DesiredActor {
        EntityKey key{};
        XiaohuPuppetDesc desc{};
        tracks::Transform transform{};
        std::uint64_t parent_id{};
        std::int32_t seat_or_slot{-3};
        const std::vector<tracks::BoneQts>* qts_bones{};
        const std::optional<tracks::EntityAppearance>* appearance{};
        const std::optional<tracks::VehiclePaintExt>* paint_ext{};
        const std::optional<tracks::VehicleWheelState>* wheel_state{};
        double dist2{};
        // From a Director take: nothing of it stands in the live world, and the player put it
        // there on purpose. It counts whatever the budget for passers-by says.
        bool staged{};
    };

    std::size_t skipped_uncreatable = 0;
    auto is_blacklisted_candidate = [&](const EntityKey& key, std::uint64_t model_hash,
                                        std::uint32_t dflags) -> bool {
        if (failed_models_.find(FailedModelKey{key.kind, model_hash, dflags}) == failed_models_.end())
            return false;
        // Keep already-attempted entities tracked in interactive_puppets_ (as failed) for reporting;
        // exclude unattempted / queued entities sharing a known-failing (kind, model_hash, flags)
        // so the budget fills with creatable actors instead.
        const auto existing = interactive_puppets_.find(key);
        return existing == interactive_puppets_.end() || existing->second.state == PuppetState::queued;
    };

    auto make_ped_actor = [&](const tracks::Character& c) -> std::optional<DesiredActor> {
        const std::uint64_t sid = c.stable_id ? c.stable_id : std::uint64_t(c.handle);
        const bool is_local_player = (c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0;
        if (!sid || (!is_local_player && c.model_hash == 0) || !creatable_tracks_transform(c.transform)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        std::uint32_t dflags = 0;
        if (is_local_player)
            dflags |= XIAOHU_PUPPET_DESC_CLONE_PLAYER;
        if (c.outfit.has_value() && ((c.entity_flags & XIAOHU_ENTITY_HAS_OUTFIT) || *c.outfit != 0))
            dflags |= XIAOHU_PUPPET_DESC_APPLY_OUTFIT;
        const EntityKey key{XIAOHU_ACTOR_PED, sid};
        if (is_blacklisted_candidate(key, c.model_hash, dflags)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        DesiredActor a{};
        a.key = key;
        a.desc.size = sizeof(XiaohuPuppetDesc);
        a.desc.kind = XIAOHU_ACTOR_PED;
        a.desc.model_hash = c.model_hash;
        a.desc.outfit_or_flags = c.outfit.value_or(0);
        a.desc.desc_flags = dflags;
        a.desc.initial = to_host_transform(c.transform);
        a.transform = c.transform;
        a.parent_id = c.parent_id;
        a.seat_or_slot = c.seat_or_slot;
        a.qts_bones = &c.qts_bones;
        a.appearance = &c.appearance;
        a.dist2 = dist2_pos(c.transform.position, focus);
        // The title counts pigeons and fish among its people. On a busy pavement they are the
        // nearest, and took six of the eight places from the passers-by.
        if (c.entity_flags & XIAOHU_ENTITY_IS_ANIMAL) a.dist2 *= 9;
        // Of whom only the place was recorded, stands and breathes and is moved along the pavement
        // like a chess piece. Who has recorded movement comes first.
        if (c.qts_bones.empty() && !c.parent_id) a.dist2 *= 4;
        a.staged = (c.entity_flags & XIAOHU_ENTITY_IS_PUPPET) != 0;
        return a;
    };

    auto make_veh_actor = [&](const tracks::Vehicle& v) -> std::optional<DesiredActor> {
        const std::uint64_t sid = v.stable_id ? v.stable_id : std::uint64_t(v.handle);
        if (!sid || v.model_hash == 0 || !creatable_tracks_transform(v.transform)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        const EntityKey key{XIAOHU_ACTOR_VEHICLE, sid};
        if (is_blacklisted_candidate(key, v.model_hash, 0)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        DesiredActor a{};
        a.key = key;
        a.desc.size = sizeof(XiaohuPuppetDesc);
        a.desc.kind = XIAOHU_ACTOR_VEHICLE;
        a.desc.model_hash = v.model_hash;
        a.desc.outfit_or_flags = v.lights ? std::uint32_t(*v.lights) : v.outfit_or_flags;
        a.desc.desc_flags = 0;
        a.desc.initial = to_host_transform(v.transform);
        a.transform = v.transform;
        a.parent_id = v.parent_id;
        a.seat_or_slot = v.seat_or_slot;
        a.qts_bones = &v.qts_bones;
        a.appearance = &v.appearance;
        a.paint_ext = &v.paint_ext;
        a.wheel_state = &v.wheel_state;
        a.dist2 = dist2_pos(v.transform.position, focus);
        a.staged = (v.entity_flags & XIAOHU_ENTITY_IS_PUPPET) != 0;
        return a;
    };

    auto motion_of = [&](std::uint64_t sid) -> const tracks::SceneTrack::PropMotion* {
        if (!prop_motion_) return nullptr;
        const auto it = prop_motion_->find(sid);
        return it == prop_motion_->end() ? nullptr : &it->second;
    };
    auto make_prop_actor = [&](const tracks::Prop& p) -> std::optional<DesiredActor> {
        const std::uint64_t sid = p.stable_id ? p.stable_id : std::uint64_t(p.handle);
        if (!sid || p.model_hash == 0 || !creatable_tracks_transform(p.transform)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        const EntityKey key{XIAOHU_ACTOR_PROP, sid};
        const bool staged = (p.entity_flags & XIAOHU_ENTITY_IS_PUPPET) != 0;
        const std::uint32_t dflags = staged ? 0u : std::uint32_t(XIAOHU_PUPPET_DESC_HIDE_LIVE_TWIN);
        if (is_blacklisted_candidate(key, p.model_hash, dflags)) {
            ++skipped_uncreatable;
            return std::nullopt;
        }
        DesiredActor a{};
        a.key = key;
        a.desc.size = sizeof(XiaohuPuppetDesc);
        a.desc.kind = XIAOHU_ACTOR_PROP;
        a.desc.model_hash = p.model_hash;
        a.desc.outfit_or_flags = p.outfit_or_flags;
        a.desc.desc_flags = dflags;
        // `initial` is where the host looks for the live double: the place the prop was left at.
        a.desc.initial = to_host_transform(p.transform);
        if (const auto* m = motion_of(sid); m && creatable_tracks_transform(m->last))
            a.desc.initial = to_host_transform(m->last);
        a.transform = p.transform;
        a.parent_id = p.parent_id;
        a.seat_or_slot = p.seat_or_slot;
        a.qts_bones = &p.qts_bones;
        a.appearance = &p.appearance;
        a.dist2 = dist2_pos(p.transform.position, focus);
        a.staged = staged;
        return a;
    };

    std::optional<DesiredActor> player_actor;
    std::vector<DesiredActor> other_peds;
    std::map<std::uint64_t, bool> seen_peds;
    if (frame.characters) {
        for (const auto& c : *frame.characters) {
            auto actor = make_ped_actor(c);
            if (!actor) continue;
            if (!seen_peds.emplace(actor->key.stable_id, true).second) continue;
            if ((c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0) {
                if (!player_actor || actor->key.stable_id < player_actor->key.stable_id) {
                    if (player_actor) other_peds.push_back(*player_actor);
                    player_actor = *actor;
                } else {
                    other_peds.push_back(*actor);
                }
            } else {
                other_peds.push_back(*actor);
            }
        }
    }

    const std::uint64_t player_veh_sid = (player_actor && player_actor->parent_id) ? player_actor->parent_id : 0;
    std::optional<DesiredActor> player_veh_actor;
    std::vector<DesiredActor> other_vehs;
    std::map<std::uint64_t, bool> seen_vehs;
    if (frame.vehicles) {
        for (const auto& v : *frame.vehicles) {
            auto actor = make_veh_actor(v);
            if (!actor) continue;
            if (!seen_vehs.emplace(actor->key.stable_id, true).second) continue;
            if (player_veh_sid && actor->key.stable_id == player_veh_sid && !player_veh_actor) {
                player_veh_actor = *actor;
            } else {
                other_vehs.push_back(*actor);
            }
        }
    }

    // Props a host cannot create stay out of the budget, so that its slots go to people and cars.
    // A prop that never moved in the clip is still where it stood: no double for it, unless the
    // camera is bound to it.
    std::vector<DesiredActor> other_props;
    std::map<std::uint64_t, bool> seen_props;
    if (supports_prop_puppets() && supports_crowds_and_props() && frame.props) {
        for (const auto& p : *frame.props) {
            const std::uint64_t sid = p.stable_id ? p.stable_id : std::uint64_t(p.handle);
            const auto* m = motion_of(sid);
            if (tracks::at_recorded_camera(frame, p) || (m && m->camera_rig)) continue;
            if (m && !m->moved && !(p.entity_flags & XIAOHU_ENTITY_IS_PUPPET) &&
                std::find(pinned_actors.begin(), pinned_actors.end(), sid) == pinned_actors.end())
                continue;
            auto actor = make_prop_actor(p);
            if (!actor) continue;
            if (!seen_props.emplace(actor->key.stable_id, true).second) continue;
            other_props.push_back(*actor);
        }
    }

    auto by_distance = [](const DesiredActor& a, const DesiredActor& b) {
        if (a.dist2 != b.dist2) return a.dist2 < b.dist2;
        return a.key.stable_id < b.key.stable_id;
    };
    // Who is shown stays until somebody else is nearer by a fifth. Else two at the edge of the
    // number, equally far, take turns: one goes and the other comes at every step of the camera.
    for (auto* actors : {&other_peds, &other_vehs, &other_props})
        for (auto& a : *actors)
            if (interactive_puppets_.count(a.key)) a.dist2 *= .64;
    std::sort(other_peds.begin(), other_peds.end(), by_distance);
    std::sort(other_vehs.begin(), other_vehs.end(), by_distance);
    std::sort(other_props.begin(), other_props.end(), by_distance);

    std::unordered_map<std::uint64_t, bool> pinned_set;
    pinned_set.reserve(pinned_actors.size() * 2);
    for (std::uint64_t sid : pinned_actors) {
        if (sid) pinned_set[sid] = true;
    }
    // If a camera-targeted ped is seated in a vehicle, pin that vehicle too.
    if (!pinned_set.empty()) {
        for (const auto& ped : other_peds) {
            if (pinned_set.count(ped.key.stable_id) && ped.parent_id)
                pinned_set[ped.parent_id] = true;
        }
    }

    const std::size_t host_cap = max_host_puppets();
    const std::size_t hard_cap = making_next_ ? next_room_
        : std::clamp<std::size_t>(budget_.max_total_puppets, 1, host_cap);

    std::vector<DesiredActor> pinned_peds, normal_peds;
    pinned_peds.reserve(pinned_set.size());
    normal_peds.reserve(other_peds.size());
    for (const auto& p : other_peds) {
        if (p.staged || pinned_set.count(p.key.stable_id)) pinned_peds.push_back(p);
        else normal_peds.push_back(p);
    }

    std::vector<DesiredActor> pinned_vehs, normal_vehs;
    pinned_vehs.reserve(pinned_set.size());
    normal_vehs.reserve(other_vehs.size());
    for (const auto& v : other_vehs) {
        if (v.staged || pinned_set.count(v.key.stable_id)) pinned_vehs.push_back(v);
        else normal_vehs.push_back(v);
    }

    std::vector<DesiredActor> pinned_props, normal_props;
    pinned_props.reserve(pinned_set.size());
    normal_props.reserve(other_props.size());
    for (const auto& pr : other_props) {
        if (pr.staged || pinned_set.count(pr.key.stable_id)) pinned_props.push_back(pr);
        else normal_props.push_back(pr);
    }

    const std::size_t normal_ped_slots = (pinned_peds.size() < budget_.max_nearby_peds)
        ? (budget_.max_nearby_peds - pinned_peds.size()) : 0;
    const std::size_t normal_veh_slots = (pinned_vehs.size() < budget_.max_nearby_vehicles)
        ? (budget_.max_nearby_vehicles - pinned_vehs.size()) : 0;
    const std::size_t normal_prop_slots = (pinned_props.size() < budget_.max_nearby_props)
        ? (budget_.max_nearby_props - pinned_props.size()) : 0;
    const std::size_t veh_limit = std::min<std::size_t>(normal_vehs.size(), normal_veh_slots);
    // Somebody whose car stays out would sit on the bare road, and takes the place of another.
    normal_peds.erase(std::remove_if(normal_peds.begin(), normal_peds.end(), [&](const DesiredActor& p) {
        const auto is_car = [&](const DesiredActor& v) { return v.key.stable_id == p.parent_id; };
        return p.parent_id && !(player_veh_actor && is_car(*player_veh_actor)) &&
               std::none_of(pinned_vehs.begin(), pinned_vehs.end(), is_car) &&
               std::none_of(normal_vehs.begin(), normal_vehs.begin() + std::ptrdiff_t(veh_limit), is_car);
    }), normal_peds.end());
    const std::size_t ped_limit = std::min<std::size_t>(normal_peds.size(), normal_ped_slots);
    const std::size_t prop_limit = std::min<std::size_t>(normal_props.size(), normal_prop_slots);

    std::vector<DesiredActor> desired;
    desired.reserve(std::min<std::size_t>(hard_cap,
        2 + pinned_peds.size() + pinned_vehs.size() + pinned_props.size() +
        ped_limit + veh_limit + prop_limit));
    if (player_actor && desired.size() < hard_cap)
        desired.push_back(*player_actor);
    if (player_veh_actor && desired.size() < hard_cap)
        desired.push_back(*player_veh_actor);

    // Guarantee every camera-targeted / selected actor (and its vehicle) is inside the budget.
    for (const auto& p : pinned_peds) {
        if (desired.size() < hard_cap) desired.push_back(p);
    }
    for (const auto& v : pinned_vehs) {
        if (desired.size() < hard_cap) desired.push_back(v);
    }
    for (const auto& pr : pinned_props) {
        if (desired.size() < hard_cap) desired.push_back(pr);
    }

    // Interleave nearest remaining peds and vehicles (occupied & parked) up to budget and hard_cap.
    std::size_t pi = 0, vi = 0;
    while (desired.size() < hard_cap && (pi < ped_limit || vi < veh_limit)) {
        if (pi < ped_limit && desired.size() < hard_cap)
            desired.push_back(normal_peds[pi++]);
        if (vi < veh_limit && desired.size() < hard_cap)
            desired.push_back(normal_vehs[vi++]);
    }

    // Fill remaining budget slots with nearby props strictly AFTER people and vehicles.
    // None are made ahead for the next clip: they hardly need loading.
    for (std::size_t pri = 0; !making_next_ && pri < prop_limit && desired.size() < hard_cap; ++pri) {
        desired.push_back(normal_props[pri]);
    }

    std::map<EntityKey, std::size_t> desired_index;
    for (std::size_t i = 0; i < desired.size(); ++i)
        desired_index.emplace(desired[i].key, i);

    // 3. Evict puppets absent at this playhead, moved out of budget, or whose model changed.
    for (auto it = interactive_puppets_.begin(); it != interactive_puppets_.end();) {
        const auto dit = desired_index.find(it->first);
        bool keep = false;
        if (dit != desired_index.end()) {
            const auto& d = desired[dit->second];
            keep = (d.desc.model_hash == it->second.model_hash &&
                    d.desc.desc_flags == it->second.desc_flags);
        }
        if (!keep) {
            if (it->second.puppet_id && api_->puppet_destroy) {
                api_->puppet_destroy(lease_, it->second.puppet_id);
            }
            it = interactive_puppets_.erase(it);
        } else {
            ++it;
        }
    }

    last_skipped_uncreatable_ = skipped_uncreatable;

    // 4. Staggered creation of newly desired / queued puppets in priority order.
    interactive_order_.clear();
    interactive_order_.reserve(desired.size());
    std::uint32_t created_this_frame = 0;
    const std::uint32_t create_cap = making_next_ ? 1u : std::max<std::uint32_t>(1, budget_.max_creates_per_frame);
    for (const auto& d : desired) {
        auto [it, inserted] = interactive_puppets_.try_emplace(d.key);
        auto& rec = it->second;
        if (inserted) {
            rec.puppet_id = 0;
            rec.stable_id = d.key.stable_id;
            rec.kind = d.key.kind;
            rec.model_hash = d.desc.model_hash;
            rec.desc_flags = d.desc.desc_flags;
            rec.state = PuppetState::queued;
            rec.last_status = 0;
            rec.failure_reason = PuppetFailureReason::none;
            rec.first_apply_logged = false;
        }
        // If an earlier puppet on this same frame just blacklisted this model,
        // drop the still-queued candidate and flag backfill so the next tick fills the slot.
        if (rec.state == PuppetState::queued &&
            failed_models_.find(FailedModelKey{rec.kind, rec.model_hash, rec.desc_flags}) != failed_models_.end()) {
            interactive_puppets_.erase(it);
            ++last_skipped_uncreatable_;
            backfill_pending_ = true;
            continue;
        }
        interactive_order_.push_back(d.key);
        if (rec.state == PuppetState::queued && created_this_frame < create_cap) {
            ++created_this_frame;
            std::uint64_t pid = 0;
            auto desc = d.desc;
            if (making_next_) desc.initial.pos[2] -= next_depth;
            const std::int32_t ok = api_->puppet_create(lease_, &desc, &pid);
            if (ok && pid) {
                rec.puppet_id = pid;
                rec.first_apply_logged = false;
                const std::int32_t st = api_->puppet_status(lease_, pid);
                rec.last_status = st;
                if (st == 1) {
                    rec.state = PuppetState::ready;
                } else if (st == 0) {
                    rec.state = PuppetState::pending;
                } else {
                    if (api_->puppet_destroy) api_->puppet_destroy(lease_, pid);
                    rec.puppet_id = 0;
                    rec.state = PuppetState::failed;
                    rec.last_status = -1;
                    rec.failure_reason = PuppetFailureReason::status_failed;
                    failed_models_.emplace(FailedModelKey{rec.kind, rec.model_hash, rec.desc_flags},
                                           PuppetFailureReason::status_failed);
                }
            } else {
                rec.puppet_id = 0;
                rec.state = PuppetState::failed;
                rec.last_status = -1;
                rec.failure_reason = PuppetFailureReason::create_refused;
                failed_models_.emplace(FailedModelKey{rec.kind, rec.model_hash, rec.desc_flags},
                                       PuppetFailureReason::create_refused);
            }
        }
    }

    // 6. Stage and apply poses for all ready puppets.
    std::unordered_map<std::uint64_t, std::uint64_t> ready_stable_to_puppet;
    ready_stable_to_puppet.reserve(interactive_puppets_.size());
    std::size_t waiting_count = 0;
    for (const auto& kv : interactive_puppets_) {
        const auto& rec = kv.second;
        if (rec.state == PuppetState::ready && rec.puppet_id) {
            ready_stable_to_puppet[rec.stable_id] = rec.puppet_id;
        } else if (rec.state == PuppetState::pending || rec.state == PuppetState::queued) {
            ++waiting_count;
        }
    }

    if (making_next_) {
        // Told to the host together with the clip on screen: one frame, one call.
        for (const auto& d : desired) {
            const auto it = interactive_puppets_.find(d.key);
            if (it == interactive_puppets_.end() || it->second.state != PuppetState::ready || !it->second.puppet_id)
                continue;
            XiaohuPuppetPose p{};
            p.puppet_id = it->second.puppet_id;
            p.visible = 0;
            p.transform = to_host_transform(d.transform);
            p.transform.pos[2] -= next_depth;
            p.seat_or_slot = -3;
            p.pose_flags = XIAOHU_PUPPET_POSE_AUTO;
            next_poses_.push_back(p);
        }
        return waiting_count ? StepResult::pending : StepResult::ready;
    }

    const bool send_bones = (api_->scene_capabilities & XIAOHU_SCENE_POSE_OVERRIDE) != 0;
    const bool send_appearance = supports_appearance();
    const bool send_paint_ext = supports_vehicle_paint_ext();
    std::vector<std::vector<XiaohuBoneQts>> bone_storage;
    std::vector<XiaohuPuppetPose> poses;
    std::vector<EntityKey> pose_keys;
    std::vector<std::uint8_t> pose_wheel_counts;
    poses.reserve(desired.size());
    pose_keys.reserve(desired.size());
    pose_wheel_counts.reserve(desired.size());
    bone_storage.reserve(desired.size());
    for (const auto& d : desired) {
        auto it = interactive_puppets_.find(d.key);
        if (it == interactive_puppets_.end() || it->second.state != PuppetState::ready || !it->second.puppet_id)
            continue;
        if (send_appearance && d.appearance && d.appearance->has_value() && (*d.appearance)->appear_flags != 0) {
            const auto& desired_app = **d.appearance;
            if (!it->second.appearance_applied || it->second.last_appearance != desired_app) {
                const XiaohuEntityAppearance host_app = to_host_appearance(desired_app);
                if (api_->puppet_set_appearance(lease_, it->second.puppet_id, &host_app)) {
                    it->second.appearance_applied = true;
                    it->second.last_appearance = desired_app;
                }
            }
        }
        if (send_paint_ext && d.key.kind == XIAOHU_ACTOR_VEHICLE &&
            d.paint_ext && d.paint_ext->has_value() && (*d.paint_ext)->paint_flags != 0) {
            const auto& desired_paint = **d.paint_ext;
            if (!it->second.paint_ext_applied || it->second.last_paint_ext != desired_paint) {
                const XiaohuVehiclePaintExt host_paint = to_host_paint_ext(desired_paint);
                if (api_->puppet_set_vehicle_paint(lease_, it->second.puppet_id, &host_paint)) {
                    it->second.paint_ext_applied = true;
                    it->second.last_paint_ext = desired_paint;
                }
            }
        }
        XiaohuPuppetPose p{};
        p.puppet_id = it->second.puppet_id;
        p.visible = 1;
        p.transform = to_host_transform(d.transform);
        if (send_bones && d.qts_bones && !d.qts_bones->empty() && d.qts_bones->size() <= 1025) {
            std::vector<XiaohuBoneQts> bones(d.qts_bones->size());
            for (std::size_t bi = 0; bi < d.qts_bones->size(); ++bi) {
                const auto& src = (*d.qts_bones)[bi];
                const float qlen = std::sqrt(src.quat[0]*src.quat[0] + src.quat[1]*src.quat[1] +
                                             src.quat[2]*src.quat[2] + src.quat[3]*src.quat[3]);
                if (!std::isfinite(qlen) || qlen < 1e-7f) {
                    bones[bi].quat[0] = 0.0f;
                    bones[bi].quat[1] = 0.0f;
                    bones[bi].quat[2] = 0.0f;
                    bones[bi].quat[3] = 1.0f;
                } else {
                    const float inv = 1.0f / qlen;
                    for (unsigned k = 0; k < 4; ++k) bones[bi].quat[k] = src.quat[k] * inv;
                }
                std::copy_n(src.trans.begin(), 3, bones[bi].trans);
                bones[bi].pad0 = 0.0f;
                std::copy_n(src.scale.begin(), 3, bones[bi].scale);
                bones[bi].pad1 = 0.0f;
            }
            if (host_takes_bones(bones)) {
                p.bone_count = static_cast<std::uint32_t>(bones.size());
                bone_storage.push_back(std::move(bones));
                p.bones = bone_storage.back().data();
            } else {
                p.bone_count = 0;
                p.bones = nullptr;
            }
        } else {
            p.bone_count = 0;
            p.bones = nullptr;
        }
        bool bridged = false;
        // Without this a person drops out of the walk for a moment and stands there as a doll.
        if (send_bones && d.key.kind == XIAOHU_ACTOR_PED) {
            auto& held = it->second;
            const std::uint64_t gap = frame.tick_id > held.held_tick ? frame.tick_id - held.held_tick
                                                                     : held.held_tick - frame.tick_id;
            if (p.bone_count) {
                held.held_bones.assign(p.bones, p.bones + p.bone_count);
                held.held_tick = frame.tick_id;
                held.held_parent = d.parent_id;
            } else if (!held.held_bones.empty() && gap <= max_held_ticks && held.held_parent == d.parent_id) {
                p.bone_count = static_cast<std::uint32_t>(held.held_bones.size());
                p.bones = held.held_bones.data();
                bridged = true;
            }
        }
        if (d.parent_id) {
            const auto pit = ready_stable_to_puppet.find(d.parent_id);
            if (pit != ready_stable_to_puppet.end()) {
                p.parent_puppet_id = pit->second;
                p.seat_or_slot = d.seat_or_slot;
            } else {
                p.parent_puppet_id = 0;
                p.seat_or_slot = -3;
                // Not seen until the car is there. The player is, whatever became of the car.
                if (!player_actor || d.key.stable_id != player_actor->key.stable_id) p.visible = 0;
            }
        } else {
            p.parent_puppet_id = 0;
            p.seat_or_slot = -3;
        }
        std::uint32_t pflags = XIAOHU_PUPPET_POSE_AUTO;
        if (p.bone_count > 0) {
            const bool has_local = (frame.scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_LOCAL) != 0;
            const bool has_accum = (frame.scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_ACCUM) != 0;
            if (has_local && has_accum && p.bone_count >= 3 && (p.bone_count % 2 == 1))
                pflags = XIAOHU_PUPPET_POSE_BONES_DUAL_BANK;
            else if (has_accum)
                pflags = XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY;
        }
        if (bridged) pflags = it->second.held_flags;
        else if (p.bone_count) it->second.held_flags = pflags;
        if (d.key.kind == XIAOHU_ACTOR_VEHICLE && !p.parent_puppet_id && d.wheel_state && d.wheel_state->has_value()) {
            const WheelsTold told = tell_wheels(**d.wheel_state);
            if (told.flags) p.parent_puppet_id = told.bits;
            pflags |= told.flags;
        }
        p.pose_flags = pflags;
        poses.push_back(p);
        pose_keys.push_back(d.key);
        const std::uint8_t wc = (d.wheel_state && d.wheel_state->has_value())
            ? (*d.wheel_state)->wheel_count : std::uint8_t(0);
        pose_wheel_counts.push_back(wc);
    }

    // Apply frame whenever at least one puppet is ready OR all desired puppets have settled.
    const std::size_t shown = poses.size();
    poses.insert(poses.end(), next_poses_.begin(), next_poses_.end());
    if (shown || waiting_count == 0) {
        std::array<std::int32_t, 8> calendar{};
        const std::int32_t* cal_ptr = nullptr;
        if (frame.world.clock && plausible_clock(*frame.world.clock)) {
            const auto& c = *frame.world.clock;
            calendar = {c.weekday, c.day, c.month_zero_based, c.year,
                        c.hour, c.minute, c.second, c.millisecond};
            cal_ptr = calendar.data();
        }
        const float wblend = std::isfinite(frame.weather_blend)
            ? std::clamp(frame.weather_blend, 0.0f, 1.0f) : 0.0f;
        // Hair and loose clothes swing by the clip's time: not at all while it is paused, little
        // while it plays slowly, and by the step of the film in an export. What a tenth of a
        // millisecond leaves over is told with the next frame.
        constexpr std::uint64_t jump_us = 250'000, unit_us = 100;
        std::uint32_t step = XIAOHU_PUPPET_POSE_STEP_JUMP;
        std::uint64_t told_us = film_us_;
        if (film_told_us_ && film_us_ >= *film_told_us_ && film_us_ - *film_told_us_ <= jump_us) {
            const std::uint64_t units = (film_us_ - *film_told_us_) / unit_us;
            step = static_cast<std::uint32_t>(units) + 1;
            told_us = *film_told_us_ + units * unit_us;
        }
        for (std::size_t i = 0; i < shown; ++i)
            if (poses[i].bone_count || (poses[i].pose_flags & XIAOHU_PUPPET_POSE_WHEEL_RATES))
                poses[i].pose_flags |= step << XIAOHU_PUPPET_POSE_STEP_SHIFT;
        const std::int32_t apply_ok = api_->scene_apply_frame(
            lease_, ++interactive_serial_,
            poses.empty() ? nullptr : poses.data(),
            static_cast<std::uint32_t>(poses.size()),
            cal_ptr, frame.weather_from, frame.weather_to, wblend);
        if (!apply_ok) {
            // Host invalidated or lost the lease: synchronize local lease to 0.
            end(lease_);
            return StepResult::failed;
        }
        film_told_us_ = told_us;
        if (logger_) {
            for (std::size_t i = 0; i < shown; ++i) {
                auto it = interactive_puppets_.find(pose_keys[i]);
                if (it == interactive_puppets_.end() || it->second.first_apply_logged) continue;
                it->second.first_apply_logged = true;
                const auto& p = poses[i];
                std::ostringstream oss;
                oss.imbue(std::locale::classic());
                oss << std::fixed << std::setprecision(3)
                    << "ReplayEditor scene puppet first_apply puppet_id=" << p.puppet_id
                    << " stable_id=" << it->second.stable_id
                    << " kind=" << actor_kind_label(it->second.kind)
                    << " model=0x" << std::hex << it->second.model_hash << std::dec
                    << " pos=" << p.transform.pos[0] << ',' << p.transform.pos[1] << ',' << p.transform.pos[2]
                    << " fwd=" << p.transform.axes[1][0] << ',' << p.transform.axes[1][1] << ',' << p.transform.axes[1][2]
                    << " bones=" << p.bone_count
                    << " paint_ext=" << (it->second.paint_ext_applied ? 1 : 0)
                    << " wheels=" << unsigned(pose_wheel_counts[i]);
                logger_(oss.str());
            }
        }
    }

    return (waiting_count > 0 || backfill_pending_) ? StepResult::pending : StepResult::ready;
}

void V4SceneHost::reset_interactive() noexcept {
    if (api_ && api_->puppet_destroy && lease_) {
        for (auto& kv : interactive_puppets_) {
            if (kv.second.puppet_id) {
                api_->puppet_destroy(lease_, kv.second.puppet_id);
                kv.second.puppet_id = 0;
            }
        }
    }
    interactive_puppets_.clear();
    failed_models_.clear();
    interactive_order_.clear();
    last_skipped_uncreatable_ = 0;
    backfill_pending_ = false;
    interactive_generation_ = 0;
    interactive_active_ = false;
    interactive_player_.reset();
    owned_.poll_cleanup();
}

PuppetSummary V4SceneHost::summary() const {
    if (!interactive_active_) {
        PuppetSummary s = backend_.summary();
        s.lease_id = lease_;
        return s;
    }
    PuppetSummary s{};
    s.lease_id = lease_;
    s.sample_serial = interactive_serial_;
    s.skipped_uncreatable = last_skipped_uncreatable_;
    for (const auto& key : interactive_order_) {
        const auto it = interactive_puppets_.find(key);
        if (it == interactive_puppets_.end()) continue;
        const auto& rec = it->second;
        ++s.total;
        std::int32_t st = rec.last_status;
        switch (rec.state) {
        case PuppetState::ready:
            ++s.ready;
            st = 1;
            break;
        case PuppetState::pending:
            ++s.pending;
            st = 0;
            break;
        case PuppetState::queued:
            ++s.pending;
            ++s.queued;
            st = 0;
            break;
        case PuppetState::failed:
            ++s.failed;
            st = -1;
            break;
        }
        s.entries.push_back({rec.puppet_id, rec.stable_id, rec.model_hash, rec.kind, st, rec.failure_reason});
    }
    if (backfill_pending_ && s.pending == 0) ++s.pending;
    return s;
}

} // namespace replay::scene
