// SPDX-License-Identifier: GPL-3.0-only
#include "controller/recorded_targets.hpp"
#include "replay/bone_space.hpp"
#include "replay/bone_targets.hpp"
#include "replay/clip_format.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/v4_scene_host.hpp"
#include "replay_editor/markers.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <vector>

using namespace replay;
using namespace replay::tracks;
using namespace replay::scene;
namespace fs = std::filesystem;

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::array<float, 4> quat_axis_angle(float ax, float ay, float az, float rad) {
    const float len = std::sqrt(ax * ax + ay * ay + az * az);
    if (len < 1e-7f) return {0.f, 0.f, 0.f, 1.f};
    const float s = std::sin(rad * 0.5f) / len;
    const float c = std::cos(rad * 0.5f);
    return {ax * s, ay * s, az * s, c};
}

float quat_angle_deg(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    const float dot = std::clamp(
        std::fabs(a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3]), 0.0f, 1.0f);
    return 2.0f * std::acos(dot) * (180.0f / kPi);
}

float vec3_dist(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

Transform make_yaw_transform(float yaw_rad, float x, float y, float z) {
    const float c = std::cos(yaw_rad);
    const float s = std::sin(yaw_rad);
    Transform t{};
    // Row-vector Z rotation matching bone_space convention.
    t.axes = {{
        { c,  s, 0.f},
        {-s,  c, 0.f},
        {0.f, 0.f, 1.f}
    }};
    t.position = {x, y, z};
    return t;
}

// Deterministic humanoid walking-cycle bone generator.
// Produces realistic humanoid Bank 2 (object-space) bones for M bones (default 100),
// and optionally dual-bank [Bank1(M) | Root(1) | Bank2(M)] matching re-pose-host.md.
// Indices in Bank 2:
//   0 = Pelvis (z ~ 0.92 + bob)
//   1 = Spine  (z ~ 1.25 + bob, torso counter-twist)
//   2 = Head   (z ~ 1.72 + bob, head yaw + subtle pitch)
//   3 = Left Hand  (x ~ -0.38, y swings with walk stride, z ~ 0.98)
//   4 = Right Hand (x ~ +0.38, y swings opposite stride, z ~ 0.98)
//   5..29 = upper/lower limbs, shoulders, neck, thighs, calves, feet (animated)
//   30..M-1 = fine facial/finger/accessory bones (slow or static rest pose, as in retail rigs)
std::vector<BoneQts> make_walking_bones(std::size_t m, float time_s, float phase_offset,
                                        bool dual_bank, bool include_signed_scale = false) {
    const float cycle = 2.0f * kPi * 1.6f * time_s + phase_offset; // 1.6 Hz stride
    const float bob = 0.045f * std::sin(2.0f * cycle);
    const float sway = 0.025f * std::sin(cycle);

    std::vector<BoneQts> bank2(m);
    std::vector<BoneQts> bank1(m);

    for (std::size_t i = 0; i < m; ++i) {
        BoneQts b2{};
        BoneQts b1{};
        if (i == 0) { // Pelvis
            b2.quat = quat_axis_angle(0.f, 0.f, 1.f, 0.08f * std::sin(cycle));
            b2.trans = {sway, 0.0f, 0.92f + bob};
            b1.quat = b2.quat;
            b1.trans = {0.0f, 0.0f, 0.92f};
        } else if (i == 1) { // Spine
            b2.quat = quat_axis_angle(0.f, 0.f, 1.f, -0.10f * std::sin(cycle));
            b2.trans = {sway * 0.7f, 0.01f, 1.26f + bob};
            b1.quat = quat_axis_angle(0.f, 0.f, 1.f, -0.18f * std::sin(cycle));
            b1.trans = {0.0f, 0.01f, 0.34f};
        } else if (i == 2) { // Head
            const float head_yaw = 0.35f * std::sin(0.5f * time_s + phase_offset);
            const float head_pitch = 0.12f * std::cos(cycle);
            const auto qy = quat_axis_angle(0.f, 0.f, 1.f, head_yaw);
            const auto qp = quat_axis_angle(1.f, 0.f, 0.f, head_pitch);
            const bone_space::Rotation ry{qy[0], qy[1], qy[2], qy[3]};
            const bone_space::Rotation rp{qp[0], qp[1], qp[2], qp[3]};
            const auto r = bone_space::product(ry, rp);
            b2.quat = {float(r.x), float(r.y), float(r.z), float(r.w)};
            b2.trans = {sway * 0.4f, 0.02f, 1.72f + bob};
            b1.quat = b2.quat;
            b1.trans = {0.0f, 0.01f, 0.46f};
        } else if (i == 3) { // Left Hand
            const float swing = 0.28f * std::sin(cycle);
            b2.quat = quat_axis_angle(1.f, 0.f, 0.f, 0.45f * std::sin(cycle));
            b2.trans = {-0.38f, swing, 0.96f + 0.05f * std::cos(cycle)};
            b1.quat = b2.quat;
            b1.trans = {-0.18f, 0.0f, -0.26f};
        } else if (i == 4) { // Right Hand
            const float swing = -0.28f * std::sin(cycle);
            b2.quat = quat_axis_angle(1.f, 0.f, 0.f, -0.45f * std::sin(cycle));
            b2.trans = {+0.38f, swing, 0.96f - 0.05f * std::cos(cycle)};
            b1.quat = b2.quat;
            b1.trans = {+0.18f, 0.0f, -0.26f};
        } else if (i < 30) { // Major limbs (upper arms, forearms, thighs, calves, feet, torso)
            const float sign = (i % 2 == 0) ? 1.0f : -1.0f;
            const float amp = 0.25f + 0.01f * float(i % 7);
            b2.quat = quat_axis_angle(1.f, 0.15f * sign, 0.f, amp * std::sin(cycle + float(i) * 0.2f));
            const float z = 0.10f + 1.35f * (float(i - 5) / 25.0f) + 0.5f * bob;
            const float x = sign * (0.12f + 0.04f * float(i % 4));
            const float y = 0.16f * sign * std::sin(cycle + float(i) * 0.15f);
            b2.trans = {x, y, z};
            b1.quat = b2.quat;
            b1.trans = {0.05f * sign, 0.0f, 0.18f};
        } else { // Secondary bones (fingers/face/cloth): stationary rest pose in local space, bobbing minimally or fixed
            const float sign = (i % 2 == 0) ? 1.0f : -1.0f;
            b2.quat = quat_axis_angle(0.f, 0.f, 1.f, 0.02f * float(i % 5));
            b2.trans = {sign * 0.08f, 0.05f, 1.15f + 0.005f * float(i % 10)};
            b1.quat = b2.quat;
            b1.trans = {0.01f * sign, 0.02f, 0.01f};
        }
        b2.scale = {1.0f, 1.0f, 1.0f};
        b1.scale = {1.0f, 1.0f, 1.0f};
        if (include_signed_scale && i == 6) {
            b2.scale = {1.0f, -1.0f, 1.0f};
            b1.scale = {1.0f, -1.0f, 1.0f};
        }
        bank2[i] = b2;
        bank1[i] = b1;
    }

    if (!dual_bank) return bank2;
    std::vector<BoneQts> full;
    full.reserve(2 * m + 1);
    full.insert(full.end(), bank1.begin(), bank1.end());
    BoneQts special_root{{0.f, 0.f, 0.f, 1.f}, {0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
    full.push_back(special_root);
    full.insert(full.end(), bank2.begin(), bank2.end());
    return full;
}

// Synthetic v4 host recording scene_apply_frame calls including full bone arrays & pose_flags.
struct SyntheticPoseHost {
    static SyntheticPoseHost* current;

    struct AppliedPose {
        uint64_t puppet_id{};
        uint32_t pose_flags{};
        XiaohuTransform transform{};
        std::vector<XiaohuBoneQts> bones;
    };
    struct AppliedFrame {
        uint64_t lease_id{};
        uint64_t serial{};
        std::vector<AppliedPose> poses;
    };

    XiaohuModApiV4 api{};
    uint64_t valid_epoch{777};
    uint64_t active_lease{};
    uint64_t next_lease{10};
    uint64_t next_puppet{100};
    std::map<uint64_t, bool> live_puppets;
    std::vector<AppliedFrame> applied;

    SyntheticPoseHost() {
        current = this;
        api.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
        api.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
        api.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                 XIAOHU_SCENE_POSE_CAPTURE |
                                 XIAOHU_SCENE_PUPPET_PLAYBACK |
                                 XIAOHU_SCENE_POSE_OVERRIDE |
                                 XIAOHU_SCENE_WORLD_THEATRE;
        api.scene_enter = [](uint64_t epoch, uint32_t, uint64_t* out_lease) -> int32_t {
            auto& h = *current;
            if (!out_lease || h.active_lease || epoch != h.valid_epoch) return 0;
            h.active_lease = ++h.next_lease;
            *out_lease = h.active_lease;
            return 1;
        };
        api.scene_exit = [](uint64_t lease_id) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            h.live_puppets.clear();
            h.active_lease = 0;
            return 1;
        };
        api.puppet_create = [](uint64_t lease_id, const XiaohuPuppetDesc* desc, uint64_t* out_id) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease || !desc || !out_id) return 0;
            const uint64_t pid = ++h.next_puppet;
            h.live_puppets[pid] = true;
            *out_id = pid;
            return 1;
        };
        api.puppet_status = [](uint64_t lease_id, uint64_t pid) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return -1;
            return h.live_puppets.count(pid) ? 1 : -1;
        };
        api.puppet_destroy = [](uint64_t lease_id, uint64_t pid) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            return h.live_puppets.erase(pid) ? 1 : 0;
        };
        api.scene_apply_frame = [](uint64_t lease_id, uint64_t serial,
                                   const XiaohuPuppetPose* poses, uint32_t count,
                                   const int32_t*, uint32_t, uint32_t, float) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            AppliedFrame f{lease_id, serial, {}};
            for (uint32_t i = 0; i < count; ++i) {
                AppliedPose ap{};
                ap.puppet_id = poses[i].puppet_id;
                ap.pose_flags = poses[i].pose_flags;
                ap.transform = poses[i].transform;
                if (poses[i].bone_count && poses[i].bones)
                    ap.bones.assign(poses[i].bones, poses[i].bones + poses[i].bone_count);
                f.poses.push_back(std::move(ap));
            }
            h.applied.push_back(std::move(f));
            return 1;
        };
    }
};
SyntheticPoseHost* SyntheticPoseHost::current = nullptr;

void test_capture_ingest_and_roundtrip(const fs::path& dir) {
    constexpr std::size_t kMapped = 100;
    constexpr uint64_t kPedLayout = 0xA1B2C3D4E5F60718ULL;
    constexpr uint32_t kDualFlags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL |
                                    XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                                    XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;

    // 1. Ingest a 112-byte Stage B3 XiaohuSceneSnapshot with entity_bone_layouts + dual-bank bones.
    SceneCaptureBuffer cap;
    std::vector<TimedFrame> timeline;
    for (int f = 0; f <= 90; ++f) { // 3.0 s at 30 Hz (2 keyframe blocks)
        const float t_s = float(f) / 30.0f;
        const auto p0_bones = make_walking_bones(kMapped, t_s, 0.0f, /*dual_bank=*/true, /*signed_scale=*/true);
        const auto p1_bones = make_walking_bones(kMapped, t_s, 1.3f, /*dual_bank=*/true, /*signed_scale=*/false);

        std::vector<XiaohuBoneQts> flat_bones;
        flat_bones.reserve(p0_bones.size() + p1_bones.size());
        auto push_bones = [&](const std::vector<BoneQts>& src) {
            for (const auto& b : src) {
                XiaohuBoneQts x{};
                std::copy_n(b.quat.begin(), 4, x.quat);
                std::copy_n(b.trans.begin(), 3, x.trans);
                std::copy_n(b.scale.begin(), 3, x.scale);
                flat_bones.push_back(x);
            }
        };
        push_bones(p0_bones);
        push_bones(p1_bones);

        XiaohuEntitySample ents[2]{};
        ents[0].stable_id = 1001;
        ents[0].model_hash = 0x1111222233334444ULL;
        ents[0].kind = XIAOHU_ACTOR_PED;
        ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        ents[0].seat_or_slot = -3;
        ents[0].bone_count = static_cast<uint32_t>(p0_bones.size());
        ents[0].bone_offset = 0;
        const auto xf0 = make_yaw_transform(0.2f * t_s, 1.2f * t_s, 0.5f * t_s, 0.0f);
        for (int r = 0; r < 3; ++r) std::copy_n(xf0.axes[r].begin(), 3, ents[0].transform.axes[r]);
        std::copy_n(xf0.position.begin(), 3, ents[0].transform.pos);

        ents[1].stable_id = 1002;
        ents[1].model_hash = 0x5555666677778888ULL;
        ents[1].kind = XIAOHU_ACTOR_PED;
        ents[1].seat_or_slot = -3;
        ents[1].bone_count = static_cast<uint32_t>(p1_bones.size());
        ents[1].bone_offset = static_cast<uint32_t>(p0_bones.size());
        const auto xf1 = make_yaw_transform(-0.15f * t_s, 4.0f + 0.8f * t_s, -2.0f, 0.0f);
        for (int r = 0; r < 3; ++r) std::copy_n(xf1.axes[r].begin(), 3, ents[1].transform.axes[r]);
        std::copy_n(xf1.position.begin(), 3, ents[1].transform.pos);

        const uint64_t layouts[2] = {kPedLayout, kPedLayout};
        XiaohuSceneSnapshot snap{};
        snap.size = sizeof(XiaohuSceneSnapshot);
        snap.flags = kDualFlags;
        snap.session_epoch = 777;
        snap.tick_id = uint64_t(f + 1);
        snap.timestamp_ns = uint64_t(f) * 33333333ULL;
        snap.entity_count = 2;
        snap.entities = ents;
        snap.bone_count = static_cast<uint32_t>(flat_bones.size());
        snap.bones = flat_bones.data();
        snap.entity_bone_layouts = layouts;

        cap.ingest(snap);
        Frame captured{};
        assert(cap.latest(777, captured));
        assert(captured.characters && captured.characters->size() == 2);
        assert(captured.characters->at(0).bone_layout_id == kPedLayout);
        assert(captured.characters->at(0).qts_bones.size() == 2 * kMapped + 1);

        // Verify per-frame ETRK v3 encode/decode round-trip on frame 15
        if (f == 15) {
            std::vector<uint8_t> pkt(32768);
            size_t used = 0;
            assert(encode_v3(captured, pkt.data(), pkt.size(), used));
            assert(used > 0);
            Frame decoded{};
            assert(decode(pkt.data(), used, decoded));
            assert(decoded.characters->size() == 2);
            assert(decoded.characters->at(0).bone_layout_id == kPedLayout);
            assert(decoded.characters->at(0).qts_bones.size() == 2 * kMapped + 1);
            // Signed scale bone preserved losslessly
            assert(decoded.characters->at(0).qts_bones[6].scale[1] == -1.0f);
            assert(decoded.characters->at(0).qts_bones[kMapped + 1 + 6].scale[1] == -1.0f);
        }

        timeline.push_back({uint64_t(std::llround(double(f) * 1e6 / 30.0)), std::move(captured)});
    }

    // Also verify legacy 104-byte snapshot (without entity_bone_layouts) still ingests cleanly.
    {
        XiaohuEntitySample ent{};
        ent.stable_id = 9999;
        ent.model_hash = 0x9999ULL;
        ent.kind = XIAOHU_ACTOR_PED;
        ent.seat_or_slot = -3;
        ent.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {0,0,0}};
        XiaohuSceneSnapshot legacy_snap{};
        legacy_snap.size = offsetof(XiaohuSceneSnapshot, entity_bone_layouts); // 104 B
        legacy_snap.session_epoch = 888;
        legacy_snap.entity_count = 1;
        legacy_snap.entities = &ent;
        cap.ingest(legacy_snap);
        Frame out{};
        assert(cap.latest(888, out) && out.characters->size() == 1);
    }

    // 2. Build ETRK v3 track, save to .vclip, reload, and measure exact per-bone round-trip error.
    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(timeline, etrk, assets, 2000));
    assert(etrk.tag == scene_track_tag && etrk.version == scene_track_version);

    format::Clip clip{3000, {etrk}, assets};
    const auto clip_path = dir / L"walking_v3.vclip";
    std::string err;
    assert(format::save(clip_path, clip, err));

    format::Clip loaded;
    assert(format::load(clip_path, loaded, err));
    assert(SceneTrack::has_scene_track(loaded));

    SceneTrack track;
    assert(SceneTrack::parse(loaded, track));
    assert(track.version() == scene_track_version);
    assert(track.block_count() == 2);
    assert(track.frame_count() == timeline.size());
    auto layout = track.find_bone_layout(kPedLayout);
    assert(layout.has_value());
    assert(layout->mapped_count == kMapped);
    assert(layout->head_index == 2);
    assert(layout->spine_index == 1);
    assert(layout->pelvis_index == 0);
    assert(layout->hand_l_index == 3);
    assert(layout->hand_r_index == 4);

    float max_quat_err_deg = 0.0f;
    float max_trans_err_m = 0.0f;
    float max_scale_err = 0.0f;
    for (size_t fi = 0; fi < timeline.size(); ++fi) {
        Frame sampled{};
        assert(track.sample_at(timeline[fi].time_us, sampled));
        assert(sampled.characters->size() == 2);
        for (size_t ci = 0; ci < 2; ++ci) {
            const auto& orig = timeline[fi].frame.characters->at(ci);
            const auto& dec = sampled.characters->at(ci);
            assert(dec.bone_layout_id == kPedLayout);
            assert(dec.qts_bones.size() == orig.qts_bones.size());
            for (size_t bi = 0; bi < orig.qts_bones.size(); ++bi) {
                max_quat_err_deg = std::max(max_quat_err_deg,
                    quat_angle_deg(orig.qts_bones[bi].quat, dec.qts_bones[bi].quat));
                max_trans_err_m = std::max(max_trans_err_m,
                    vec3_dist(orig.qts_bones[bi].trans, dec.qts_bones[bi].trans));
                for (unsigned k = 0; k < 3; ++k) {
                    max_scale_err = std::max(max_scale_err,
                        std::fabs(orig.qts_bones[bi].scale[k] - dec.qts_bones[bi].scale[k]));
                }
            }
        }
    }
    std::cout << "Round-trip max bone error: quat=" << std::fixed << std::setprecision(4)
              << max_quat_err_deg << " deg, trans=" << std::setprecision(6)
              << max_trans_err_m << " m, scale=" << max_scale_err << "\n";
    // Stated tolerances: rotation <= 0.10 deg, translation <= 0.0005 m (0.5 mm), scale == 0.0 (exact).
    assert(max_quat_err_deg <= 0.10f);
    assert(max_trans_err_m <= 0.0005f);
    assert(max_scale_err <= 1e-6f);

    // 3. Verify legacy ETRK v2 clip reader still opens old v2 clips cleanly!
    format::Track etrk_v2;
    std::vector<format::AssetEntry> assets_v2;
    assert(build_scene_track_v2(timeline, etrk_v2, assets_v2, 2000));
    assert(etrk_v2.version == scene_track_version_v2);
    format::Clip v2_clip{3000, {etrk_v2}, assets_v2};
    SceneTrack parsed_v2;
    assert(SceneTrack::has_scene_track(v2_clip));
    assert(SceneTrack::parse(v2_clip, parsed_v2));
    assert(parsed_v2.version() == 2);
    Frame v2_sample{};
    assert(parsed_v2.sample_at(1500000ULL, v2_sample));
    assert(v2_sample.characters->size() == 2 && v2_sample.characters->at(0).qts_bones.size() == 2 * kMapped + 1);
}

void test_compression_budget_player_plus_8_peds() {
    // Player + 8 peds = 9 peds, 30 Hz, 60 seconds = 1800 frames, M = 100 bones/ped.
    // Measure BOTH accum-only (100 bones/ped) and dual-bank (201 bones/ped matching re-pose-host.md).
    constexpr int kPeds = 9;
    constexpr int kHz = 30;
    constexpr int kSeconds = 60;
    constexpr int kFrames = kHz * kSeconds;
    constexpr std::size_t kMapped = 100;
    constexpr double kMiB = 1024.0 * 1024.0;
    constexpr double kMB = 1e6;

    auto run_benchmark = [&](bool dual_bank, const char* label) {
        const std::size_t entries_per_ped = dual_bank ? (2 * kMapped + 1) : kMapped;
        const uint32_t flags = dual_bank
            ? (XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS)
            : (XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS);
        const uint64_t layout_id = dual_bank ? 0xD001BA4C00000100ULL : 0xACC0000000000100ULL;

        std::vector<TimedFrame> frames;
        frames.reserve(kFrames);
        for (int f = 0; f < kFrames; ++f) {
            const float t_s = float(f) / float(kHz);
            TimedFrame tf{};
            tf.time_us = static_cast<uint64_t>(std::llround(double(f) * 1e6 / double(kHz)));
            tf.frame.generation = 500;
            tf.frame.tick_id = uint64_t(f + 1);
            tf.frame.scene_flags = flags;
            tf.frame.has_v2_scene = true;
            auto& chars = tf.frame.characters.emplace();
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            chars.reserve(kPeds);
            for (int p = 0; p < kPeds; ++p) {
                Character c{};
                c.stable_id = uint64_t(100 + p);
                c.model_hash = 0x100000ULL + uint64_t(p);
                c.entity_flags = (p == 0) ? XIAOHU_ENTITY_IS_LOCAL_PLAYER : 0u;
                c.transform = make_yaw_transform(0.1f * t_s + float(p) * 0.4f,
                    float(p) * 2.5f + 1.1f * t_s, float(p % 3) * 1.5f, 0.0f);
                c.bone_layout_id = layout_id;
                c.qts_bones = make_walking_bones(kMapped, t_s, float(p) * 0.7f, dual_bank);
                chars.push_back(std::move(c));
            }
            frames.push_back(std::move(tf));
        }

        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(build_scene_track(frames, etrk, assets, 2000));

        const double raw_qts48_bytes = double(kFrames) * double(kPeds) * double(entries_per_ped) * 48.0;
        const double raw_qts40_bytes = double(kFrames) * double(kPeds) * double(entries_per_ped) * 40.0;
        const double compressed_bytes = double(etrk.payload.size());
        const double compressed_mb = compressed_bytes / kMB;
        const double compressed_mib = compressed_bytes / kMiB;
        const double ratio_vs_48 = raw_qts48_bytes / compressed_bytes;
        const double ratio_vs_40 = raw_qts40_bytes / compressed_bytes;

        std::cout << "[Compression " << label << "] 9 peds x " << entries_per_ped
                  << " bones @ 30 Hz x 60 s: "
                  << etrk.payload.size() << " B/min ("
                  << std::fixed << std::setprecision(2)
                  << compressed_mb << " MB/min, " << compressed_mib << " MiB/min) | "
                  << "raw 48B=" << (raw_qts48_bytes / kMB) << " MB/min (ratio " << ratio_vs_48 << "x) | "
                  << "raw 40B=" << (raw_qts40_bytes / kMB) << " MB/min (ratio " << ratio_vs_40 << "x)\n";

        // Requirement: stay under ~30 MB per minute for player + 8 peds at 30 Hz.
        assert(compressed_mb < 30.0);
        assert(ratio_vs_48 > 3.0);

        // Sanity-verify random seek into middle and end of the 60-second track.
        SceneTrack parsed;
        assert(SceneTrack::parse_payload(etrk.payload, parsed));
        assert(parsed.block_count() == 30);
        Frame mid{};
        assert(parsed.sample_at(30500000ULL, mid));
        assert(mid.characters->size() == kPeds);
        assert(mid.characters->at(0).qts_bones.size() == entries_per_ped);
    };

    run_benchmark(/*dual_bank=*/false, "accum-only 100");
    run_benchmark(/*dual_bank=*/true,  "dual-bank 201");

    // Also measure worst-case where ALL 128 bones animate in both rotation and translation on every frame!
    {
        constexpr std::size_t kWorstM = 128;
        std::vector<TimedFrame> worst_frames;
        worst_frames.reserve(kFrames);
        for (int f = 0; f < kFrames; ++f) {
            const float t_s = float(f) / float(kHz);
            TimedFrame tf{};
            tf.time_us = static_cast<uint64_t>(std::llround(double(f) * 1e6 / double(kHz)));
            tf.frame.generation = 501;
            tf.frame.tick_id = uint64_t(f + 1);
            tf.frame.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
            tf.frame.has_v2_scene = true;
            auto& chars = tf.frame.characters.emplace();
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            chars.reserve(kPeds);
            for (int p = 0; p < kPeds; ++p) {
                Character c{};
                c.stable_id = uint64_t(200 + p);
                c.model_hash = 0x200000ULL + uint64_t(p);
                c.entity_flags = (p == 0) ? XIAOHU_ENTITY_IS_LOCAL_PLAYER : 0u;
                c.transform = make_yaw_transform(0.1f * t_s, float(p) * 2.0f + t_s, 0.0f, 0.0f);
                c.bone_layout_id = 0x1280000000000080ULL;
                c.qts_bones.resize(kWorstM);
                for (std::size_t b = 0; b < kWorstM; ++b) {
                    const float ph = 2.0f * kPi * 1.5f * t_s + float(p) * 0.5f + float(b) * 0.11f;
                    c.qts_bones[b].quat = quat_axis_angle(0.3f, 0.2f, 0.9f, 0.35f * std::sin(ph));
                    c.qts_bones[b].trans = {
                        0.2f * std::cos(float(b)) + 0.03f * std::sin(ph),
                        0.15f * std::sin(ph),
                        0.1f + 1.6f * (float(b) / float(kWorstM)) + 0.04f * std::cos(ph)
                    };
                    c.qts_bones[b].scale = {1.0f, 1.0f, 1.0f};
                }
                chars.push_back(std::move(c));
            }
            worst_frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(build_scene_track(worst_frames, etrk, assets, 2000));
        const double raw48 = double(kFrames) * double(kPeds) * double(kWorstM) * 48.0;
        const double comp_mb = double(etrk.payload.size()) / kMB;
        std::cout << "[Compression worst-case 128 all-moving] 9 peds x 128 bones @ 30 Hz x 60 s: "
                  << etrk.payload.size() << " B/min (" << std::fixed << std::setprecision(2)
                  << comp_mb << " MB/min) | raw 48B=" << (raw48 / kMB)
                  << " MB/min (ratio " << (raw48 / double(etrk.payload.size())) << "x)\n";
        assert(comp_mb < 30.0);
    }
}

void test_playback_seek_equals_play_and_cuts() {
    constexpr std::size_t kMapped = 32;
    constexpr uint64_t kLayoutA = 0xAAA1000000000020ULL;
    constexpr uint64_t kLayoutB = 0xBBB2000000000020ULL;

    // 5.0 s at 30 Hz (151 frames => 3 keyframe blocks):
    // - Ped 1 (player): continuous walking cycle, dual-bank bones
    // - Ped 2: spawns at t = 1.0 s (frame 30), teleports +40 m at t = 2.5 s (frame 75),
    //          changes bone layout at t = 3.5 s (frame 105)
    std::vector<TimedFrame> timeline;
    for (int f = 0; f <= 150; ++f) {
        const float t_s = float(f) / 30.0f;
        TimedFrame tf{};
        tf.time_us = static_cast<uint64_t>(std::llround(double(f) * 1e6 / 30.0));
        tf.frame.generation = 777;
        tf.frame.tick_id = uint64_t(f + 1);
        tf.frame.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                               XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
        tf.frame.has_v2_scene = true;
        auto& chars = tf.frame.characters.emplace();
        tf.frame.vehicles.emplace();
        tf.frame.props.emplace();

        Character p1{};
        p1.stable_id = 1;
        p1.model_hash = 0x1001;
        p1.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        p1.transform = make_yaw_transform(0.3f * t_s, 1.5f * t_s, 0.0f, 0.0f);
        p1.bone_layout_id = kLayoutA;
        p1.qts_bones = make_walking_bones(kMapped, t_s, 0.0f, /*dual_bank=*/true);
        chars.push_back(std::move(p1));

        if (f >= 30) {
            Character p2{};
            p2.stable_id = 2;
            p2.model_hash = 0x1002;
            const float x = (f < 75) ? (5.0f + 0.5f * t_s) : (45.0f + 0.5f * t_s);
            p2.transform = make_yaw_transform(0.0f, x, 2.0f, 0.0f);
            p2.bone_layout_id = (f < 105) ? kLayoutA : kLayoutB;
            p2.qts_bones = make_walking_bones(kMapped, t_s, (f < 105) ? 0.5f : 2.1f, /*dual_bank=*/true);
            chars.push_back(std::move(p2));
        }
        timeline.push_back(std::move(tf));
    }

    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(timeline, etrk, assets, 2000));
    SceneTrack track;
    assert(SceneTrack::parse_payload(etrk.payload, track));

    // Verify teleport cut at t = 2.4833 s (between frame 74 and frame 75)
    {
        Frame tele{};
        bool cut = false;
        const uint64_t t_mid = (timeline[74].time_us + timeline[75].time_us) / 2;
        assert(track.sample_at(t_mid, tele, &cut));
        assert(cut);
        assert(tele.characters->size() == 2);
        // Ped 2 snapped to pre-teleport x (~6.23), NOT midpoint (~26.2)!
        assert(tele.characters->at(1).transform.position[0] < 10.0f);
    }

    // Verify spawn cut: absent before frame 30, snapped cleanly at frame 30
    {
        Frame before_spawn{}, at_spawn{};
        assert(track.sample_at(timeline[29].time_us + 15000ULL, before_spawn));
        assert(before_spawn.characters->size() == 1);
        assert(track.sample_at(timeline[30].time_us, at_spawn));
        assert(at_spawn.characters->size() == 2);
    }

    // Verify layout mismatch cut between frame 104 (kLayoutA) and frame 105 (kLayoutB)
    {
        Frame layout_mid{};
        bool cut = false;
        const uint64_t t_mid = (timeline[104].time_us + timeline[105].time_us) / 2;
        assert(track.sample_at(t_mid, layout_mid, &cut));
        assert(cut);
        assert(layout_mid.characters->at(1).bone_layout_id == kLayoutA);
    }

    // Exercise V4SceneHost playback at 5%, 100%, 200% speed + backward scrub + random seek,
    // verifying scene_apply_frame receives poses[].bones and seek == play bit-for-bit per bone!
    SyntheticPoseHost host;
    V4SceneHost scene_host(&host.api);
    const auto lease = scene_host.acquire(777);
    assert(lease != 0);

    // 1. Forward playback at 5% speed (0.05x -> 1.667 ms steps), 100%, and 200% speed
    std::vector<uint64_t> query_times;
    for (int i = 0; i < 6; ++i) query_times.push_back(uint64_t(100000ULL + i * 1667ULL)); // 5% slow-mo sub-frames
    for (int i = 0; i < 6; ++i) query_times.push_back(uint64_t(1200000ULL + i * 33333ULL)); // 100%
    for (int i = 0; i < 6; ++i) query_times.push_back(uint64_t(3100000ULL + i * 66667ULL)); // 200%
    query_times.push_back(1990000ULL); // Across 2s keyframe block boundary
    query_times.push_back(2010000ULL);
    query_times.push_back(4850000ULL);

    std::vector<SyntheticPoseHost::AppliedFrame> play_applied;
    for (uint64_t t_us : query_times) {
        Frame f{};
        bool cut = false;
        assert(track.sample_at(t_us, f, &cut));
        assert(scene_host.step_interactive(f, t_us, cut) == V4SceneHost::StepResult::ready);
        assert(!host.applied.empty());
        const auto& app = host.applied.back();
        assert(!app.poses.empty());
        assert(app.poses[0].bones.size() == 2 * kMapped + 1);
        assert((app.poses[0].pose_flags & 0xFFFFu) == XIAOHU_PUPPET_POSE_BONES_DUAL_BANK);
        play_applied.push_back(app);
    }

    // The clip's own time goes with each frame: a jump first, then 5% steps with nothing lost.
    assert(play_applied[0].poses[0].pose_flags >> XIAOHU_PUPPET_POSE_STEP_SHIFT == XIAOHU_PUPPET_POSE_STEP_JUMP);
    std::uint32_t told_units = 0;
    for (int i = 1; i < 6; ++i) told_units += (play_applied[i].poses[0].pose_flags >> XIAOHU_PUPPET_POSE_STEP_SHIFT) - 1;
    assert(told_units == 5 * 1667 / 100);
    assert(play_applied[6].poses[0].pose_flags >> XIAOHU_PUPPET_POSE_STEP_SHIFT == XIAOHU_PUPPET_POSE_STEP_JUMP);

    // 2. Backward scrub + random seek to the exact same timestamps (reverse order):
    //    must match play_applied BIT-FOR-BIT on every bone!
    float max_seek_vs_play_quat = 0.0f;
    float max_seek_vs_play_trans = 0.0f;
    float max_seek_vs_play_scale = 0.0f;
    for (size_t ri = query_times.size(); ri > 0; --ri) {
        const size_t idx = ri - 1;
        Frame f{};
        bool cut = false;
        assert(track.sample_at(query_times[idx], f, &cut));
        assert(scene_host.step_interactive(f, query_times[idx], /*discontinuity=*/true) == V4SceneHost::StepResult::ready);
        const auto& seek_app = host.applied.back();
        const auto& play_app = play_applied[idx];
        assert(seek_app.poses.size() == play_app.poses.size());
        for (size_t pi = 0; pi < seek_app.poses.size(); ++pi) {
            const auto& sb = seek_app.poses[pi].bones;
            const auto& pb = play_app.poses[pi].bones;
            assert(sb.size() == pb.size());
            for (size_t bi = 0; bi < sb.size(); ++bi) {
                for (int k = 0; k < 4; ++k)
                    max_seek_vs_play_quat = std::max(max_seek_vs_play_quat, std::fabs(sb[bi].quat[k] - pb[bi].quat[k]));
                for (int k = 0; k < 3; ++k) {
                    max_seek_vs_play_trans = std::max(max_seek_vs_play_trans, std::fabs(sb[bi].trans[k] - pb[bi].trans[k]));
                    max_seek_vs_play_scale = std::max(max_seek_vs_play_scale, std::fabs(sb[bi].scale[k] - pb[bi].scale[k]));
                }
            }
        }
    }
    std::cout << "Seek == play max diff per bone: quat=" << max_seek_vs_play_quat
              << ", trans=" << max_seek_vs_play_trans
              << ", scale=" << max_seek_vs_play_scale << " (tolerance 0.0)\n";
    assert(max_seek_vs_play_quat == 0.0f);
    assert(max_seek_vs_play_trans == 0.0f);
    assert(max_seek_vs_play_scale == 0.0f);

    scene_host.end(lease);
    assert(host.active_lease == 0 && host.live_puppets.empty());
}

void test_bone_camera_targeting_head_spine_hand() {
    constexpr std::size_t kMapped = 32;
    constexpr uint64_t kPedLayout = 0xCAFE000000000020ULL;
    std::vector<TimedFrame> timeline;
    for (int f = 0; f <= 90; ++f) {
        const float t_s = float(f) / 30.0f;
        TimedFrame tf{};
        tf.time_us = static_cast<uint64_t>(std::llround(double(f) * 1e6 / 30.0));
        tf.frame.generation = 909;
        tf.frame.tick_id = uint64_t(f + 1);
        tf.frame.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                               XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
        tf.frame.has_v2_scene = true;
        auto& chars = tf.frame.characters.emplace();
        tf.frame.vehicles.emplace();
        tf.frame.props.emplace();

        // Player walking along +X while turning slowly in yaw, with animated head/spine/hands.
        Character player{};
        player.stable_id = 501;
        player.model_hash = 0x501;
        player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        player.transform = make_yaw_transform(0.4f * t_s, 2.0f + 1.5f * t_s, 1.0f + 0.3f * t_s, 0.2f);
        player.bone_layout_id = kPedLayout;
        player.qts_bones = make_walking_bones(kMapped, t_s, 0.0f, /*dual_bank=*/true);
        chars.push_back(std::move(player));

        // Second ped walking nearby for Look-At spine & hand tests.
        Character ped2{};
        ped2.stable_id = 502;
        ped2.model_hash = 0x502;
        ped2.transform = make_yaw_transform(0.8f, 6.0f, 3.0f + 0.6f * t_s, 0.0f);
        ped2.bone_layout_id = kPedLayout;
        ped2.qts_bones = make_walking_bones(kMapped, t_s, 1.1f, /*dual_bank=*/true);
        chars.push_back(std::move(ped2));

        timeline.push_back(std::move(tf));
    }

    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(timeline, etrk, assets, 2000));
    format::Clip clip{3000, {etrk}, assets};

    // 1. Verify RecordedTargets exposes both actors AND their named bones (Head, Spine, Right Hand, Left Hand, Pelvis).
    controller::RecordedTargets recorded_targets;
    recorded_targets.index(clip);
    replay_editor::ui::Snapshot ui_snap{};
    recorded_targets.sample(clip, 0.5, ui_snap);
    assert(ui_snap.cameraTargets.size() == 2);
    const auto& player_target = ui_snap.cameraTargets[0];
    const auto& ped2_target = ui_snap.cameraTargets[1];
    assert(player_target.entity.name.find("Player") != std::string::npos);
    assert(player_target.bones.size() == 5);
    bool has_head = false, has_spine = false, has_hand_r = false;
    for (const auto& b : player_target.bones) {
        if (b.id == bone_id_head && b.name == "Head") has_head = true;
        if (b.id == bone_id_spine && b.name == "Spine") has_spine = true;
        if (b.id == bone_id_hand_r && b.name == "Right Hand") has_hand_r = true;
    }
    assert(has_head && has_spine && has_hand_r);

    // 2. Attach-camera on Player's Head bone: verify markers::evaluate follows the animated world-space head bone!
    SceneTrack parsed;
    assert(SceneTrack::parse(clip, parsed));

    replay_editor::ui::Marker attach_head{};
    attach_head.id = 1;
    attach_head.seconds = 0.0;
    attach_head.camera = replay_editor::ui::Camera::attached;
    attach_head.attach = {player_target.entity.id, bone_id_head};
    attach_head.fieldOfView = 60.f;
    std::vector<replay_editor::ui::Marker> attach_markers{attach_head};

    float min_head_z = 1e9f, max_head_z = -1e9f;
    float max_pos_err = 0.0f;
    for (int step = 0; step <= 40; ++step) {
        const double t = double(step) * 0.072; // Fractional sub-sample timestamps across 0..2.88 s
        recorded_targets.sample(clip, t, ui_snap);
        auto sample = replay_editor::markers::evaluate(attach_markers, t, recorded_targets.scene());
        assert(sample.has_value());

        // Compute independent ground-truth world head position from sampled frame Bank 2 bone[2]
        Frame sampled_frame{};
        assert(parsed.sample_at(static_cast<uint64_t>(std::llround(t * 1e6)), sampled_frame));
        const auto& pl = sampled_frame.characters->at(0);
        size_t off = 0, m = 0;
        accum_bones_span(pl.qts_bones, sampled_frame.scene_flags, off, m);
        const auto& head_qts = pl.qts_bones[off + 2];
        bone_space::Rows owner_rows{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                owner_rows[r][c] = pl.transform.axes[r][c];
        for (int c = 0; c < 3; ++c) owner_rows[3][c] = pl.transform.position[c];
        const auto expected_pos = bone_space::transform_point(
            owner_rows, {head_qts.trans[0], head_qts.trans[1], head_qts.trans[2]});

        const std::array<float, 3> exp_f{float(expected_pos[0]), float(expected_pos[1]), float(expected_pos[2])};
        const float err = vec3_dist(sample->camera.position, exp_f);
        max_pos_err = std::max(max_pos_err, err);
        min_head_z = std::min(min_head_z, sample->camera.position[2]);
        max_head_z = std::max(max_head_z, sample->camera.position[2]);

        // Must be at head height (~1.92 m = 0.2 root Z + 1.72 head Z), NOT at root Z (0.2 m)!
        assert(sample->camera.position[2] > 1.80f && sample->camera.position[2] < 2.05f);
    }
    // Verify the head bob actually moved the attached camera vertically over the walk cycle!
    assert((max_head_z - min_head_z) > 0.06f);
    assert(max_pos_err < 1e-4f);
    std::cout << "Attach-head camera followed walking head bone: max_pos_err=" << max_pos_err
              << " m, head_z_range=[" << min_head_z << ", " << max_head_z << "]\n";

    // 3. Look-At camera targeting Ped 2's Spine and Right Hand bones: verify camera aim vector points straight at each bone!
    for (uint64_t bone_id : {bone_id_spine, bone_id_hand_r}) {
        replay_editor::ui::Marker look_m{};
        look_m.id = 2;
        look_m.seconds = 0.0;
        look_m.camera = replay_editor::ui::Camera::lookAt;
        look_m.lookAt = {ped2_target.entity.id, bone_id};
        look_m.position[0] = 0.0f;
        look_m.position[1] = 0.0f;
        look_m.position[2] = 1.5f;
        look_m.fieldOfView = 55.f;
        std::vector<replay_editor::ui::Marker> look_markers{look_m};

        for (double t : {0.15, 0.85, 1.73, 2.41}) {
            SceneTrackMarkerContext ctx{&parsed, std::nullopt};
            auto sample = replay_editor::markers::evaluate(look_markers, t, ctx.scene());
            assert(sample.has_value());
            auto target_tf = resolve_scene_track_target(parsed, {ped2_target.entity.id, bone_id}, t);
            assert(target_tf.has_value());

            const float dx = target_tf->position.x - sample->camera.position[0];
            const float dy = target_tf->position.y - sample->camera.position[1];
            const float dz = target_tf->position.z - sample->camera.position[2];
            const float dlen = std::sqrt(dx*dx + dy*dy + dz*dz);
            assert(dlen > 0.5f);
            // Camera forward is -back.
            const float dot = (-sample->camera.back[0] * dx - sample->camera.back[1] * dy - sample->camera.back[2] * dz) / dlen;
            assert(dot > 0.9999f);
        }
    }
    std::cout << "Look-at camera aimed accurately at Spine and Right Hand bones.\n";
}

} // namespace

int main() {
    const auto dir = fs::current_path() / ("v4-pose-test-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir);
    assert(fs::create_directories(dir));
    test_capture_ingest_and_roundtrip(dir);
    test_compression_budget_player_plus_8_peds();
    test_playback_seek_equals_play_and_cuts();
    test_bone_camera_targeting_head_spine_hand();
    fs::remove_all(dir);
    std::cout << "v4 pose tests passed\n";
    return 0;
}
