// SPDX-License-Identifier: GPL-3.0-only
// Made-up but moving scene data in the exact layout the host hands over.
#pragma once
#include "xiaohu_mod_api_v4.h"
#include <cmath>
#include <cstdint>
#include <vector>

namespace replay::bench {
struct SceneFixture {
    std::vector<XiaohuEntitySample> entities;
    std::vector<XiaohuBoneQts> bones;
    std::vector<std::uint64_t> layouts;
    std::vector<XiaohuEntityAppearance> appearances;
    std::vector<XiaohuVehiclePaintExt> paints;
    std::vector<XiaohuVehicleWheelState> wheels;
    XiaohuSceneSnapshot snap{};
    std::uint64_t id_base = 0x100000000ull;

    // `rigs` gives the bone count of each actor that carries a skeleton (player first).
    SceneFixture(unsigned peds, unsigned vehicles, unsigned props, std::vector<unsigned> rigs) {
        const unsigned count = peds + vehicles + props;
        entities.resize(count);
        layouts.resize(count);
        appearances.resize(count);
        paints.resize(count);
        wheels.resize(count);
        for (unsigned i = 0; i < count; ++i) {
            auto& e = entities[i];
            e = {};
            e.stable_id = id_base + i;
            e.model_hash = 0x9E3779B97F4A7C15ull * (i % 23 + 1);
            e.kind = i < peds ? XIAOHU_ACTOR_PED : i < peds + vehicles ? XIAOHU_ACTOR_VEHICLE : XIAOHU_ACTOR_PROP;
            e.seat_or_slot = -3;
            if (!i) e.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
            for (unsigned a = 0; a < 3; ++a) e.transform.axes[a][a] = 1.f;
            if (e.kind == XIAOHU_ACTOR_VEHICLE) {
                appearances[i].appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT;
                paints[i].paint_flags = XIAOHU_PAINT_EXT_HAS_PALETTE;
                paints[i].livery_index = -1;
                paints[i].mod_count = 6;
                wheels[i].wheel_count = 4;
                wheels[i].wheel_flags = XIAOHU_WHEEL_HAS_STEER | XIAOHU_WHEEL_HAS_SPIN;
            } else if (e.kind == XIAOHU_ACTOR_PED) {
                appearances[i].appear_flags = XIAOHU_APPEAR_HAS_PED_OUTFIT;
            }
            if (i < rigs.size() && i < peds) {
                e.bone_offset = std::uint32_t(bones.size());
                e.bone_count = rigs[i];
                layouts[i] = 0xB0E5ull + rigs[i];
                bones.resize(bones.size() + rigs[i]);
            }
        }
        snap.size = sizeof(snap);
        snap.flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                     XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS | XIAOHU_SNAPSHOT_HAS_APPEARANCE |
                     XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT | XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS;
        snap.entity_count = count;
        snap.entities = entities.data();
        snap.bone_count = std::uint32_t(bones.size());
        snap.bones = bones.empty() ? nullptr : bones.data();
        snap.entity_bone_layouts = layouts.data();
        snap.appearance_count = count;
        snap.appearances = appearances.data();
        snap.vehicle_paints = paints.data();
        snap.vehicle_wheels = wheels.data();
        const int32_t date[8]{2026, 5, 12, 2, 14, 30, 0, 0};
        for (int i = 0; i < 8; ++i) snap.calendar[i] = date[i];
        snap.weather_from = snap.weather_to = 7;
    }

    // Everybody walks or drives; one joint in five is a rigid follower that stands still.
    const XiaohuSceneSnapshot& at(std::uint64_t epoch, std::uint64_t tick, std::uint64_t time_us) {
        const float t = float(double(time_us) * 1e-6);
        for (unsigned i = 0; i < entities.size(); ++i) {
            auto& e = entities[i];
            const float a = float(i) * 0.7f;
            const float speed = e.kind == XIAOHU_ACTOR_PED ? 1.4f : e.kind == XIAOHU_ACTOR_VEHICLE ? 12.f : 0.f;
            e.stable_id = id_base + i;
            e.transform.pos[0] = 100.f + 3.f * float(i % 12) + std::cos(a) * 20.f * std::sin(t * speed / 20.f);
            e.transform.pos[1] = 50.f + 3.f * float(i / 12) + std::sin(a) * 20.f * std::sin(t * speed / 20.f);
            e.transform.pos[2] = 12.f;
            for (unsigned b = 0; b < e.bone_count; ++b) {
                auto& q = bones[e.bone_offset + b];
                const float swing = b % 5 ? 0.35f * std::sin(t * 6.f + a + float(b) * 0.05f) : 0.f;
                const float axis = float(b % 3);
                const float s = std::sin(swing * .5f), c = std::cos(swing * .5f);
                q.quat[0] = axis == 0.f ? s : 0.f;
                q.quat[1] = axis == 1.f ? s : 0.f;
                q.quat[2] = axis == 2.f ? s : 0.f;
                q.quat[3] = c;
                q.trans[0] = 0.002f * float(b % 200) + 0.03f * s;
                q.trans[1] = 0.01f * float(b % 7);
                q.trans[2] = 0.001f * float(b % 900) + 0.02f * s;
                q.scale[0] = q.scale[1] = q.scale[2] = 1.f;
            }
            for (unsigned w = 0; w < wheels[i].wheel_count; ++w)
                wheels[i].spin_rad[w] = std::fmod(t * 30.f + float(w), 6.2831f);
        }
        snap.session_epoch = epoch;
        snap.tick_id = tick;
        snap.timestamp_ns = time_us * 1000;
        return snap;
    }
};
// The measured street scene: 136 actors, 24 of them with skeletons.
inline SceneFixture street() {
    std::vector<unsigned> rigs{817};
    while (rigs.size() < 8) rigs.push_back(420);
    while (rigs.size() < 24) rigs.push_back(150);
    return SceneFixture(40, 48, 48, rigs);
}
// Everything at the host's caps: 16,384 joints a sample.
inline SceneFixture crowd() {
    std::vector<unsigned> rigs(20, 817);
    return SceneFixture(80, 100, 64, rigs);
}
} // namespace replay::bench
