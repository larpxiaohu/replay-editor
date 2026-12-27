// SPDX-License-Identifier: GPL-3.0-only
#include "replay/clip_format.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/marker_format.hpp"
#include "replay/v4_scene_host.hpp"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <thread>
#include <vector>

using namespace replay;
using namespace replay::tracks;
using namespace replay::scene;
namespace fs = std::filesystem;

namespace {

bool approx(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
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

// Synthetic v4 host for deterministic unit tests (fake puppets, async pending->ready, apply snapshots).
struct SyntheticV4Host {
    static SyntheticV4Host* current;

    struct FakePuppet {
        uint64_t id{};
        XiaohuPuppetDesc desc{};
        int32_t polls_until_ready{};
        int32_t status{0}; // 0=pending, 1=ready, -1=failed
        bool destroyed{};
    };
    struct AppliedFrame {
        uint64_t lease_id{};
        uint64_t sample_serial{};
        std::vector<XiaohuPuppetPose> poses;
        std::vector<std::vector<XiaohuBoneQts>> bones;
        bool has_calendar{};
        std::array<int32_t, 8> calendar{};
        uint32_t weather_from{}, weather_to{};
        float weather_blend{};
    };

    struct AppearanceCall {
        uint64_t lease_id{};
        uint64_t puppet_id{};
        int32_t puppet_status_at_call{};
        XiaohuEntityAppearance appearance{};
    };
    struct PaintExtCall {
        uint64_t lease_id{};
        uint64_t puppet_id{};
        int32_t puppet_status_at_call{};
        XiaohuVehiclePaintExt paint{};
    };

    XiaohuModApiV4 api{};
    uint64_t valid_epoch{42};
    uint64_t active_lease{};
    uint64_t next_lease{100};
    uint64_t next_puppet{1000};
    int32_t default_delay_polls{0};
    bool refuse_enter{};
    bool world_not_ready{};
    bool enforce_real_host_rules{};
    uint64_t fail_create_model_hash{0};
    uint64_t fail_status_model_hash{0};
    uint32_t last_theatre_flags{};
    unsigned enter_calls{}, exit_calls{}, create_calls{}, destroy_calls{};
    std::map<uint64_t, FakePuppet> puppets;
    std::vector<AppliedFrame> applied;
    std::vector<AppearanceCall> appearance_calls;
    std::vector<PaintExtCall> paint_ext_calls;

    SyntheticV4Host() {
        current = this;
        api.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
        api.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
        api.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                 XIAOHU_SCENE_POSE_CAPTURE |
                                 XIAOHU_SCENE_PUPPET_PLAYBACK |
                                 XIAOHU_SCENE_POSE_OVERRIDE |
                                 XIAOHU_SCENE_WORLD_THEATRE;
        api.scene_enter = [](uint64_t epoch, uint32_t flags, uint64_t* out_lease) -> int32_t {
            auto& h = *current;
            ++h.enter_calls;
            if (!out_lease) return XIAOHU_SCENE_ENTER_REFUSED;
            *out_lease = 0;
            if (h.refuse_enter || h.active_lease || epoch != h.valid_epoch)
                return XIAOHU_SCENE_ENTER_REFUSED;
            if (h.world_not_ready)
                return XIAOHU_SCENE_ENTER_NOT_READY;
            h.last_theatre_flags = flags;
            h.active_lease = ++h.next_lease;
            *out_lease = h.active_lease;
            return XIAOHU_SCENE_ENTER_OK;
        };
        api.scene_exit = [](uint64_t lease_id) -> int32_t {
            auto& h = *current;
            ++h.exit_calls;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            for (auto& kv : h.puppets) {
                if (!kv.second.destroyed) {
                    kv.second.destroyed = true;
                    kv.second.status = -1;
                }
            }
            h.active_lease = 0;
            return 1;
        };
        api.puppet_create = [](uint64_t lease_id, const XiaohuPuppetDesc* desc, uint64_t* out_id) -> int32_t {
            auto& h = *current;
            ++h.create_calls;
            if (!out_id) return 0;
            *out_id = 0;
            if (!h.active_lease || lease_id != h.active_lease || !desc || desc->size != sizeof(XiaohuPuppetDesc))
                return 0;
            if (h.enforce_real_host_rules) {
                if (h.live_puppets() >= 64) return 0;
                if (desc->kind == XIAOHU_ACTOR_PROP) {
                    if (!(current->api.scene_capabilities & XIAOHU_SCENE_PROP_PUPPETS) || !desc->model_hash) return 0;
                } else if (desc->kind != XIAOHU_ACTOR_PED && desc->kind != XIAOHU_ACTOR_VEHICLE) return 0;
                if (desc->kind == XIAOHU_ACTOR_VEHICLE && desc->model_hash == 0) return 0;
            }
            if (h.fail_create_model_hash && desc->model_hash == h.fail_create_model_hash)
                return 0;
            FakePuppet p{};
            p.id = ++h.next_puppet;
            p.desc = *desc;
            p.polls_until_ready = h.default_delay_polls;
            p.status = (h.default_delay_polls <= 0) ? 1 : 0;
            if (h.fail_status_model_hash && desc->model_hash == h.fail_status_model_hash && p.polls_until_ready <= 0)
                p.status = -1;
            h.puppets.emplace(p.id, p);
            *out_id = p.id;
            return 1;
        };
        api.puppet_status = [](uint64_t lease_id, uint64_t puppet_id) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return -1;
            auto it = h.puppets.find(puppet_id);
            if (it == h.puppets.end() || it->second.destroyed) return -1;
            if (it->second.status == 0) {
                if (it->second.polls_until_ready > 0) --it->second.polls_until_ready;
                if (it->second.polls_until_ready == 0) {
                    it->second.status = (h.fail_status_model_hash &&
                                         it->second.desc.model_hash == h.fail_status_model_hash) ? -1 : 1;
                }
            }
            return it->second.status;
        };
        api.puppet_destroy = [](uint64_t lease_id, uint64_t puppet_id) -> int32_t {
            auto& h = *current;
            ++h.destroy_calls;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            auto it = h.puppets.find(puppet_id);
            if (it == h.puppets.end() || it->second.destroyed) return 0;
            it->second.destroyed = true;
            it->second.status = -1;
            return 1;
        };
        api.scene_apply_frame = [](uint64_t lease_id, uint64_t sample_serial,
                                   const XiaohuPuppetPose* poses, uint32_t pose_count,
                                   const int32_t* calendar8,
                                   uint32_t wf, uint32_t wt, float wb) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease) return 0;
            AppliedFrame f{};
            f.lease_id = lease_id;
            f.sample_serial = sample_serial;
            f.weather_from = wf;
            f.weather_to = wt;
            f.weather_blend = wb;
            if (calendar8) {
                f.has_calendar = true;
                std::copy_n(calendar8, 8, f.calendar.begin());
            }
            for (uint32_t i = 0; i < pose_count; ++i) {
                f.poses.push_back(poses[i]);
                std::vector<XiaohuBoneQts> b;
                if (poses[i].bone_count && poses[i].bones)
                    b.assign(poses[i].bones, poses[i].bones + poses[i].bone_count);
                f.bones.push_back(std::move(b));
            }
            h.applied.push_back(std::move(f));
            return 1;
        };
        api.puppet_set_appearance = [](uint64_t lease_id, uint64_t puppet_id,
                                       const XiaohuEntityAppearance* app) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease || !app) return 0;
            auto it = h.puppets.find(puppet_id);
            if (it == h.puppets.end() || it->second.destroyed) return 0;
            h.appearance_calls.push_back({lease_id, puppet_id, it->second.status, *app});
            return 1;
        };
        api.puppet_set_vehicle_paint = [](uint64_t lease_id, uint64_t puppet_id,
                                          const XiaohuVehiclePaintExt* paint) -> int32_t {
            auto& h = *current;
            if (!h.active_lease || lease_id != h.active_lease || !paint) return 0;
            auto it = h.puppets.find(puppet_id);
            if (it == h.puppets.end() || it->second.destroyed) return 0;
            h.paint_ext_calls.push_back({lease_id, puppet_id, it->second.status, *paint});
            return 1;
        };
    }

    size_t live_puppets() const {
        size_t n = 0;
        for (const auto& kv : puppets) if (!kv.second.destroyed) ++n;
        return n;
    }
};
SyntheticV4Host* SyntheticV4Host::current = nullptr;

void test_etrk_v2_and_clip_v2_roundtrip(const fs::path& dir) {
    // 1. Build 5.0 seconds of deterministic snapshots at 20 Hz (101 frames) => >= 3 ~2s keyframe blocks.
    //    - Ped (stable_id=101, local player, moving along X + rotating yaw, with 2 QTS bones).
    //    - Vehicle (stable_id=202) spawns at t=1.0 s (frame 20), seated ped at t=2.0 s, despawns at t=4.0 s (frame 80).
    //    - Prop (stable_id=303) teleports +50 m at t=3.0 s (frame 60) to test teleport cut.
    std::vector<TimedFrame> timeline;
    for (int i = 0; i <= 100; ++i) {
        TimedFrame tf{};
        tf.time_us = uint64_t(i) * 50000ULL; // 50 ms step => 0..5.0 s
        auto& f = tf.frame;
        f.generation = 77;
        f.tick_id = uint64_t(i + 1);
        f.scene_flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM;
        f.has_v2_scene = true;
        f.world.clock = world::Clock{1, 15, 11, 2026, 14, 30, i / 20, (i % 20) * 50};
        f.weather_from = 0x1111;
        f.weather_to = 0x2222;
        f.weather_blend = float(i) / 100.0f;

        auto& chars = f.characters.emplace();
        auto& vehs = f.vehicles.emplace();
        auto& props = f.props.emplace();

        // Ped 101: linear walk x = 0..10 m, yaw = 0..pi/2
        Character ped{};
        ped.stable_id = 101;
        ped.model_hash = 0xDEADBEEF101ULL;
        ped.outfit = 55u;
        ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
        ped.transform = make_yaw_transform(float(i) * 0.015f, float(i) * 0.1f, 2.0f, 0.5f);
        if (i >= 40 && i < 80) {
            ped.parent_id = 202;
            ped.seat_or_slot = -1; // driver seat
        }
        BoneQts b0{{0.f, 0.f, 0.f, 1.f}, {0.f, 0.f, 1.0f + float(i) * 0.01f}, {1.f, 1.f, 1.f}};
        BoneQts b1{{0.f, 0.f, std::sin(float(i) * 0.01f), std::cos(float(i) * 0.01f)}, {0.2f, 0.f, 0.5f}, {1.f, -1.f, 1.f}};
        ped.qts_bones = {b0, b1};
        chars.push_back(std::move(ped));

        // Vehicle 202: created at frame 20, deleted at frame 80
        if (i >= 20 && i < 80) {
            Vehicle v{};
            v.stable_id = 202;
            v.model_hash = 0xCAFEBABE202ULL;
            v.lights = uint8_t{0x3};
            v.outfit_or_flags = 0x3;
            v.entity_flags = XIAOHU_ENTITY_HAS_LIGHTS;
            v.transform = make_yaw_transform(0.25f, 5.0f + float(i - 20) * 0.2f, -3.0f, 0.0f);
            vehs.push_back(std::move(v));
        }

        // Prop 303: teleports from x=1 to x=51 between frame 59 and 60
        Prop p{};
        p.stable_id = 303;
        p.model_hash = 0xABCDEF303ULL;
        p.transform = make_yaw_transform(0.0f, (i < 60) ? 1.0f : 51.0f, 0.0f, 0.0f);
        props.push_back(std::move(p));

        // Verify per-frame ETRK v2 encode/decode round-trip on frame 50
        if (i == 50) {
            std::vector<uint8_t> buf(8192);
            size_t used = 0;
            assert(encode_v2(f, buf.data(), buf.size(), used));
            assert(used > 0);
            Frame decoded;
            assert(decode(buf.data(), used, decoded));
            assert(decoded.has_v2_scene && decoded.generation == 77 && decoded.tick_id == 51);
            assert(decoded.characters && decoded.characters->size() == 1);
            assert(decoded.characters->at(0).stable_id == 101);
            assert(decoded.characters->at(0).parent_id == 202 && decoded.characters->at(0).seat_or_slot == -1);
            assert(decoded.characters->at(0).qts_bones.size() == 2);
            assert(approx(decoded.characters->at(0).qts_bones[1].scale[1], -1.0f)); // signed scale preserved!
            assert(decoded.vehicles && decoded.vehicles->size() == 1 && decoded.vehicles->at(0).stable_id == 202);
            assert(decoded.props && decoded.props->size() == 1 && decoded.props->at(0).stable_id == 303);
        }

        timeline.push_back(std::move(tf));
    }

    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(timeline, etrk, assets, 2000));
    assert(etrk.tag == scene_track_tag && etrk.version == scene_track_version);
    assert(assets.size() == 3);
    assert(assets[0].stable_id == 101 && assets[0].kind == 1 && assets[0].model_hash == 0xDEADBEEF101ULL);
    assert(assets[1].stable_id == 202 && assets[1].kind == 2 && assets[1].model_hash == 0xCAFEBABE202ULL);
    assert(assets[2].stable_id == 303 && assets[2].kind == 3 && assets[2].model_hash == 0xABCDEF303ULL);

    // Save as VCLP v2 clip and reload
    format::Clip clip;
    clip.duration_ms = 5000;
    clip.tracks.push_back(etrk);
    clip.assets = assets;
    format::Bytes raw;
    std::string error;
    assert(format::encode(clip, raw, error));
    assert(raw.size() > 14 && raw[4] == 2 && raw[5] == 0); // VCLP version 2!
    const auto v2Path = dir / L"scene_v2.vclip";
    assert(format::save(v2Path, clip, error));

    format::Clip reopened;
    assert(format::load(v2Path, reopened, error));
    assert(reopened.duration_ms == 5000);
    assert(reopened.assets.size() == 3);
    assert(SceneTrack::has_scene_track(reopened));

    SceneTrack track;
    assert(SceneTrack::parse(reopened, track));
    assert(track.block_count() == 3); // [0..1.95s], [2.0..3.95s], [4.0..5.0s]
    assert(track.frame_count() == 101);

    // Verify interpolation at midpoint t = 0.025 s (halfway between frame 0 and frame 1)
    Frame mid{};
    bool cut = false;
    assert(track.sample_at(25000ULL, mid, &cut));
    assert(!cut);
    assert(mid.characters->size() == 1);
    assert(approx(mid.characters->at(0).transform.position[0], 0.05f));
    assert(approx(mid.characters->at(0).qts_bones[0].trans[2], 1.005f));
    assert(mid.vehicles->empty()); // vehicle hasn't spawned yet

    // Verify vehicle create/delete keyframes
    Frame atVeh{};
    assert(track.sample_at(1500000ULL, atVeh));
    assert(atVeh.vehicles->size() == 1 && atVeh.vehicles->at(0).stable_id == 202);
    Frame afterDel{};
    assert(track.sample_at(4500000ULL, afterDel));
    assert(afterDel.vehicles->empty());

    // Verify teleport cut between frame 59 (2.95 s, x=1) and frame 60 (3.00 s, x=51)
    Frame teleMid{};
    bool teleCut = false;
    assert(track.sample_at(2975000ULL, teleMid, &teleCut));
    assert(teleCut);
    assert(approx(teleMid.props->at(0).transform.position[0], 1.0f)); // snapped, NOT 26.0!

    // Verify seek equals play for roots (including across 2s keyframe block boundaries and backward scrub)
    std::vector<uint64_t> times;
    for (uint64_t t = 0; t <= 5000000ULL; t += 175000ULL) times.push_back(t);
    std::vector<Frame> forwardSamples(times.size());
    for (size_t i = 0; i < times.size(); ++i) {
        assert(track.sample_at(times[i], forwardSamples[i]));
    }
    // Seek backward / shuffled
    for (size_t i = times.size(); i > 0; --i) {
        const size_t idx = i - 1;
        Frame seeked{};
        assert(track.sample_at(times[idx], seeked));
        assert(seeked.characters->size() == forwardSamples[idx].characters->size());
        assert(seeked.vehicles->size() == forwardSamples[idx].vehicles->size());
        assert(seeked.props->size() == forwardSamples[idx].props->size());
        assert(seeked.characters->at(0).transform.position == forwardSamples[idx].characters->at(0).transform.position);
        assert(seeked.characters->at(0).transform.axes == forwardSamples[idx].characters->at(0).transform.axes);
        if (!seeked.vehicles->empty()) {
            assert(seeked.vehicles->at(0).transform.position == forwardSamples[idx].vehicles->at(0).transform.position);
            assert(seeked.vehicles->at(0).transform.axes == forwardSamples[idx].vehicles->at(0).transform.axes);
        }
    }

    // Read ahead by a worker while another thread plays: the same frames, and no block too many.
    SceneTrack{}.prefetch(0);
    {
        std::thread ahead([&] {
            for (uint64_t us = 0; us <= track.duration_us() + 3000000; us += 10000) track.prefetch(us);
        });
        for (uint64_t us = 0; us <= track.duration_us(); us += 20000) {
            Frame there, alone;
            SceneTrack fresh;
            assert(track.sample_at(us, there));
            if (us % 500000) continue;
            assert(SceneTrack::parse(reopened, fresh) && fresh.sample_at(us, alone));
            assert(there.tick_id == alone.tick_id && there.characters->size() == alone.characters->size() &&
                   there.characters->front().transform.position == alone.characters->front().transform.position);
        }
        ahead.join();
    }
    track.forget_decoded();
    assert(!track.ready(0) && track.sample_at(0, forwardSamples[0]) && track.ready(0) && track.ready(1000000));
    assert(!track.ready(1900000) && !track.ready(1000000, 1000000)); // the next block counts, too
    track.prefetch(2000000);
    assert(track.ready(1900000) && track.ready(1000000, 1000000) && !track.ready(5000000));

    // Verify old VCLP v1 clip still opens cleanly
    format::Clip v1Clip;
    v1Clip.duration_ms = 1500;
    Frame v1Frame{};
    v1Frame.generation = 9;
    v1Frame.characters.emplace().emplace_back().handle = 7;
    std::vector<uint8_t> v1Payload(1024);
    size_t v1Used = 0;
    assert(encode(v1Frame, v1Payload.data(), v1Payload.size(), v1Used));
    format::Bytes snapPayload(12 + v1Used);
    uint64_t ts = 0;
    uint32_t sz = static_cast<uint32_t>(v1Used);
    std::memcpy(snapPayload.data(), &ts, 8);
    std::memcpy(snapPayload.data() + 8, &sz, 4);
    std::memcpy(snapPayload.data() + 12, v1Payload.data(), v1Used);
    v1Clip.tracks.push_back({format::fourcc('S','N','A','P'), 1, std::move(snapPayload)});
    format::Bytes v1Raw;
    assert(format::encode(v1Clip, v1Raw, error));
    assert(v1Raw[4] == 1 && v1Raw[5] == 0); // VCLP v1!
    const auto v1Path = dir / L"legacy_v1.vclip";
    assert(format::save(v1Path, v1Clip, error));
    format::Clip v1Loaded;
    assert(format::load(v1Path, v1Loaded, error));
    assert(v1Loaded.duration_ms == 1500 && v1Loaded.assets.empty() && !SceneTrack::has_scene_track(v1Loaded));
}

void test_v4_scene_host_and_teardown() {
    SyntheticV4Host host;
    bool pictureShown = false;
    V4SceneHost sceneHost(&host.api, [&](uint64_t) { pictureShown = true; return true; });

    // 1. SceneReplay direct integration with synchronous puppets
    {
        SceneReplay sr(sceneHost);
        Frame f1{};
        f1.generation = 42;
        f1.has_v2_scene = true;
        auto& ped = f1.characters.emplace().emplace_back();
        ped.handle = 1;
        ped.stable_id = 101;
        ped.model_hash = 0x101;
        ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
        ped.outfit = 77u;
        ped.parent_id = 202;
        ped.seat_or_slot = -1;
        ped.transform = make_yaw_transform(0.0f, 10.f, 20.f, 30.f);
        auto& veh = f1.vehicles.emplace().emplace_back();
        veh.handle = 2;
        veh.stable_id = 202;
        veh.model_hash = 0x202;
        veh.transform = make_yaw_transform(0.5f, 10.f, 20.f, 30.f);
        f1.props.emplace();

        auto camFn = [](cam::Viewport&) { return true; };
        assert(sr.enter(42) == State::ready);
        assert(host.active_lease != 0);
        assert((host.last_theatre_flags & XIAOHU_THEATRE_SAVE_GATE) != 0);
        assert(sr.play(f1, 100000, camFn) == Output::scene);
        assert(host.live_puppets() == 2);
        assert(!host.applied.empty());
        const auto applied1 = host.applied.back();
        assert(applied1.poses.size() == 2);
        // Verify ped seated in vehicle puppet
        const XiaohuPuppetPose* pedPose = nullptr;
        uint64_t vehPuppetId = 0;
        for (const auto& kv : host.puppets) {
            if (kv.second.desc.kind == XIAOHU_ACTOR_VEHICLE) vehPuppetId = kv.first;
        }
        assert(vehPuppetId != 0);
        for (const auto& p : applied1.poses) {
            if (p.puppet_id != vehPuppetId) pedPose = &p;
        }
        assert(pedPose && pedPose->parent_puppet_id == vehPuppetId && pedPose->seat_or_slot == -1);

        // Seek produces identical root position to play
        assert(sr.seek(f1, 100000, camFn) == Output::scene);
        const auto& appliedSeek = host.applied.back();
        assert(appliedSeek.poses.size() == 2);
        assert(approx(appliedSeek.poses[0].transform.pos[0], applied1.poses[0].transform.pos[0]));
        assert(approx(appliedSeek.poses[0].transform.pos[1], applied1.poses[0].transform.pos[1]));
        assert(approx(appliedSeek.poses[0].transform.pos[2], applied1.poses[0].transform.pos[2]));

        sr.exit();
        assert(host.active_lease == 0);
        assert(host.live_puppets() == 0);
    }

    // 2. Async pending -> ready transition & automatic teardown on destructor (unload)
    {
        host.default_delay_polls = 2;
        host.applied.clear();
        V4SceneHost tempHost(&host.api);
        const auto lease = tempHost.acquire(42);
        assert(lease != 0);

        Frame f{};
        f.generation = 42;
        f.has_v2_scene = true;
        auto& ped = f.characters.emplace().emplace_back();
        ped.handle = 1;
        ped.stable_id = 500;
        ped.model_hash = 0x500;
        ped.transform = make_yaw_transform(0.0f, 3.f, 4.f, 5.f);
        f.vehicles.emplace();
        f.props.emplace();

        // First call: puppet created, still pending
        assert(tempHost.step_interactive(f, 0, true) == V4SceneHost::StepResult::pending);
        assert(host.live_puppets() == 1);
        assert(host.applied.empty());
        // Second call: resolves to ready and applies frame!
        assert(tempHost.step_interactive(f, 0, false) == V4SceneHost::StepResult::ready);
        assert(host.applied.size() == 1);
        assert(approx(host.applied.back().poses[0].transform.pos[0], 3.f));
        // Destroy tempHost WITHOUT explicit end(): destructor must tear down lease + puppets!
    }
    assert(host.active_lease == 0);
    assert(host.live_puppets() == 0);

    // 3. Picture fallback when host refuses enter
    {
        host.refuse_enter = true;
        SceneReplay sr(sceneHost);
        assert(sr.enter(42) == State::picture);
        Frame f{};
        f.generation = 42;
        f.characters.emplace(); f.vehicles.emplace(); f.props.emplace();
        assert(sr.play(f, 1000, [](cam::Viewport&) { return true; }) == Output::picture);
        assert(pictureShown);
    }
}

void test_capture_buffer_bounds() {
    SceneCaptureBuffer buf;
    // Construct snapshot with > max_entities + puppet-flagged entity + valid entity
    std::vector<XiaohuEntitySample> ents;
    XiaohuEntitySample puppetEnt{};
    puppetEnt.stable_id = 1;
    puppetEnt.kind = XIAOHU_ACTOR_PED;
    puppetEnt.entity_flags = XIAOHU_ENTITY_IS_PUPPET;
    puppetEnt.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {0,0,0}};
    ents.push_back(puppetEnt);

    for (uint64_t i = 2; i <= 600; ++i) {
        XiaohuEntitySample e{};
        e.stable_id = i;
        e.model_hash = i * 13;
        e.kind = XIAOHU_ACTOR_PED;
        e.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {float(i), 0.f, 0.f}};
        ents.push_back(e);
    }
    assert(sizeof(XiaohuSceneSnapshot) == 152);
    assert(offsetof(XiaohuSceneSnapshot, entity_bone_layouts) == 104);
    assert(offsetof(XiaohuSceneSnapshot, appearance_count) == 112);
    XiaohuSceneSnapshot snap{};
    snap.size = sizeof(XiaohuSceneSnapshot);
    snap.session_epoch = 99;
    snap.tick_id = 7;
    snap.timestamp_ns = 123456000;
    snap.entity_count = static_cast<uint32_t>(ents.size());
    snap.entities = ents.data();
    buf.ingest(snap);

    Frame out;
    uint64_t ts = 0;
    assert(buf.latest(99, out, &ts));
    assert(ts == 123456000);
    assert(out.has_v2_scene && out.characters);
    // Bounded to <= max_entities and puppet entity filtered out
    assert(out.characters->size() <= SceneCaptureBuffer::max_entities);
    for (const auto& c : *out.characters) assert(c.stable_id != 1);
    assert(!buf.latest(100, out)); // wrong epoch refused

    // Scalar world-only reader skips entity conversion and clamps non-finite/out-of-range blend.
    std::optional<world::Clock> clk;
    uint32_t wf = 1, wt = 2;
    float wb = 0.5f;
    assert(buf.latest_world(99, clk, wf, wt, wb));
    assert(!clk && wf == 0 && wt == 0 && wb == 0.0f);
    snap.flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER;
    snap.calendar[0] = 2; snap.calendar[1] = 26; snap.calendar[2] = 11; snap.calendar[3] = 2026;
    snap.calendar[4] = 22; snap.calendar[5] = 35; snap.calendar[6] = 10; snap.calendar[7] = 0;
    snap.weather_from = 0x11223344u;
    snap.weather_to = 0x55667788u;
    snap.weather_blend = 1.75f;
    buf.ingest(snap);
    assert(buf.latest_world(99, clk, wf, wt, wb));
    assert(clk && clk->hour == 22 && clk->minute == 35 && wf == 0x11223344u && wt == 0x55667788u && wb == 1.0f);
    assert(!buf.latest_world(100, clk, wf, wt, wb));
    assert(!clk && wf == 0 && wt == 0 && wb == 0.0f);
}

void test_actor_list_and_segment_mode(const fs::path& dir) {
    // Build a recorded track with player (0..1s), ped (0.4..1s), vehicle (0..0.6s).
    std::vector<TimedFrame> frames;
    for (int i = 0; i <= 10; ++i) {
        TimedFrame tf{};
        tf.time_us = uint64_t(i) * 100000ULL;
        tf.frame.generation = 77;
        tf.frame.tick_id = uint64_t(i + 1);
        tf.frame.has_v2_scene = true;
        auto& chars = tf.frame.characters.emplace();
        Character player{};
        player.handle = 1;
        player.stable_id = 1001;
        player.model_hash = 0xAABB01ULL;
        player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        player.transform = make_yaw_transform(0.0f, float(i), 0.0f, 0.0f);
        chars.push_back(player);
        if (i >= 4) {
            Character ped{};
            ped.handle = 2;
            ped.stable_id = 1002;
            ped.model_hash = 0xAABB02ULL;
            ped.transform = make_yaw_transform(0.0f, 2.0f, float(i), 0.0f);
            chars.push_back(ped);
        }
        auto& vehs = tf.frame.vehicles.emplace();
        if (i <= 6) {
            Vehicle veh{};
            veh.handle = 3;
            veh.stable_id = 2001;
            veh.model_hash = 0xCCDD01ULL;
            veh.transform = make_yaw_transform(0.5f, 5.0f + float(i), -1.0f, 0.0f);
            vehs.push_back(veh);
        }
        tf.frame.props.emplace();
        frames.push_back(std::move(tf));
    }
    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(frames, etrk, assets));
    format::Clip clip{1000, {etrk}, assets};
    const auto clipPath = dir / L"actors_test.vclip";
    std::string error;
    assert(format::save(clipPath, clip, error));
    assert(SceneTrack::inspect_file_has_scene_track(clipPath));

    SceneTrack track;
    assert(SceneTrack::parse(clip, track));
    const auto actors = track.list_actors();
    assert(actors.size() == 3);
    // Player first, then ped, then vehicle.
    assert(actors[0].stable_id == 1001 && actors[0].kind == 1 &&
           (actors[0].entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0 &&
           actors[0].model_hash == 0xAABB01ULL && actors[0].first_us == 0 && actors[0].last_us == 1000000);
    assert(actors[1].stable_id == 1002 && actors[1].kind == 1 &&
           (actors[1].entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) == 0 &&
           actors[1].model_hash == 0xAABB02ULL && actors[1].first_us == 400000 && actors[1].last_us == 1000000);
    assert(actors[2].stable_id == 2001 && actors[2].kind == 2 &&
           actors[2].model_hash == 0xCCDD01ULL && actors[2].first_us == 0 && actors[2].last_us == 600000);

    // Verify per-segment 3D/Picture mode persistence (SMOD track in ProjectClip::edits).
    format::Project proj{"mixed", {
        {"clip_a.vclip", 1000, 0, 1000, {}},
        {"clip_b.vclip", 1000, 0, 1000, {}}
    }};
    assert(!format::read_segment_scene_mode(proj.clips[0]));
    assert(!format::read_segment_scene_mode(proj.clips[1]));
    assert(format::write_segment_scene_mode(proj.clips[0], true, error));
    assert(format::read_segment_scene_mode(proj.clips[0]));
    assert(!format::read_segment_scene_mode(proj.clips[1]));
    const auto projPath = dir / L"mixed_mode.vproj";
    assert(format::save(projPath, proj, error));
    format::Project reloaded;
    assert(format::load(projPath, reloaded, error));
    assert(format::read_segment_scene_mode(reloaded.clips[0]));
    assert(!format::read_segment_scene_mode(reloaded.clips[1]));
    assert(format::write_segment_scene_mode(reloaded.clips[0], false, error));
    assert(!format::read_segment_scene_mode(reloaded.clips[0]));
}

} // namespace

void test_v4_budget_stagger_failure_and_seek_reuse() {
    SyntheticV4Host host;
    host.enforce_real_host_rules = true;
    host.default_delay_polls = 2; // async pending -> ready (1 poll on create, 1 poll on next tick)
    host.fail_create_model_hash = 0xBAD0001ULL; // nearest ped #2 fails puppet_create -> 0
    host.fail_status_model_hash = 0xBAD0002ULL; // nearest veh #2 fails async puppet_status -> -1
    V4SceneHost sceneHost(&host.api);

    // 1. World-not-ready (-1) status from real host must be recognized and leave lease=0.
    host.world_not_ready = true;
    assert(sceneHost.acquire(42) == 0);
    assert(sceneHost.last_enter_status() == XIAOHU_SCENE_ENTER_NOT_READY);
    assert(sceneHost.active_lease() == 0 && host.active_lease == 0);

    // 2. Acquire lease once world is ready.
    host.world_not_ready = false;
    const auto lease = sceneHost.acquire(42);
    assert(lease != 0 && lease == host.active_lease);
    assert(sceneHost.last_enter_status() == XIAOHU_SCENE_ENTER_OK);

    // Build a crowded 67-entity frame:
    // - Recorded player (stable_id=1, seated in player vehicle stable_id=2)
    // - 25 other peds at distances 1..25 m from focus {0, 0, 0} (ped #2 has fail_create_model_hash)
    // - 25 other vehicles at distances 1..25 m (veh #2 has fail_status_model_hash)
    // - 15 props (host refuses ACTOR_PROP; mod must not submit them)
    auto make_crowded_frame = [&](float shiftX, bool dropSomeNearby) {
        Frame f{};
        f.generation = 42;
        f.has_v2_scene = true;
        auto& chars = f.characters.emplace();
        auto& vehs = f.vehicles.emplace();
        auto& props = f.props.emplace();

        Character player{};
        player.handle = 1;
        player.stable_id = 1;
        player.model_hash = 0x1111;
        player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        player.parent_id = 2;
        player.seat_or_slot = -1;
        player.transform = make_yaw_transform(0.f, 50.f + shiftX, 0.f, 0.f); // far from focus, still prioritized!
        chars.push_back(player);

        Vehicle pveh{};
        pveh.handle = 2;
        pveh.stable_id = 2;
        pveh.model_hash = 0x2222;
        pveh.transform = make_yaw_transform(0.f, 50.f + shiftX, 0.f, 0.f);
        vehs.push_back(pveh);

        for (int i = 1; i <= 25; ++i) {
            if (dropSomeNearby && (i == 3 || i == 4 || i == 5)) continue;
            Character c{};
            c.handle = uint32_t(100 + i);
            c.stable_id = uint64_t(100 + i);
            c.model_hash = (i == 2) ? host.fail_create_model_hash : uint64_t(0x10000 + i);
            c.transform = make_yaw_transform(0.f, float(i) + shiftX, 0.f, 0.f);
            chars.push_back(c);
        }
        for (int i = 1; i <= 25; ++i) {
            if (dropSomeNearby && (i == 3 || i == 4)) continue;
            Vehicle v{};
            v.handle = uint32_t(200 + i);
            v.stable_id = uint64_t(200 + i);
            v.model_hash = (i == 2) ? host.fail_status_model_hash : uint64_t(0x20000 + i);
            v.transform = make_yaw_transform(0.f, 0.f, float(i), 0.f);
            vehs.push_back(v);
        }
        for (int i = 1; i <= 15; ++i) {
            Prop p{};
            p.handle = uint32_t(300 + i);
            p.stable_id = uint64_t(300 + i);
            p.model_hash = uint64_t(0x30000 + i);
            p.transform = make_yaw_transform(0.f, float(i), 1.f, 0.f);
            props.push_back(p);
        }
        return f;
    };

    const std::array<float, 3> focus{0.f, 0.f, 0.f};
    const Frame f0 = make_crowded_frame(0.f, false);

    // Default budget: player + player's vehicle + 8 nearest peds + 8 nearest vehicles = 18 total,
    // staggered at 4 creates/frame.
    assert(sceneHost.budget().max_nearby_peds == 8);
    assert(sceneHost.budget().max_nearby_vehicles == 8);
    assert(sceneHost.budget().max_creates_per_frame == 4);

    // Tick 1: at most 4 puppets created (player, player vehicle, ped #1, veh #1).
    auto r1 = sceneHost.step_interactive(f0, 0, true, focus);
    assert(r1 == V4SceneHost::StepResult::pending);
    assert(host.create_calls == 4);
    assert(sceneHost.active_lease() == lease && host.active_lease == lease);
    assert(host.exit_calls == 0);
    auto s1 = sceneHost.summary();
    assert(s1.lease_id == lease);
    assert(s1.total == 18);
    assert(s1.queued == 14);
    assert(s1.pending == 18);

    // Advance ticks until settled: stagger takes 5 ticks to enqueue all 18, +1 tick for last batch ready.
    unsigned ticks = 1;
    V4SceneHost::StepResult res = r1;
    while (res == V4SceneHost::StepResult::pending && ticks < 20) {
        const unsigned prevCreates = host.create_calls;
        res = sceneHost.step_interactive(f0, 0, false, focus);
        assert(host.create_calls - prevCreates <= 4); // Stagger respected every tick!
        ++ticks;
    }
    assert(res == V4SceneHost::StepResult::ready);
    assert(ticks >= 6 && ticks <= 7);
    assert(host.create_calls == 18); // Exact budget (18, NOT 67) and zero props submitted!
    assert(host.exit_calls == 0);
    assert(sceneHost.active_lease() == lease && host.active_lease == lease);

    const auto settled = sceneHost.summary();
    assert(settled.lease_id == lease);
    assert(settled.total == 18);
    assert(settled.ready == 16);
    assert(settled.pending == 0);
    assert(settled.failed == 2); // 1 failed puppet_create + 1 failed async puppet_status
    assert(host.live_puppets() == 16); // Failed async puppet's host slot was freed!
    assert(!host.applied.empty());
    assert(host.applied.back().poses.size() == 16);

    // 3. Seek (discontinuity=true) to shifted positions with same entity set: REUSES all puppets!
    const unsigned createsBeforeSeek = host.create_calls;
    const unsigned destroysBeforeSeek = host.destroy_calls;
    const Frame f1 = make_crowded_frame(0.25f, false);
    assert(sceneHost.step_interactive(f1, 250000, true, focus) == V4SceneHost::StepResult::ready);
    assert(host.create_calls == createsBeforeSeek);   // Zero re-spawns!
    assert(host.destroy_calls == destroysBeforeSeek); // Zero destroys!
    assert(host.applied.back().poses.size() == 16);
    // Verify player moved to new x=50.25 (seated in player vehicle at 50.25)
    bool foundMovedVeh = false;
    for (const auto& p : host.applied.back().poses) {
        if (approx(p.transform.pos[0], 50.25f)) foundMovedVeh = true;
    }
    assert(foundMovedVeh);

    // 4. Move playhead where 5 entities disappear: old puppets destroyed, next-nearest staggered in!
    const Frame f2 = make_crowded_frame(0.f, true); // drops peds 3,4,5 and vehs 3,4
    const unsigned destroysBeforeDrop = host.destroy_calls;
    auto rDrop = sceneHost.step_interactive(f2, 500000, false, focus);
    assert(host.destroy_calls >= destroysBeforeDrop + 5); // 5 absent entities destroyed!
    assert(rDrop == V4SceneHost::StepResult::pending);    // replacement nearby entities staggered in
    for (int t = 0; t < 10 && rDrop == V4SceneHost::StepResult::pending; ++t) {
        rDrop = sceneHost.step_interactive(f2, 500000, false, focus);
    }
    assert(rDrop == V4SceneHost::StepResult::ready);
    assert(sceneHost.summary().total == 18);
    assert(sceneHost.summary().ready == 16);
    assert(sceneHost.summary().failed == 2);

    // 5. Empty frame (no entities exist at this playhead): all puppets destroyed, lease still kept!
    Frame fEmpty{};
    fEmpty.generation = 42;
    fEmpty.has_v2_scene = true;
    fEmpty.characters.emplace();
    fEmpty.vehicles.emplace();
    fEmpty.props.emplace();
    assert(sceneHost.step_interactive(fEmpty, 750000, true, focus) == V4SceneHost::StepResult::ready);
    assert(sceneHost.active_lease() == lease && host.active_lease == lease);
    assert(host.live_puppets() == 0);
    assert(sceneHost.summary().total == 0);

    // 6. Simulate host dropping the lease (e.g. epoch loss) -> mod detects and syncs lease=0!
    host.active_lease = 0;
    assert(sceneHost.step_interactive(fEmpty, 800000, false, focus) == V4SceneHost::StepResult::failed);
    assert(sceneHost.active_lease() == 0);
    assert(sceneHost.summary().lease_id == 0 && sceneHost.summary().total == 0);
}

void test_v4_appearance_and_pinned_actors(const fs::path& dir) {
    // 1. Capture 128-byte XiaohuSceneSnapshot with entity appearances, round-trip through ETRK v3
    //    (both per-frame packet and ETK3 clip track), verify interpolation of continuous appearance
    //    fields (dirt_level, door_open_ratios), and verify inspect_file_has_scene_track accepts v2 & v3.
    SceneCaptureBuffer buf;
    XiaohuEntitySample ents[2]{};
    ents[0].stable_id = 1001; ents[0].model_hash = 0x1001; ents[0].kind = XIAOHU_ACTOR_PED;
    ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
    ents[0].outfit_or_flags = 77; ents[0].seat_or_slot = -3;
    ents[0].transform = {{{1,0,0},{0,1,0},{0,0,1}}, {0.f, 0.f, 0.f}};

    ents[1].stable_id = 2001; ents[1].model_hash = 0x2001; ents[1].kind = XIAOHU_ACTOR_VEHICLE;
    ents[1].entity_flags = XIAOHU_ENTITY_HAS_LIGHTS;
    ents[1].outfit_or_flags = 0x03; ents[1].seat_or_slot = -3;
    ents[1].transform = {{{1,0,0},{0,1,0},{0,0,1}}, {3.f, 0.f, 0.f}};

    XiaohuEntityAppearance apps[2]{};
    apps[0].appear_flags = XIAOHU_APPEAR_HAS_PED_OUTFIT;
    apps[0].ped_outfit_id = 77;
    apps[1].appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT |
                           XIAOHU_APPEAR_HAS_DOORS | XIAOHU_APPEAR_HAS_LIGHTS | XIAOHU_APPEAR_HAS_TYRES;
    apps[1].primary_color = 12;
    apps[1].secondary_color = 34;
    apps[1].lights_byte = 0x03;
    apps[1].door_present_mask = 0x03; // doors 0 and 1
    apps[1].custom_color_rgba = 0xFF336699u;
    apps[1].dirt_level = 0.20f;
    apps[1].door_open_ratios[0] = 0.0f;
    apps[1].door_open_ratios[1] = 0.40f;
    apps[1].tyre_burst_flags = 0x01; // wheel 0 burst

    XiaohuSceneSnapshot snap{};
    snap.size = sizeof(XiaohuSceneSnapshot);
    snap.flags = XIAOHU_SNAPSHOT_HAS_APPEARANCE;
    snap.session_epoch = 42;
    snap.tick_id = 1;
    snap.timestamp_ns = 1000;
    snap.entity_count = 2;
    snap.entities = ents;
    snap.appearance_count = 2;
    snap.appearances = apps;
    buf.ingest(snap);

    Frame f0;
    assert(buf.latest(42, f0));
    assert(f0.characters && f0.characters->size() == 1);
    assert(f0.characters->at(0).appearance.has_value());
    assert(f0.characters->at(0).appearance->ped_outfit_id == 77);
    assert(f0.vehicles && f0.vehicles->size() == 1);
    assert(f0.vehicles->at(0).appearance.has_value());
    assert(f0.vehicles->at(0).appearance->primary_color == 12);
    assert(f0.vehicles->at(0).appearance->custom_color_rgba == 0xFF336699u);
    assert(approx(f0.vehicles->at(0).appearance->dirt_level, 0.20f));

    // Per-frame ETRK v3 packet round-trip preserves appearance.
    std::vector<uint8_t> pkt(8192);
    size_t used = 0;
    assert(encode_v3(f0, pkt.data(), pkt.size(), used));
    Frame f0Dec;
    assert(decode(pkt.data(), used, f0Dec));
    assert(f0Dec.vehicles && f0Dec.vehicles->at(0).appearance == f0.vehicles->at(0).appearance);
    assert(f0Dec.characters && f0Dec.characters->at(0).appearance == f0.characters->at(0).appearance);

    // Build a 3-frame ETK3 track where door 0 opens from 0.0 -> 0.8 and tyre 1 bursts at frame 2.
    Frame f1 = f0;
    f1.tick_id = 2;
    f1.vehicles->at(0).appearance->dirt_level = 0.60f;
    f1.vehicles->at(0).appearance->door_open_ratios[0] = 0.80f;
    Frame f2 = f1;
    f2.tick_id = 3;
    f2.vehicles->at(0).appearance->tyre_burst_flags = 0x03;

    std::vector<TimedFrame> tframes = {{0, f0}, {100000, f1}, {200000, f2}};
    format::Track etrkV3;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(tframes, etrkV3, assets));
    format::Clip clipV3{200, {etrkV3}, assets};
    const auto v3Path = dir / L"appear-v3.vclip";
    std::string err;
    assert(format::save(v3Path, clipV3, err));
    assert(SceneTrack::inspect_file_has_scene_track(v3Path));

    // Also verify inspect_file_has_scene_track accepts legacy ETRK v2 clips!
    format::Track etrkV2;
    std::vector<format::AssetEntry> assetsV2;
    assert(build_scene_track_v2(tframes, etrkV2, assetsV2));
    format::Clip clipV2{200, {etrkV2}, assetsV2};
    const auto v2Path = dir / L"legacy-v2.vclip";
    assert(format::save(v2Path, clipV2, err));
    assert(SceneTrack::inspect_file_has_scene_track(v2Path));

    SceneTrack parsedV3;
    assert(SceneTrack::parse(clipV3, parsedV3));
    Frame mid;
    assert(parsedV3.sample_at(50000, mid));
    assert(mid.vehicles && mid.vehicles->at(0).appearance.has_value());
    assert(approx(mid.vehicles->at(0).appearance->dirt_level, 0.40f, 1e-3f));
    assert(approx(mid.vehicles->at(0).appearance->door_open_ratios[0], 0.40f, 1e-3f));
    assert(mid.vehicles->at(0).appearance->primary_color == 12);

    // 2. Verify V4SceneHost calls puppet_set_appearance ONLY after puppet becomes ready, skips
    //    redundant calls when unchanged, re-applies when appearance changes, requests theatre
    //    isolation flags, AND pins distant camera-targeted actors inside the puppet budget.
    SyntheticV4Host host;
    host.enforce_real_host_rules = true;
    host.default_delay_polls = 2; // pending on create, ready on next tick
    host.api.scene_capabilities |= XIAOHU_SCENE_APPEARANCE | XIAOHU_SCENE_THEATRE_ISOLATION;
    V4SceneHost sceneHost(&host.api);
    assert(sceneHost.supports_appearance());
    assert(sceneHost.supports_theatre_isolation());

    const auto lease = sceneHost.acquire(42);
    assert(lease != 0);
    assert((host.last_theatre_flags & XIAOHU_THEATRE_SUPPRESS_SPAWNS) != 0);
    assert((host.last_theatre_flags & XIAOHU_THEATRE_FREEZE_AMBIENT) != 0);
    assert((host.last_theatre_flags & XIAOHU_THEATRE_CLEAR_AMBIENT) == 0);

    // Frame with player + 15 peds (1..15 m) + 15 vehicles (1..15 m); distant ped #14 sits in distant veh #14!
    Frame crowded = f0;
    for (int i = 1; i <= 15; ++i) {
        Character c{};
        c.handle = uint32_t(100 + i);
        c.stable_id = uint64_t(100 + i);
        c.model_hash = uint64_t(0x10000 + i);
        c.transform = make_yaw_transform(0.f, float(i * 5), 0.f, 0.f);
        if (i == 14) {
            c.parent_id = 214;
            c.seat_or_slot = -1;
            EntityAppearance ca{};
            ca.appear_flags = XIAOHU_APPEAR_HAS_PED_OUTFIT;
            ca.ped_outfit_id = 1414;
            c.appearance = ca;
        }
        crowded.characters->push_back(c);

        Vehicle v{};
        v.handle = uint32_t(200 + i);
        v.stable_id = uint64_t(200 + i);
        v.model_hash = uint64_t(0x20000 + i);
        v.transform = make_yaw_transform(0.f, 0.f, float(i * 5), 0.f);
        if (i == 14 || i == 15) {
            EntityAppearance va{};
            va.appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_LIGHTS;
            va.primary_color = static_cast<uint8_t>(i);
            va.lights_byte = 0x05;
            v.appearance = va;
        }
        crowded.vehicles->push_back(v);
    }

    // Pin distant ped 114 (seated in distant veh 214) and distant veh 215!
    const std::vector<uint64_t> pinned = {114, 215};
    const std::array<float, 3> focus{0.f, 0.f, 0.f};

    // Tick 1: puppets are still pending -> ZERO puppet_set_appearance calls yet!
    auto stepRes = sceneHost.step_interactive(crowded, 0, true, focus, pinned);
    assert(stepRes == V4SceneHost::StepResult::pending);
    assert(host.appearance_calls.empty());

    // Advance until all budgeted puppets are ready.
    for (int t = 0; t < 16 && stepRes == V4SceneHost::StepResult::pending; ++t) {
        stepRes = sceneHost.step_interactive(crowded, 0, false, focus, pinned);
    }
    assert(stepRes == V4SceneHost::StepResult::ready);

    // Every appearance call happened ONLY on a ready puppet (status == 1)!
    assert(host.appearance_calls.size() >= 4);
    for (const auto& ac : host.appearance_calls) {
        assert(ac.puppet_status_at_call == 1);
    }

    // Verify distant pinned actors 114, 214 (its vehicle!), and 215 ARE inside the active puppets!
    const auto sum = sceneHost.summary();
    assert(sum.total == 17); // 1 player + 8 peds (incl pinned 114) + 8 vehs (incl pinned 214, 215)
    auto has_sid = [&](uint64_t sid) {
        for (const auto& e : sum.entries) if (e.stable_id == sid && e.status == 1) return true;
        return false;
    };
    assert(has_sid(1001));
    assert(has_sid(114));
    assert(has_sid(214));
    assert(has_sid(215));

    // Stepping again with identical appearance produces ZERO redundant puppet_set_appearance calls!
    const size_t callsAfterReady = host.appearance_calls.size();
    assert(sceneHost.step_interactive(crowded, 50000, false, focus, pinned) == V4SceneHost::StepResult::ready);
    assert(host.appearance_calls.size() == callsAfterReady);

    // Mutate vehicle 2001's appearance (burst another tyre) -> triggers exactly 1 new call!
    crowded.vehicles->at(0).appearance->tyre_burst_flags = 0x05;
    assert(sceneHost.step_interactive(crowded, 100000, false, focus, pinned) == V4SceneHost::StepResult::ready);
    assert(host.appearance_calls.size() == callsAfterReady + 1);
    assert(host.appearance_calls.back().appearance.tyre_burst_flags == 0x05);

    sceneHost.end(lease);
}

void test_v4_uncreatable_filter_and_first_apply_log() {
    SyntheticV4Host host;
    host.enforce_real_host_rules = true;
    host.default_delay_polls = 2;
    host.fail_create_model_hash = 0xBAD1001ULL;
    host.fail_status_model_hash = 0xBAD2002ULL;

    V4SceneHost sceneHost(&host.api);
    std::vector<std::string> logs;
    sceneHost.set_logger([&](std::string_view msg) { logs.emplace_back(msg); });
    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease != 0);

    // Large world coordinates (~parking lot: -2395.5, -5664.25, 4.7).
    const std::array<float, 3> focus{-2395.5f, -5664.25f, 4.7f};
    Frame f{};
    f.generation = 99;
    f.tick_id = 1;
    f.has_v2_scene = true;
    auto& chars = f.characters.emplace();
    auto& vehs = f.vehicles.emplace();
    auto& props = f.props.emplace();

    // Player at large world coordinates.
    Character player{};
    player.handle = 1; player.stable_id = 1001; player.model_hash = 0x1001;
    player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
    player.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.5f, -5664.25f, 4.7f}};
    chars.push_back(player);

    // Uncreatable entities that MUST be pre-filtered before entering the budget:
    // 1) Non-player ped with model_hash == 0
    Character zeroPed{};
    zeroPed.handle = 2; zeroPed.stable_id = 1002; zeroPed.model_hash = 0;
    zeroPed.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.0f, -5664.0f, 4.7f}};
    chars.push_back(zeroPed);
    // 2) Ped with degenerate zero basis axes
    Character badAxesPed{};
    badAxesPed.handle = 3; badAxesPed.stable_id = 1003; badAxesPed.model_hash = 0x1003;
    badAxesPed.transform = Transform{{{{0,0,0},{0,0,0},{0,0,0}}}, {-2395.0f, -5664.0f, 4.7f}};
    chars.push_back(badAxesPed);
    // 3) Vehicle with model_hash == 0
    Vehicle zeroVeh{};
    zeroVeh.handle = 4; zeroVeh.stable_id = 2001; zeroVeh.model_hash = 0;
    zeroVeh.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.0f, -5664.0f, 4.7f}};
    vehs.push_back(zeroVeh);
    // 4) Vehicle out of world bounds (|pos| >= 16384)
    Vehicle oobVeh{};
    oobVeh.handle = 5; oobVeh.stable_id = 2002; oobVeh.model_hash = 0x2002;
    oobVeh.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {20000.0f, 0.0f, 0.0f}};
    vehs.push_back(oobVeh);
    // 5) Props (never budgeted)
    Prop prop{};
    prop.handle = 6; prop.stable_id = 3001; prop.model_hash = 0x3001;
    prop.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.0f, -5664.0f, 4.7f}};
    props.push_back(prop);

    // 4 nearest peds sharing fail_create_model_hash + 10 creatable peds further out.
    for (int i = 0; i < 4; ++i) {
        Character c{};
        c.handle = uint32_t(10 + i);
        c.stable_id = uint64_t(1100 + i);
        c.model_hash = host.fail_create_model_hash;
        c.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.5f + float(i + 1), -5664.25f, 4.7f}};
        chars.push_back(c);
    }
    for (int i = 0; i < 10; ++i) {
        Character c{};
        c.handle = uint32_t(30 + i);
        c.stable_id = uint64_t(1200 + i);
        c.model_hash = uint64_t(0x12000 + i);
        c.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.5f + float(10 + i), -5664.25f, 4.7f}};
        chars.push_back(c);
    }

    // 4 nearest vehicles sharing fail_status_model_hash + 10 creatable vehicles further out.
    for (int i = 0; i < 4; ++i) {
        Vehicle v{};
        v.handle = uint32_t(50 + i);
        v.stable_id = uint64_t(2100 + i);
        v.model_hash = host.fail_status_model_hash;
        v.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.5f, -5664.25f + float(i + 1), 4.7f}};
        vehs.push_back(v);
    }
    for (int i = 0; i < 10; ++i) {
        Vehicle v{};
        v.handle = uint32_t(70 + i);
        v.stable_id = uint64_t(2200 + i);
        v.model_hash = uint64_t(0x22000 + i);
        v.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {-2395.5f, -5664.25f + float(10 + i), 4.7f}};
        vehs.push_back(v);
    }

    V4SceneHost::StepResult res = V4SceneHost::StepResult::pending;
    for (int t = 0; t < 25 && res == V4SceneHost::StepResult::pending; ++t) {
        res = sceneHost.step_interactive(f, 0, t == 0, focus);
    }
    assert(res == V4SceneHost::StepResult::ready);

    const auto sum = sceneHost.summary();
    // Pre-filtered entities (4) + duplicate bad-model entities (5..6) skipped so creatable actors backfill!
    assert(sum.skipped_uncreatable >= 8);
    // Budget has 17 slots (1 player + 8 peds + 8 vehicles). At most 1 bad ped + 1 bad veh (or 2 if
    // created on same staggered frame before async status failed), and the remaining slots filled
    // with creatable actors (>= 13 ready)!
    assert(sum.total == 17);
    assert(sum.ready >= 13);
    assert(sum.failed >= 2 && sum.failed <= 4);
    const std::string failStr = sum.format_failures();
    assert(failStr.find("ped#1100:0xbad1001:create_refused") != std::string::npos);
    assert(failStr.find("vehicle#2100:0xbad2002:status_failed") != std::string::npos);
    // Verify none of the pre-filtered uncreatable entities (1002, 1003, 2001, 2002) entered entries.
    for (const auto& e : sum.entries) {
        assert(e.stable_id != 1002 && e.stable_id != 1003 && e.stable_id != 2001 && e.stable_id != 2002);
    }

    // Verify first_apply logged once per ready puppet with exact world-space coordinates.
    const size_t logsAfterFirst = logs.size();
    assert(logsAfterFirst == sum.ready);
    bool foundPlayerApply = false;
    for (const auto& line : logs) {
        assert(line.find("ReplayEditor scene puppet first_apply") != std::string::npos);
        if (line.find("stable_id=1001 ") != std::string::npos) {
            assert(line.find("pos=-2395.500,-5664.250,4.700") != std::string::npos);
            foundPlayerApply = true;
        }
    }
    assert(foundPlayerApply);
    // Stepping again does NOT duplicate first_apply logs.
    assert(sceneHost.step_interactive(f, 50000, false, focus) == V4SceneHost::StepResult::ready);
    assert(logs.size() == logsAfterFirst);

    sceneHost.end(lease);
}

void test_v4_paint_ext_wheels_props_and_backward_compat(const fs::path& dir) {
    // 1. Ingest a 152-byte Wave 4 snapshot with VehiclePaintExt, VehicleWheelState,
    //    vehicle QTS bones, parked vehicle, and nearby prop.
    SceneCaptureBuffer cap;
    std::vector<XiaohuEntitySample> ents(4);
    std::vector<XiaohuEntityAppearance> apps(4);
    std::vector<XiaohuVehiclePaintExt> paints(4);
    std::vector<XiaohuVehicleWheelState> wheels(4);
    std::vector<XiaohuBoneQts> bones(3);
    for (auto& b : bones) {
        b.quat[3] = 1.0f;
        b.scale[0] = b.scale[1] = b.scale[2] = 1.0f;
    }
    bones[1].trans[0] = -0.8f; bones[1].trans[1] = 1.4f; bones[1].trans[2] = 0.35f;
    bones[2].trans[0] =  0.8f; bones[2].trans[1] = 1.4f; bones[2].trans[2] = 0.35f;

    // 0: local player
    ents[0].stable_id = 1001; ents[0].model_hash = 0x1001; ents[0].kind = XIAOHU_ACTOR_PED;
    ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER; ents[0].parent_id = 2001; ents[0].seat_or_slot = -1;
    ents[0].transform.axes[0][0] = ents[0].transform.axes[1][1] = ents[0].transform.axes[2][2] = 1.0f;
    ents[0].transform.pos[0] = 10.0f;
    // 1: player occupied pickup with VehiclePaintExt + VehicleWheelState + 3 vehicle bones
    ents[1].stable_id = 2001; ents[1].model_hash = 0x2001; ents[1].kind = XIAOHU_ACTOR_VEHICLE;
    ents[1].bone_offset = 0; ents[1].bone_count = 3;
    ents[1].transform.axes[0][0] = ents[1].transform.axes[1][1] = ents[1].transform.axes[2][2] = 1.0f;
    ents[1].transform.pos[0] = 10.0f;
    apps[1].appear_flags = XIAOHU_APPEAR_HAS_DIRT | XIAOHU_APPEAR_HAS_LIGHTS;
    apps[1].dirt_level = 0.25f; apps[1].lights_byte = 0x33;
    paints[1].paint_flags = XIAOHU_PAINT_EXT_HAS_PALETTE | XIAOHU_PAINT_EXT_HAS_TINT_VECS |
                            XIAOHU_PAINT_EXT_HAS_LIVERY | XIAOHU_PAINT_EXT_HAS_PRESET |
                            XIAOHU_PAINT_EXT_HAS_MODS | XIAOHU_PAINT_EXT_HAS_SEED;
    paints[1].color_combo_idx = 5;
    paints[1].paint_byte0 = 12;
    paints[1].paint_byte2 = 3;
    paints[1].livery_index = 2;
    paints[1].entity_seed = 0x4242;
    paints[1].mod_count = 2;
    paints[1].color_combo_count = 18;
    paints[1].variation_seed = 0x11223344u;
    paints[1].palette_row_idx = 7;
    paints[1].kit_hash = 0xAAAA1111u;
    paints[1].preset_hash = 0xBBBB2222u;
    paints[1].tint_scalar = 0.75f;
    paints[1].tint_vec_a[0] = 0.1f; paints[1].tint_vec_a[1] = 0.2f; paints[1].tint_vec_a[2] = 0.3f;
    paints[1].tint_vec_b[0] = 0.4f; paints[1].tint_vec_b[1] = 0.5f; paints[1].tint_vec_b[2] = 0.6f;
    paints[1].livery_blend = 0.8f;
    paints[1].mod_hashes[0] = 0xDE01u;
    paints[1].mod_hashes[1] = 0xDE02u;
    wheels[1].wheel_count = 4;
    wheels[1].wheel_flags = XIAOHU_WHEEL_HAS_STEER | XIAOHU_WHEEL_HAS_SPIN;
    wheels[1].steer_rad[0] = 0.25f; wheels[1].steer_rad[1] = 0.25f;
    wheels[1].spin_rad[0] = 6.0f; wheels[1].spin_rad[1] = 6.0f;
    wheels[1].spin_rad[2] = 6.0f; wheels[1].spin_rad[3] = 6.0f;
    wheels[1].angular_vel = 12.0f;
    // 2: unoccupied parked vehicle
    ents[2].stable_id = 2002; ents[2].model_hash = 0x2002; ents[2].kind = XIAOHU_ACTOR_VEHICLE;
    ents[2].transform.axes[0][0] = ents[2].transform.axes[1][1] = ents[2].transform.axes[2][2] = 1.0f;
    ents[2].transform.pos[0] = 14.0f;
    paints[2].paint_flags = XIAOHU_PAINT_EXT_HAS_PALETTE;
    paints[2].color_combo_idx = 9;
    // 3: nearby prop
    ents[3].stable_id = 3001; ents[3].model_hash = 0x3001; ents[3].kind = XIAOHU_ACTOR_PROP;
    ents[3].transform.axes[0][0] = ents[3].transform.axes[1][1] = ents[3].transform.axes[2][2] = 1.0f;
    ents[3].transform.pos[0] = 12.0f;

    XiaohuSceneSnapshot snap{};
    snap.size = sizeof(XiaohuSceneSnapshot);
    snap.flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_APPEARANCE |
                 XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT | XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS;
    snap.session_epoch = 88;
    snap.tick_id = 1;
    snap.entity_count = static_cast<uint32_t>(ents.size());
    snap.entities = ents.data();
    snap.bone_count = static_cast<uint32_t>(bones.size());
    snap.bones = bones.data();
    snap.appearance_count = static_cast<uint32_t>(apps.size());
    snap.appearances = apps.data();
    snap.vehicle_paints = paints.data();
    snap.vehicle_wheels = wheels.data();
    snap.capture_cost_us = 350;
    snap.prop_count = 1;
    snap.parked_vehicle_count = 1;

    cap.ingest(snap);
    Frame f0{};
    assert(cap.latest(88, f0));
    assert(f0.capture_cost_us == 350 && f0.prop_count == 1 && f0.parked_vehicle_count == 1);
    assert(f0.vehicles && f0.vehicles->size() == 2);
    assert(f0.props && f0.props->size() == 1);
    assert(f0.vehicles->at(0).paint_ext.has_value());
    assert(f0.vehicles->at(0).paint_ext->color_combo_idx == 5 &&
           f0.vehicles->at(0).paint_ext->mod_count == 2 &&
           f0.vehicles->at(0).paint_ext->mod_hashes[1] == 0xDE02u);
    assert(f0.vehicles->at(0).wheel_state.has_value());
    assert(f0.vehicles->at(0).wheel_state->wheel_count == 4 &&
           approx(f0.vehicles->at(0).wheel_state->steer_rad[0], 0.25f));
    assert(f0.vehicles->at(0).qts_bones.size() == 3);

    // 2. Round-trip ETRK v4 packet + ETK4 track + wheel shortest-arc wrap interpolation,
    //    AND verify backward-compatible reading of ETK2 and ETK3 tracks!
    std::vector<uint8_t> pkt(65536);
    size_t used = 0;
    assert(encode(f0, pkt.data(), pkt.size(), used) && used > 0);
    Frame pktDec{};
    assert(decode(pkt.data(), used, pktDec));
    assert(pktDec.vehicles && pktDec.vehicles->at(0).paint_ext == f0.vehicles->at(0).paint_ext);
    assert(pktDec.vehicles->at(0).wheel_state == f0.vehicles->at(0).wheel_state);
    assert(pktDec.props && pktDec.props->size() == 1 && pktDec.props->at(0).stable_id == 3001);

    Frame f1 = f0;
    f1.tick_id = 2;
    f1.vehicles->at(0).wheel_state->steer_rad[0] = -0.25f;
    f1.vehicles->at(0).wheel_state->spin_rad[0] = 0.2831853f; // wraps cleanly across 2*pi from 6.0 rad
    f1.vehicles->at(0).paint_ext->livery_blend = 0.2f;
    std::vector<TimedFrame> seq{{0, f0}, {100000, f1}};

    format::Track trk4{}, trk3{}, trk2{};
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(seq, trk4, assets) && trk4.version == scene_track_version);
    assert(build_scene_track_v3(seq, trk3, assets) && trk3.version == scene_track_version_v3);
    assert(build_scene_track_v2(seq, trk2, assets) && trk2.version == scene_track_version_v2);

    SceneTrack st4{}, st3{}, st2{};
    assert(SceneTrack::parse_payload(trk4.payload, st4) && st4.version() == 4);
    assert(SceneTrack::parse_payload(trk3.payload, st3) && st3.version() == 3);
    assert(SceneTrack::parse_payload(trk2.payload, st2) && st2.version() == 2);

    // Check file-header inspection accepts v2, v3, and v4 clips.
    auto check_clip_ver = [&](const format::Track& trk, const char* name) {
        format::Clip clip{};
        clip.tracks.push_back(trk);
        assert(SceneTrack::has_scene_track(clip));
        const fs::path p = dir / name;
        std::string err;
        assert(format::save(p, clip, err));
        assert(SceneTrack::inspect_file_has_scene_track(p));
    };
    check_clip_ver(trk4, "compat_v4.vclip");
    check_clip_ver(trk3, "compat_v3.vclip");
    check_clip_ver(trk2, "compat_v2.vclip");

    Frame mid{};
    assert(st4.sample_at(50000, mid));
    assert(mid.vehicles && mid.vehicles->at(0).paint_ext.has_value());
    assert(approx(mid.vehicles->at(0).paint_ext->livery_blend, 0.5f, 1e-3f));
    assert(mid.vehicles->at(0).wheel_state.has_value());
    assert(approx(mid.vehicles->at(0).wheel_state->steer_rad[0], 0.0f, 1e-3f));
    // Shortest-arc midpoint between 6.0 and 0.2831853 (diff ~= +0.566 rad) is ~6.283 / 0.0 rad (NOT ~3.14 rad!).
    const float midSpin = mid.vehicles->at(0).wheel_state->spin_rad[0];
    assert(midSpin < 0.35f || midSpin > 5.95f);

    // 3. Verify V4SceneHost applies puppet_set_vehicle_paint ONLY after ready,
    //    skips redundant calls, poses vehicle bones, budgets parked vehicles alongside traffic,
    //    keeps ACTOR_PROP out of the puppet budget (host ABI v4 puppet_create refuses kind=3),
    //    fills freed budget slots with creatable peds & vehicles, and respects host cap 128!
    SyntheticV4Host host;
    host.default_delay_polls = 2;
    host.api.scene_capabilities |= XIAOHU_SCENE_APPEARANCE |
                                   XIAOHU_SCENE_THEATRE_ISOLATION |
                                   XIAOHU_SCENE_VEHICLE_PAINT_EXT |
                                   XIAOHU_SCENE_CROWDS_AND_PROPS;
    V4SceneHost sceneHost(&host.api);
    assert(sceneHost.supports_vehicle_paint_ext());
    assert(sceneHost.supports_crowds_and_props());
    assert(!sceneHost.supports_prop_puppets());
    assert(sceneHost.max_host_puppets() == 128);

    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease != 0);

    // Build crowded frame: player + 10 peds + 10 vehicles (incl parked) + 12 props.
    Frame crowded = f0;
    for (int i = 0; i < 10; ++i) {
        Character p{};
        p.handle = 100 + i; p.stable_id = 1100 + i; p.model_hash = 0x5000 + i;
        p.transform = make_yaw_transform(0.f, 15.f + i * 2.f, 0.f, 0.f);
        crowded.characters->push_back(p);
    }
    for (int i = 0; i < 10; ++i) {
        Vehicle v{};
        v.handle = 200 + i; v.stable_id = 2100 + i; v.model_hash = 0x6000 + i;
        v.transform = make_yaw_transform(0.f, 16.f + i * 2.f, 0.f, 0.f);
        crowded.vehicles->push_back(v);
    }
    for (int i = 0; i < 11; ++i) {
        Prop pr{};
        pr.handle = 300 + i; pr.stable_id = 3100 + i; pr.model_hash = 0x7000 + i;
        pr.transform = make_yaw_transform(0.f, 11.f + i * 0.5f, 0.f, 0.f);
        crowded.props->push_back(pr);
    }

    // Tight total cap of 20 with budget 10 peds + 10 vehicles + 8 props ->
    // Props are kept out of puppet_create, so all 20 slots fill with creatable peds & vehicles (0 failed)!
    PuppetBudget b{};
    b.max_nearby_peds = 10;
    b.max_nearby_vehicles = 10;
    b.max_nearby_props = 8;
    b.max_creates_per_frame = 8;
    b.max_total_puppets = 20;
    sceneHost.set_budget(b);

    const std::array<float, 3> focus{10.f, 0.f, 0.f};
    assert(sceneHost.step_interactive(crowded, 0, true, focus) == V4SceneHost::StepResult::pending);
    // Tick 1: puppets still pending -> ZERO paint_ext calls!
    assert(host.paint_ext_calls.empty());
    V4SceneHost::StepResult res = V4SceneHost::StepResult::pending;
    for (int t = 0; t < 16 && res == V4SceneHost::StepResult::pending; ++t) {
        res = sceneHost.step_interactive(crowded, 0, false, focus);
    }
    assert(res == V4SceneHost::StepResult::ready);

    // Verify every paint_ext call happened ONLY when status == 1 and carried exact comp30 fields!
    assert(host.paint_ext_calls.size() == 2); // player pickup 2001 + parked car 2002
    for (const auto& pc : host.paint_ext_calls) {
        assert(pc.puppet_status_at_call == 1);
    }
    bool sawPickupPaint = false;
    for (const auto& pc : host.paint_ext_calls) {
        if (pc.paint.color_combo_idx == 5 && pc.paint.mod_count == 2 &&
            pc.paint.mod_hashes[0] == 0xDE01u && pc.paint.palette_row_idx == 7) {
            sawPickupPaint = true;
        }
    }
    assert(sawPickupPaint);

    // Verify vehicle bones were sent to scene_apply_frame!
    bool sawVehicleBones = false;
    for (const auto& af : host.applied) {
        for (size_t i = 0; i < af.poses.size(); ++i) {
            if (af.poses[i].bone_count == 3 && af.bones[i].size() == 3) {
                sawVehicleBones = true;
            }
        }
    }
    assert(sawVehicleBones);

    // The wheels go along with a vehicle: the steering out of any clip, how fast they turn only out of one
    // whose recorder knew it.
    const auto toldWheels = [&]() -> XiaohuPuppetPose {
        for (const auto& p : host.applied.back().poses)
            if (p.pose_flags & XIAOHU_PUPPET_POSE_WHEELS) return p;
        return {};
    };
    const XiaohuPuppetPose oldWheels = toldWheels();
    assert(oldWheels.puppet_id != 0 && !(oldWheels.pose_flags & XIAOHU_PUPPET_POSE_WHEEL_RATES));
    assert(oldWheels.parent_puppet_id == 2500);
    {
        Frame rolling = crowded;
        auto& w = *rolling.vehicles->at(0).wheel_state;
        w.wheel_flags = XIAOHU_WHEEL_HAS_STEER | XIAOHU_WHEEL_SPIN_IS_RATE;
        w.steer_rad = {-0.2f, -0.18f, 3.1f, 0.f}; // the third is read back to front
        const float rates[4] = {30.f, -1.5f, 0.f, 900.f};
        for (int i = 0; i < 4; ++i) w.spin_rad[i] = 3.1415926535f + rates[i] * XIAOHU_WHEEL_RATE_SCALE;
        sceneHost.step_interactive(rolling, 0, false, focus);
        const XiaohuPuppetPose p = toldWheels();
        assert((p.pose_flags & XIAOHU_PUPPET_POSE_WHEEL_RATES) && (p.pose_flags >> XIAOHU_PUPPET_POSE_STEP_SHIFT));
        assert(static_cast<std::int16_t>(p.parent_puppet_id & 0xFFFF) == -2000);
        const auto tenths = [&](int i) {
            const int v = int((p.parent_puppet_id >> (16 + 12 * i)) & 0xFFF);
            return v >= 2048 ? v - 4096 : v;
        };
        assert(tenths(0) == 300 && tenths(1) == -15 && tenths(2) == 0 && tenths(3) == 2040);
    }

    // Verify budget fills entirely with creatable peds + vehicles (1 player + 1 player veh + 9 peds + 9 vehs = 20),
    // with ZERO prop puppets attempted and ZERO failures!
    const auto sum = sceneHost.summary();
    assert(sum.total == 20 && sum.ready == 20 && sum.failed == 0);
    size_t nPeds = 0, nVehs = 0, nProps = 0;
    for (const auto& e : sum.entries) {
        if (e.kind == XIAOHU_ACTOR_PED) ++nPeds;
        else if (e.kind == XIAOHU_ACTOR_VEHICLE) ++nVehs;
        else if (e.kind == XIAOHU_ACTOR_PROP) ++nProps;
    }
    assert(nPeds == 10 && nVehs == 10 && nProps == 0);
    for (const auto& kv : host.puppets) {
        assert(kv.second.desc.kind != XIAOHU_ACTOR_PROP);
    }

    // No redundant paint_ext calls when unchanged; exactly 1 new call when paint changes.
    const size_t paintCallsBefore = host.paint_ext_calls.size();
    assert(sceneHost.step_interactive(crowded, 50000, false, focus) == V4SceneHost::StepResult::ready);
    assert(host.paint_ext_calls.size() == paintCallsBefore);
    crowded.vehicles->at(0).paint_ext->color_combo_idx = 11;
    assert(sceneHost.step_interactive(crowded, 100000, false, focus) == V4SceneHost::StepResult::ready);
    assert(host.paint_ext_calls.size() == paintCallsBefore + 1);
    assert(host.paint_ext_calls.back().paint.color_combo_idx == 11);

    sceneHost.end(lease);
}

// Clips and projects are shared between players. None of these may cost more
// than their size suggests, and none may reach the game with nonsense.
void test_untrusted_scene_tracks() {
    std::vector<TimedFrame> frames;
    for (int i = 0; i < 90; ++i) {
        TimedFrame tf{};
        tf.time_us = uint64_t(i) * 33333;
        tf.frame.generation = 7;
        tf.frame.tick_id = uint64_t(i + 1);
        tf.frame.has_v2_scene = true;
        auto& ped = tf.frame.characters.emplace().emplace_back();
        ped.stable_id = 5;
        ped.model_hash = 0x55;
        ped.transform = make_yaw_transform(0.f, float(i), 0.f, 0.f);
        ped.qts_bones.resize(65);
        frames.push_back(std::move(tf));
    }
    format::Track track;
    std::vector<format::AssetEntry> assets;
    assert(build_scene_track(frames, track, assets));
    SceneTrack parsed;
    assert(SceneTrack::parse_payload(track.payload, parsed) && parsed.list_actors().size() == 1);

    // Header: 44 bytes, then assets (28), layouts (22), block index (16 each: time, offset, size).
    auto rd = [&](const format::Bytes& b, size_t at) { uint32_t v; std::memcpy(&v, b.data() + at, 4); return v; };
    const uint32_t assetCount = rd(track.payload, 28), layoutCount = rd(track.payload, 32);
    const uint32_t blockCount = rd(track.payload, 36);
    assert(assetCount == 1 && layoutCount == 1 && blockCount == 2);
    const size_t index = 44 + 28 * assetCount + 22 * layoutCount;

    // Two index entries for the same bytes.
    auto overlapping = track.payload;
    std::memcpy(overlapping.data() + index + 16 + 8, overlapping.data() + index + 8, 8);
    assert(!SceneTrack::parse_payload(overlapping, parsed));

    // A million frames promised by a block of a few kilobytes.
    auto greedy = track.payload;
    const uint32_t million = 1000000;
    std::memcpy(greedy.data() + rd(greedy, index + 8), &million, 4);
    assert(SceneTrack::parse_payload(greedy, parsed));
    std::vector<TimedFrame> out;
    assert(!parsed.decode_block(0, out) && out.empty());

    // Every cut-off or bit-damaged track is refused or decodes. It never faults.
    for (size_t n = 0; n < track.payload.size(); n += 1 + n / 16) {
        format::Bytes cut(track.payload.begin(), track.payload.begin() + n);
        SceneTrack t;
        if (!SceneTrack::parse_payload(cut, t)) continue;
        Frame f;
        for (uint64_t us = 0; us < 3000000; us += 500000) (void)t.sample_at(us, f);
    }
    uint32_t seed = 1;
    for (int round = 0; round < 400; ++round) {
        auto damaged = track.payload;
        for (int k = 0; k < 4; ++k) {
            seed = seed * 1664525u + 1013904223u;
            damaged[(seed >> 8) % damaged.size()] ^= uint8_t(1u << (seed & 7));
        }
        SceneTrack t;
        if (!SceneTrack::parse_payload(damaged, t)) continue;
        Frame f;
        for (uint64_t us = 0; us < 3000000; us += 700000) (void)t.sample_at(us, f);
        (void)t.list_actors();
    }

    // Unchanged frames are nearly free in the file but not once decoded.
    std::vector<TimedFrame> crowd(2);
    for (int i = 0; i < 2; ++i) {
        auto& tf = crowd[i];
        tf.time_us = uint64_t(i) * 1000;
        tf.frame.generation = 7;
        tf.frame.has_v2_scene = true;
        auto& peds = tf.frame.characters.emplace();
        for (uint64_t id = 1; id <= 40; ++id) {
            auto& ped = peds.emplace_back();
            ped.stable_id = id;
            ped.model_hash = 0x55;
            ped.transform = make_yaw_transform(0.f, float(id), 0.f, 0.f);
            ped.qts_bones.resize(1025);
        }
    }
    format::Track pair, single;
    assert(build_scene_track(crowd, pair, assets));
    crowd.pop_back();
    assert(build_scene_track(crowd, single, assets));
    const size_t step = pair.payload.size() - single.payload.size();
    const format::Bytes unchanged(pair.payload.end() - step, pair.payload.end());
    const size_t entry = 44 + 28 * rd(pair.payload, 28) + 22 * rd(pair.payload, 32);
    auto bomb = pair.payload;
    uint32_t blockBytes = rd(bomb, entry + 12);
    const uint32_t blockFrames = 402;
    for (int i = 0; i < 400; ++i) bomb.insert(bomb.end(), unchanged.begin(), unchanged.end());
    blockBytes += uint32_t(400 * step);
    std::memcpy(bomb.data() + entry + 12, &blockBytes, 4);
    std::memcpy(bomb.data() + rd(bomb, entry + 8), &blockFrames, 4);
    assert(bomb.size() < (16u << 20));
    assert(SceneTrack::parse_payload(bomb, parsed));
    assert(!parsed.decode_block(0, out));
}

void test_untrusted_clock_is_not_applied() {
    SyntheticV4Host host;
    V4SceneHost scene(&host.api);
    const auto lease = scene.acquire(42);
    assert(lease);
    Frame f{};
    f.generation = 42;
    f.has_v2_scene = true;
    auto& ped = f.characters.emplace().emplace_back();
    ped.stable_id = 9;
    ped.model_hash = 0x9;
    ped.transform = make_yaw_transform(0.f, 1.f, 2.f, 3.f);
    static int calendars;
    static int32_t (*apply)(uint64_t, uint64_t, const XiaohuPuppetPose*, uint32_t, const int32_t*,
                            uint32_t, uint32_t, float);
    calendars = 0;
    apply = host.api.scene_apply_frame;
    host.api.scene_apply_frame = [](uint64_t l, uint64_t s, const XiaohuPuppetPose* p, uint32_t n,
                                    const int32_t* cal, uint32_t from, uint32_t to, float blend) -> int32_t {
        calendars += cal != nullptr;
        return apply(l, s, p, n, cal, from, to, blend);
    };
    f.world.clock = world::Clock{3, 14, 5, 2027, 18, 30, 5, 250};
    for (int i = 0; i < 4; ++i) (void)scene.step_interactive(f, 0, false);
    assert(calendars > 0);
    calendars = 0;
    for (const auto& bad : {world::Clock{3, 14, 5, 2027, 25, 30, 5, 250}, world::Clock{3, 14, -5, 2027, 1, 30, 5, 250},
                            world::Clock{3, 14, 5, INT32_MAX, 1, 30, 5, 250}}) {
        f.world.clock = bad;
        (void)scene.step_interactive(f, 0, false);
    }
    assert(calendars == 0);
    scene.end(lease);
}

// A Director take holds its actors, not the hidden living; played back, all of it is there.
void test_director_take_is_recorded() {
    XiaohuEntitySample ents[7]{};
    const auto put = [&](int i, uint64_t id, uint64_t model, uint32_t kind, uint32_t flags, float x) {
        auto& e = ents[i];
        e.stable_id = id;
        e.model_hash = model;
        e.kind = kind;
        e.entity_flags = flags;
        e.seat_or_slot = -3;
        e.transform.axes[0][0] = e.transform.axes[1][1] = e.transform.axes[2][2] = 1.0f;
        e.transform.pos[0] = x;
    };
    put(0, 1, 0xA, XIAOHU_ACTOR_PED, XIAOHU_ENTITY_IS_LOCAL_PLAYER, 0);  // hidden
    put(1, 2, 0xB, XIAOHU_ACTOR_PED, 0, 1);                              // hidden
    put(2, 11, 0xA, XIAOHU_ACTOR_PED, XIAOHU_ENTITY_IS_PUPPET, 2);       // the player's double
    put(3, 12, 0xA, XIAOHU_ACTOR_PED, XIAOHU_ENTITY_IS_PUPPET, 3);
    put(4, 13, 0xC, XIAOHU_ACTOR_VEHICLE, XIAOHU_ENTITY_IS_PUPPET, 4);
    put(5, 14, 0xD, XIAOHU_ACTOR_PROP, XIAOHU_ENTITY_IS_PUPPET, 5);
    put(6, 15, 0xE, XIAOHU_ACTOR_PROP, 0, 6);                            // stands in the street
    XiaohuSceneSnapshot snap{};
    snap.size = sizeof(snap);
    snap.session_epoch = 7;
    snap.entity_count = 7;
    snap.entities = ents;
    SceneCaptureBuffer buffer;
    Frame f;
    buffer.ingest(snap);
    assert(buffer.latest(7, f));
    assert(f.characters->size() == 2 && f.characters->at(0).stable_id == 1 && f.vehicles->empty());
    assert(f.props->size() == 1 && f.props->at(0).stable_id == 15);
    buffer.set_staged(true);
    buffer.ingest(snap);
    assert(buffer.latest(7, f));
    assert(buffer.latest_sample(7)->player()); // else the recorder takes it for a loading screen
    assert(f.characters->size() == 2 && f.characters->at(0).stable_id == 11);
    assert(f.characters->at(0).entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER);
    assert(!(f.characters->at(1).entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER));
    assert(f.vehicles->size() == 1 && f.props->size() == 2);

    // Played back with no room for passers-by at all: the cast is there all the same, and the
    // prop that never moved too. The live street keeps its own things.
    SyntheticV4Host host;
    host.api.scene_capabilities |= XIAOHU_SCENE_CROWDS_AND_PROPS | XIAOHU_SCENE_PROP_PUPPETS;
    V4SceneHost sceneHost(&host.api);
    const auto lease = sceneHost.acquire(host.valid_epoch);
    PuppetBudget b{};
    b.max_nearby_peds = b.max_nearby_vehicles = b.max_nearby_props = 0;
    sceneHost.set_budget(b);
    auto motion = std::make_shared<SceneTrack::PropMotionMap>();
    (*motion)[14] = {};
    (*motion)[15] = {};
    sceneHost.set_prop_motion(motion);
    f.generation = 7;
    for (int t = 0; t < 8; ++t) sceneHost.step_interactive(f, 0, t == 0, std::array<float, 3>{0, 0, 0});
    size_t made = 0;
    bool clone = false;
    for (const auto& kv : host.puppets) {
        if (kv.second.destroyed) continue;
        ++made;
        const auto& d = kv.second.desc;
        clone |= (d.desc_flags & XIAOHU_PUPPET_DESC_CLONE_PLAYER) != 0;
        assert(d.model_hash != 0xE);
        if (d.kind == XIAOHU_ACTOR_PROP) assert(d.model_hash == 0xD && d.desc_flags == 0);
    }
    assert(made == 4 && clone);
    sceneHost.end(lease);
}

// A recorded street: only what moved gets a double, and the host is told where the live one is.
void test_prop_puppets(const fs::path& dir) {
    std::vector<TimedFrame> timeline;
    for (int i = 0; i <= 60; ++i) {
        TimedFrame tf{};
        tf.time_us = uint64_t(i) * 50000ULL;
        auto& f = tf.frame;
        f.generation = 9;
        f.tick_id = uint64_t(i + 1);
        f.has_v2_scene = true;
        f.camera = replay_editor::camera::Pose{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {float(i) * 0.1f, 0, 2}, 60.f};
        auto& chars = f.characters.emplace();
        f.vehicles.emplace();
        auto& props = f.props.emplace();
        Character ped{};
        ped.stable_id = 1;
        ped.model_hash = 0xA;
        ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        ped.transform = make_yaw_transform(0, 0, 0, 1);
        chars.push_back(ped);
        const auto add = [&](uint64_t id, Transform tf_) {
            Prop p{};
            p.stable_id = id;
            p.model_hash = 0x1000 + id;
            p.transform = tf_;
            props.push_back(p);
        };
        add(31, make_yaw_transform(0, 3, 3, 0));                                  // stands
        add(32, make_yaw_transform(0, 4 + (i > 30 ? 0.5f : 0.f), 3, 0));           // pushed
        add(33, make_yaw_transform(i > 30 ? 0.4f : 0.f, 5, 3, 0));                 // turned
        add(34, make_yaw_transform(0, float(i) * 0.1f, 0, 2));                     // at the camera
        add(35, make_yaw_transform(0, 6, 3, i % 2 ? 0.01f : 0.f));                 // trembles
        timeline.push_back(std::move(tf));
    }
    format::Track etrk;
    format::Clip clip;
    clip.duration_ms = 3000;
    assert(build_scene_track(timeline, etrk, clip.assets, 2000));
    clip.tracks.push_back(etrk);
    std::string error;
    assert(format::save(dir / L"props.vclip", clip, error));
    SceneTrack track;
    assert(SceneTrack::parse(clip, track));
    const auto motion = track.prop_motion();
    assert(motion && motion->size() == 5 && track.prop_motion() == motion); // worked out once
    assert(!motion->at(31).moved && motion->at(32).moved && motion->at(33).moved && !motion->at(35).moved);
    assert(motion->at(34).camera_rig && !motion->at(32).camera_rig);
    assert(approx(motion->at(32).last.position[0], 4.5f));
    SceneTrack second;
    assert(SceneTrack::parse(clip, second));
    second.share_prop_motion(track);
    assert(second.prop_motion() == motion);
    // Who is in the clip is counted once, too. A second reader that was handed the list
    // does not touch the samples again: here they are unreadable, and it still knows all.
    format::Bytes blank = etrk.payload;
    std::fill(blank.begin() + track.blocks().front().byte_offset, blank.end(), uint8_t(0));
    SceneTrack alone, told;
    assert(SceneTrack::parse_payload(blank, alone) && SceneTrack::parse_payload(blank, told));
    const auto everybody = track.list_actors();
    assert(everybody.size() == 6 && everybody.front().stable_id == 1 && everybody.front().sample_count > 0);
    for (const auto& a : alone.list_actors()) assert(a.sample_count == 0);
    told.share_prop_motion(track);
    const auto list = told.list_actors();
    assert(list.size() == everybody.size());
    for (size_t i = 0; i < list.size(); ++i)
        assert(list[i].stable_id == everybody[i].stable_id && list[i].sample_count == everybody[i].sample_count);

    SyntheticV4Host host;
    host.api.scene_capabilities |= XIAOHU_SCENE_CROWDS_AND_PROPS | XIAOHU_SCENE_PROP_PUPPETS;
    V4SceneHost sceneHost(&host.api);
    assert(sceneHost.supports_prop_puppets());
    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease);
    sceneHost.set_prop_motion(motion);
    Frame start;
    assert(track.sample_at(0, start));
    for (int t = 0; t < 8; ++t) sceneHost.step_interactive(start, 0, t == 0, std::array<float, 3>{0, 0, 0});
    const auto props_made = [&] {
        std::map<uint64_t, XiaohuPuppetDesc> made;
        for (const auto& kv : host.puppets)
            if (kv.second.desc.kind == XIAOHU_ACTOR_PROP && !kv.second.destroyed)
                made[kv.second.desc.model_hash - 0x1000] = kv.second.desc;
        return made;
    };
    auto made = props_made();
    assert(made.size() == 2 && made.count(32) && made.count(33));
    assert(made[32].desc_flags == XIAOHU_PUPPET_DESC_HIDE_LIVE_TWIN);
    assert(approx(made[32].initial.pos[0], 4.5f)); // where the clip left it, not where it starts
    bool posed = false;
    for (const auto& pose : host.applied.back().poses) posed |= approx(pose.transform.pos[0], 4.0f) && approx(pose.transform.pos[1], 3.0f);
    assert(posed);
    // One the camera is bound to counts, even if it stands still; the camera's helper never.
    sceneHost.step_interactive(start, 0, false, std::array<float, 3>{0, 0, 0}, {31, 34});
    made = props_made();
    assert(made.size() == 3 && made.count(31) && !made.count(34));
    // The budget holds: people first, then so many props.
    PuppetBudget b{};
    b.max_nearby_props = 1;
    sceneHost.set_budget(b);
    sceneHost.step_interactive(start, 0, false, std::array<float, 3>{0, 0, 0});
    assert(props_made().size() == 1);
    b.max_nearby_props = 500;
    sceneHost.set_budget(b);
    assert(sceneHost.budget().max_nearby_props == 64);
    sceneHost.end(lease);
}

// A sample or two without joints must not turn a walking person into a doll; a long gap may.
void test_gap_in_recorded_pose() {
    SyntheticV4Host host;
    V4SceneHost sceneHost(&host.api);
    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease);
    Frame f{};
    f.generation = 9;
    f.tick_id = 100;
    f.has_v2_scene = true;
    f.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM;
    auto& chars = f.characters.emplace();
    f.vehicles.emplace();
    f.props.emplace();
    Character ped{};
    ped.stable_id = 1;
    ped.model_hash = 0xA;
    ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
    ped.transform = make_yaw_transform(0, 0, 0, 1);
    BoneQts joint{};
    joint.quat = {0, 0, 0, 1};
    joint.trans = {0, 0, 0.5f};
    joint.scale = {1, 1, 1};
    ped.qts_bones.assign(5, joint);
    chars.push_back(ped);
    const auto step = [&](uint64_t tick, bool joints, uint64_t car) {
        f.tick_id = tick;
        f.scene_flags = joints ? XIAOHU_SNAPSHOT_HAS_BONES_ACCUM : 0u;
        f.characters->at(0).qts_bones.assign(joints ? 5 : 0, joint);
        f.characters->at(0).parent_id = car;
        sceneHost.step_interactive(f, 0, false, std::array<float, 3>{0, 0, 0});
        const auto& frame = host.applied.back();
        assert(frame.poses.size() == 1);
        return frame.poses[0];
    };
    for (int i = 0; i < 6; ++i) sceneHost.step_interactive(f, 0, i == 0, std::array<float, 3>{0, 0, 0});
    assert(step(101, true, 0).bone_count == 5);
    const auto held = step(103, false, 0);
    assert(held.bone_count == 5 && (held.pose_flags & 0xFFFFu) == XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY);
    assert(step(103, false, 0).bone_count == 5); // paused there: it stays
    assert(step(110, false, 77).bone_count == 0); // sat down meanwhile: another pose
    assert(step(200, false, 0).bone_count == 0);
    assert(step(90, false, 0).bone_count == 5);   // played backwards into the gap
    sceneHost.end(lease);
}

// Nobody sits on the bare road where a car was left out, and nobody's place is lost to them.
void test_people_of_left_out_cars_stay_out() {
    SyntheticV4Host host;
    V4SceneHost sceneHost(&host.api);
    PuppetBudget budget{};
    budget.max_nearby_peds = 2;
    budget.max_nearby_vehicles = 1;
    sceneHost.set_budget(budget);
    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease != 0);
    Frame f{};
    f.generation = 99;
    f.tick_id = 1;
    f.has_v2_scene = true;
    f.props.emplace();
    f.vehicles.emplace();
    for (uint64_t car : {201, 202}) {
        Vehicle v{};
        v.stable_id = car;
        v.model_hash = 0x20000 + car;
        v.transform = make_yaw_transform(0, 0, float(car - 200) * 10, 0);
        f.vehicles->push_back(v);
    }
    f.characters.emplace();
    for (uint64_t id : {101, 102, 103}) {
        Character c{};
        c.stable_id = id;
        c.model_hash = 0x10000 + id;
        c.transform = make_yaw_transform(0, float(id - 100), 0, 0);
        if (id == 101) { c.parent_id = 202; c.seat_or_slot = -1; } // the nearest, in the far car
        if (id == 102) { c.parent_id = 201; c.seat_or_slot = -1; }
        f.characters->push_back(c);
    }
    for (int i = 0; i < 6; ++i) sceneHost.step_interactive(f, 0, i == 0, std::array<float, 3>{0, 0, 0});
    std::set<uint64_t> there;
    for (const auto& e : sceneHost.summary().entries) there.insert(e.stable_id);
    assert((there == std::set<uint64_t>{102, 103, 201}));
    sceneHost.end(lease);
}

// A pigeon at the camera's feet does not take the place of a passer-by; and who is shown is not
// sent away for somebody who is hardly nearer.
void test_people_before_pigeons_and_no_taking_turns() {
    SyntheticV4Host host;
    V4SceneHost sceneHost(&host.api);
    PuppetBudget budget{};
    budget.max_nearby_peds = 2;
    sceneHost.set_budget(budget);
    const auto lease = sceneHost.acquire(host.valid_epoch);
    assert(lease != 0);
    Frame f{};
    f.generation = 99;
    f.tick_id = 1;
    f.has_v2_scene = true;
    f.props.emplace();
    f.vehicles.emplace();
    f.characters.emplace();
    const auto add = [&](uint64_t id, float metres, uint32_t flags) {
        Character c{};
        c.stable_id = id;
        c.model_hash = 0x10000 + id;
        c.entity_flags = flags;
        c.transform = make_yaw_transform(0, metres, 0, 0);
        f.characters->push_back(c);
    };
    add(101, 4, XIAOHU_ENTITY_IS_ANIMAL);
    add(102, 5, XIAOHU_ENTITY_IS_ANIMAL);
    add(103, 9, 0);
    add(104, 10, 0);
    add(105, 10.5f, 0);
    const auto there = [&](std::array<float, 3> camera) {
        for (int i = 0; i < 6; ++i) { ++f.tick_id; sceneHost.step_interactive(f, 0, i == 0, camera); }
        std::set<uint64_t> out;
        for (const auto& e : sceneHost.summary().entries) out.insert(e.stable_id);
        return out;
    };
    assert((there({0, 0, 0}) == std::set<uint64_t>{103, 104}));
    assert((there({20, 0, 0}) == std::set<uint64_t>{103, 104})); // 105 is nearer now, but only just
    assert((there({14, 0, 0}) == std::set<uint64_t>{104, 105})); // and here by far nearer than 103
    BoneQts joint{};
    joint.quat = {0, 0, 0, 1};
    joint.scale = {1, 1, 1};
    f.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM;
    add(106, 20, 0);
    f.characters->back().qts_bones.assign(5, joint);
    assert((there({3, 0, 0}).count(106) == 0)); // recorded movement, but more than twice as far
    assert((there({7, 0, 0}).count(106) == 0));
    sceneHost.end(lease);
    const auto again = sceneHost.acquire(host.valid_epoch);
    f.characters->back().transform = make_yaw_transform(0, 15, 0, 0);
    assert((there({0, 0, 0}) == std::set<uint64_t>{103, 106})); // before one who would only be pushed along
    assert(again != 0);
    sceneHost.end(lease);
}

// The real host refuses the whole frame for one actor beyond its limits, and that reads as a lost
// scene: a clip with one such actor could not be watched past it. He stays out, or has no joints.
void test_one_odd_actor_does_not_end_the_scene() {
    SyntheticV4Host fake;
    auto& api = fake.api;
    api.scene_capabilities |= XIAOHU_SCENE_POSE_OVERRIDE;
    static decltype(api.scene_apply_frame) takes;
    takes = api.scene_apply_frame;
    api.scene_apply_frame = [](uint64_t lease, uint64_t serial, const XiaohuPuppetPose* poses, uint32_t count,
                               const int32_t* calendar, uint32_t from, uint32_t to, float blend) -> int32_t {
        for (uint32_t i = 0; i < count; ++i) {
            for (const auto& row : poses[i].transform.axes) {
                const float n = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
                if (!(n > .01f && n < 100.f)) return 0;
            }
            for (uint32_t b = 0; b < poses[i].bone_count; ++b) {
                for (float v : poses[i].bones[b].trans) if (!(std::fabs(v) < 1024.f)) return 0;
                for (float v : poses[i].bones[b].scale) if (!(std::fabs(v) < 100.f)) return 0;
            }
        }
        return takes(lease, serial, poses, count, calendar, from, to, blend);
    };
    V4SceneHost host(&api);
    assert(host.acquire(fake.valid_epoch));
    Frame f{};
    f.generation = 77;
    f.tick_id = 1;
    f.has_v2_scene = true;
    f.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM;
    auto& people = f.characters.emplace();
    for (unsigned i = 0; i < 4; ++i) {
        Character c{};
        c.handle = c.stable_id = i + 1;
        c.model_hash = 0x100 + i;
        c.transform = Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0, 0}};
        c.qts_bones.resize(3);
        people.push_back(std::move(c));
    }
    people[1].transform.axes = {{{.05f,0,0},{0,.05f,0},{0,0,.05f}}};
    people[2].qts_bones[1].trans[0] = 2000.f;
    people[3].qts_bones[1].scale[2] = 150.f;
    for (int i = 0; i < 6; ++i) assert(host.step_interactive(f, 1000 * i, i == 0) != V4SceneHost::StepResult::failed);
    assert(host.active_lease());
    const auto& shown = fake.applied.back();
    assert(shown.poses.size() == 3); // the shrunken one stays out
    assert(shown.poses[0].bone_count == 3 && shown.poses[1].bone_count == 0 && shown.poses[2].bone_count == 0);
}

int main() {
    const auto dir = fs::current_path() / ("v4-scene-test-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir);
    assert(fs::create_directories(dir));
    test_etrk_v2_and_clip_v2_roundtrip(dir);
    test_v4_scene_host_and_teardown();
    test_capture_buffer_bounds();
    test_actor_list_and_segment_mode(dir);
    test_v4_budget_stagger_failure_and_seek_reuse();
    test_v4_appearance_and_pinned_actors(dir);
    test_v4_uncreatable_filter_and_first_apply_log();
    test_v4_paint_ext_wheels_props_and_backward_compat(dir);
    test_untrusted_scene_tracks();
    test_untrusted_clock_is_not_applied();
    test_prop_puppets(dir);
    test_director_take_is_recorded();
    test_gap_in_recorded_pose();
    test_people_of_left_out_cars_stay_out();
    test_people_before_pigeons_and_no_taking_turns();
    test_one_odd_actor_does_not_end_the_scene();
    fs::remove_all(dir);
    std::cout << "v4 scene tests passed\n";
    return 0;
}
