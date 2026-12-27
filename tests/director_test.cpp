// SPDX-License-Identifier: GPL-3.0-only
#include "fake_anims.hpp"
#include "replay/director.hpp"
#include "replay/director_runtime.hpp"
#include "replay/props.hpp"
#include "replay/entity_tracks.hpp"
#include <algorithm>
#include <fstream>
#include <array>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace replay;
using namespace replay::director;
namespace fs = std::filesystem;

namespace {

struct FakeHost {
    XiaohuModApiV4 api{};
    uint64_t expectedEpoch{42};
    uint64_t activeLease{0};
    uint64_t nextLease{100};
    uint64_t nextPuppet{500};
    uint32_t lastTheatreFlags{0};
    int32_t delayPolls{0};
    uint64_t rejectCreateModel{0};
    uint64_t rejectStatusModel{0};

    struct Puppet {
        uint64_t id{};
        XiaohuPuppetDesc desc{};
        int32_t pollsLeft{0};
        int32_t status{1};
        bool destroyed{false};
    };
    struct AppliedFrame {
        uint64_t lease{};
        uint64_t serial{};
        std::vector<XiaohuPuppetPose> poses;
        std::vector<std::vector<XiaohuBoneQts>> bones;
        bool hasCalendar{};
        std::array<int32_t, 8> calendar{};
        uint32_t weatherFrom{};
        uint32_t weatherTo{};
        float weatherBlend{};
    };
    struct AppearCall {
        uint64_t lease{};
        uint64_t puppet{};
        XiaohuEntityAppearance app{};
    };

    std::map<uint64_t, Puppet> puppets;
    std::vector<AppliedFrame> applied;
    std::vector<AppearCall> appearances;
    unsigned enterCalls{0}, exitCalls{0}, createCalls{0}, destroyCalls{0};

    size_t livePuppets() const {
        size_t n = 0;
        for (const auto& kv : puppets) if (!kv.second.destroyed) ++n;
        return n;
    }

    void reset() {
        activeLease = 0;
        lastTheatreFlags = 0;
        delayPolls = 0;
        rejectCreateModel = 0;
        rejectStatusModel = 0;
        puppets.clear();
        applied.clear();
        appearances.clear();
        enterCalls = exitCalls = createCalls = destroyCalls = 0;
    }
} g_host;

void init_fake_host() {
    g_host.api = {};
    g_host.api.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
    g_host.api.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
    g_host.api.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                    XIAOHU_SCENE_POSE_CAPTURE |
                                    XIAOHU_SCENE_PUPPET_PLAYBACK |
                                    XIAOHU_SCENE_POSE_OVERRIDE |
                                    XIAOHU_SCENE_WORLD_THEATRE |
                                    XIAOHU_SCENE_APPEARANCE |
                                    XIAOHU_SCENE_THEATRE_ISOLATION;

    g_host.api.scene_enter = [](uint64_t epoch, uint32_t flags, uint64_t* outLease) -> int32_t {
        ++g_host.enterCalls;
        if (!outLease) return XIAOHU_SCENE_ENTER_REFUSED;
        *outLease = 0;
        if (g_host.activeLease || epoch != g_host.expectedEpoch) return XIAOHU_SCENE_ENTER_REFUSED;
        g_host.lastTheatreFlags = flags;
        g_host.activeLease = ++g_host.nextLease;
        *outLease = g_host.activeLease;
        return XIAOHU_SCENE_ENTER_OK;
    };
    g_host.api.scene_exit = [](uint64_t lease) -> int32_t {
        ++g_host.exitCalls;
        if (!g_host.activeLease || lease != g_host.activeLease) return 0;
        for (auto& kv : g_host.puppets) {
            kv.second.destroyed = true;
            kv.second.status = -1;
        }
        g_host.activeLease = 0;
        return 1;
    };
    g_host.api.puppet_create = [](uint64_t lease, const XiaohuPuppetDesc* desc, uint64_t* outId) -> int32_t {
        ++g_host.createCalls;
        if (!outId || !desc || desc->size != sizeof(XiaohuPuppetDesc) || !g_host.activeLease || lease != g_host.activeLease)
            return 0;
        *outId = 0;
        if (g_host.rejectCreateModel && desc->model_hash == g_host.rejectCreateModel) return 0;
        FakeHost::Puppet p{};
        p.id = ++g_host.nextPuppet;
        p.desc = *desc;
        p.pollsLeft = g_host.delayPolls;
        p.status = (g_host.delayPolls > 0) ? 0 : ((g_host.rejectStatusModel && desc->model_hash == g_host.rejectStatusModel) ? -1 : 1);
        g_host.puppets.emplace(p.id, p);
        *outId = p.id;
        return 1;
    };
    g_host.api.puppet_status = [](uint64_t lease, uint64_t pid) -> int32_t {
        if (!g_host.activeLease || lease != g_host.activeLease) return -1;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return -1;
        if (it->second.status == 0) {
            if (it->second.pollsLeft > 0) --it->second.pollsLeft;
            if (it->second.pollsLeft == 0) {
                it->second.status = (g_host.rejectStatusModel && it->second.desc.model_hash == g_host.rejectStatusModel) ? -1 : 1;
            }
        }
        return it->second.status;
    };
    g_host.api.puppet_destroy = [](uint64_t lease, uint64_t pid) -> int32_t {
        ++g_host.destroyCalls;
        if (!g_host.activeLease || lease != g_host.activeLease) return 0;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        it->second.destroyed = true;
        it->second.status = -1;
        return 1;
    };
    g_host.api.scene_apply_frame = [](uint64_t lease, uint64_t serial,
                                      const XiaohuPuppetPose* poses, uint32_t count,
                                      const int32_t* cal8, uint32_t wf, uint32_t wt, float wb) -> int32_t {
        if (!g_host.activeLease || lease != g_host.activeLease) return 0;
        FakeHost::AppliedFrame f{};
        f.lease = lease;
        f.serial = serial;
        if (poses && count) {
            f.poses.assign(poses, poses + count);
            f.bones.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                if (poses[i].bone_count && poses[i].bones)
                    f.bones[i].assign(poses[i].bones, poses[i].bones + poses[i].bone_count);
            }
        }
        if (cal8) {
            f.hasCalendar = true;
            std::copy_n(cal8, 8, f.calendar.begin());
        }
        f.weatherFrom = wf;
        f.weatherTo = wt;
        f.weatherBlend = wb;
        g_host.applied.push_back(std::move(f));
        return 1;
    };
    g_host.api.puppet_set_appearance = [](uint64_t lease, uint64_t pid, const XiaohuEntityAppearance* app) -> int32_t {
        if (!g_host.activeLease || lease != g_host.activeLease || !app) return 0;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        g_host.appearances.push_back({lease, pid, *app});
        return 1;
    };
}

void test_math_and_camera_placement() {
    DirectorActor a{};
    a.position = {-2395.5f, -5664.25f, 4.7f};
    for (float deg : {0.0f, 45.0f, 90.0f, -90.0f, 135.0f, -135.0f}) {
        a.headingDegrees = deg;
        const auto tf = actor_transform(a);
        const float back = heading_degrees_from_axes(tf.axes);
        assert(std::fabs(back - deg) < 0.05f);
        assert(std::fabs(tf.position[0] - a.position[0]) < 1e-4f);
        assert(std::fabs(tf.position[1] - a.position[1]) < 1e-4f);
        assert(std::fabs(tf.position[2] - a.position[2]) < 1e-4f);
    }

    // Camera looking along +Y (back = -Y) at (10, 20, 3):
    // Placement at 4m ahead => (10, 24, 3); facing camera (-Y) => heading 180 or -180.
    replay_editor::camera::Pose cam{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {10, 20, 3}, 60.0f};
    assert(replay_editor::camera::valid(cam));
    const auto placed = camera_placement_position(cam, 4.0f);
    assert(std::fabs(placed[0] - 10.0f) < 1e-4f);
    assert(std::fabs(placed[1] - 24.0f) < 1e-4f);
    assert(std::fabs(placed[2] - 3.0f) < 1e-4f);
    const float hdgFace = camera_facing_heading_degrees(cam, true);
    assert(std::fabs(std::fabs(hdgFace) - 180.0f) < 0.1f);
    const float hdgSame = camera_facing_heading_degrees(cam, false);
    assert(std::fabs(hdgSame) < 0.1f);

    // Calendar builder preserves date fields from baseClock and replaces hour/minute.
    world::Clock base{3, 18, 10, 2026, 9, 15, 22, 400};
    DirectorTime dt{true, 21, 45, 0};
    const auto cal = build_calendar_words(dt, base);
    assert(cal[0] == 3 && cal[1] == 18 && cal[2] == 10 && cal[3] == 2026);
    assert(cal[4] == 21 && cal[5] == 45 && cal[6] == 0 && cal[7] == 0);
}

void test_pose_capture_catalog_and_persistence() {
    tracks::Frame frame{};
    frame.generation = 42;
    frame.has_v2_scene = true;
    frame.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_WEATHER;
    frame.weather_from = 0x11223344u;
    frame.weather_to = 0x55667788u;
    frame.weather_blend = 0.25f;
    auto& chars = frame.characters.emplace();
    tracks::Character player{};
    player.stable_id = 1001;
    player.handle = 1;
    player.model_hash = 0xAA00000000000001ULL;
    player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
    player.outfit = 77;
    player.qts_bones = {
        {{0, 0, 0, 2}, {0, 0, 1.0f}, {1, 1, 1}}, // unnormalized quat -> normalized by capture
        {{0, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}},
        {{0, 0, 0, 1}, {0, 0.2f, 1.5f}, {1, 1, 1}},
    };
    chars.push_back(player);
    auto& vehs = frame.vehicles.emplace();
    tracks::Vehicle veh{};
    veh.stable_id = 2001;
    veh.handle = 2;
    veh.model_hash = 0xBB00000000000002ULL;
    vehs.push_back(veh);

    std::vector<CastModelEntry> cast;
    std::vector<WeatherEntry> weathers;
    collect_catalog_from_frame(frame, "recorded", cast, weathers);
    assert(cast.size() == 3); // Player Clone + recorded ped + recorded vehicle
    assert(cast[0].clonePlayer);
    assert(weathers.size() == 2);

    ActorPose pose{};
    std::string err;
    assert(capture_pose_from_frame(frame, 0, true, 1.25, "TakeOne", pose, err));
    assert(pose.active);
    assert(pose.bones.size() == 3);
    assert(pose.poseFlags == XIAOHU_PUPPET_POSE_BONES_DUAL_BANK);
    assert(std::fabs(pose.bones[0].quat[3] - 1.0f) < 1e-5f); // normalized!

    // Build a rich DirectorScene and verify save/load/list/delete round-trip.
    DirectorScene scene{};
    scene.name = "RooftopScene_01";
    scene.weather = {true, 0x11223344u, 0x55667788u, 0.4f, "Stormy"};
    scene.time = {true, 19, 30, 0};
    scene.theatre = {true, true, false, true};
    scene.stagingCamera = replay_editor::camera::Pose{{1,0,0},{0,0,1},{0,-1,0},{-2390.0f,-5660.0f,7.5f},55.0f};

    DirectorActor a1{};
    a1.name = "Hero|Lead";
    a1.kind = XIAOHU_ACTOR_PED;
    a1.clonePlayer = true;
    a1.position = {-2395.5f, -5664.25f, 4.7f};
    a1.headingDegrees = 45.0f;
    a1.outfitId = 77;
    a1.pose = pose;
    const uint64_t id1 = scene.add_actor(a1);

    DirectorActor a2{};
    a2.name = "Getaway Car";
    a2.kind = XIAOHU_ACTOR_VEHICLE;
    a2.modelHash = 0xBB00000000000002ULL;
    a2.position = {-2392.0f, -5661.0f, 4.5f};
    a2.headingDegrees = -90.0f;
    tracks::EntityAppearance ap{};
    ap.appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT;
    ap.primary_color = 12;
    ap.secondary_color = 34;
    ap.dirt_level = 0.65f;
    a2.appearance = ap;
    const uint64_t id2 = scene.add_actor(a2);
    assert(id1 == 1 && id2 == 2);

    const fs::path tmpRoot = fs::temp_directory_path() / L"replay_director_unit_test";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    // Path traversal names must be sanitized cleanly.
    assert(sanitize_scene_name("../evil/path") == "evilpath");
    assert(sanitize_scene_name("...") == "");

    fs::path savedPath;
    assert(save_scene(tmpRoot, scene, savedPath, err));
    assert(fs::is_regular_file(savedPath));
    const auto listed = list_scenes(tmpRoot);
    assert(listed.size() == 1 && listed[0] == "RooftopScene_01");

    DirectorScene loaded{};
    assert(load_scene(tmpRoot, "RooftopScene_01", loaded, err));
    assert(loaded.name == "RooftopScene_01");
    assert(loaded.actors.size() == 2);
    assert(loaded.actors[0].name == "Hero|Lead");
    assert(loaded.actors[0].clonePlayer);
    assert(loaded.actors[0].pose.active && loaded.actors[0].pose.bones.size() == 3);
    assert(loaded.actors[0].pose.poseFlags == XIAOHU_PUPPET_POSE_BONES_DUAL_BANK);
    assert(std::fabs(loaded.actors[0].pose.bones[2].trans[2] - 1.5f) < 1e-5f);
    assert(loaded.actors[1].kind == XIAOHU_ACTOR_VEHICLE);
    assert(loaded.actors[1].modelHash == 0xBB00000000000002ULL);
    assert(loaded.actors[1].appearance && loaded.actors[1].appearance->primary_color == 12);
    assert(std::fabs(loaded.actors[1].appearance->dirt_level - 0.65f) < 1e-4f);
    assert(loaded.weather.overrideEnabled && loaded.weather.weatherFrom == 0x11223344u && loaded.weather.weatherTo == 0x55667788u);
    assert(loaded.time.overrideEnabled && loaded.time.hour == 19 && loaded.time.minute == 30);
    assert(loaded.theatre.pauseScripts && loaded.theatre.suppressSpawns && !loaded.theatre.freezeAmbient && loaded.theatre.hidePlayer);
    assert(loaded.stagingCamera && std::fabs(loaded.stagingCamera->vertical_fov_degrees - 55.0f) < 1e-4f);

    assert(delete_scene(tmpRoot, "RooftopScene_01", err));
    assert(list_scenes(tmpRoot).empty());
    fs::remove_all(tmpRoot, ec);
}

void test_runtime_rehearse_live_edits_validation_and_teardown() {
    init_fake_host();
    g_host.reset();
    g_host.delayPolls = 2;
    g_host.rejectStatusModel = 0xBAD0000000000001ULL;

    DirectorRuntime rt(&g_host.api);
    std::vector<std::string> logs;
    rt.set_logger([&](std::string_view m) { logs.emplace_back(m); });
    assert(rt.supports_staging() && rt.supports_pose_override() && rt.supports_appearance() && rt.supports_theatre_isolation());

    // 1. Validate a valid model and an invalid model while idle (temporary lease must be acquired and exited).
    std::string err;
    assert(rt.start_model_validation(42, XIAOHU_ACTOR_PED, 0x1111222233334444ULL, {-10.f, 20.f, 5.f}, err));
    assert(rt.validation_in_progress());
    assert(g_host.activeLease != 0);
    rt.poll_validation(42);
    assert(!rt.validation_in_progress());
    assert(g_host.activeLease == 0); // Temporary lease cleanly exited!
    assert(g_host.livePuppets() == 0);
    auto events = rt.take_validation_events();
    assert(events.size() == 1 && events[0].result == ValidationState::valid);

    assert(rt.start_model_validation(42, XIAOHU_ACTOR_PED, 0xBAD0000000000001ULL, {-10.f, 20.f, 5.f}, err));
    rt.poll_validation(42);
    assert(!rt.validation_in_progress());
    assert(g_host.activeLease == 0);
    events = rt.take_validation_events();
    assert(events.size() == 1 && events[0].result == ValidationState::invalid);

    // 2. Build scene with player clone + posed NPC ped + vehicle with appearance + weather + time.
    DirectorScene scene{};
    scene.name = "StageTest";
    scene.weather = {true, 0xAAAA1111u, 0xBBBB2222u, 0.5f, "Rain"};
    scene.time = {true, 22, 15, 0};

    DirectorActor p1{};
    p1.name = "Player";
    p1.kind = XIAOHU_ACTOR_PED;
    p1.clonePlayer = true;
    p1.position = {-2395.0f, -5664.0f, 5.0f};
    p1.headingDegrees = 90.0f;
    p1.outfitId = 42;
    p1.pose.active = true;
    p1.pose.poseFlags = XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY;
    p1.pose.bones = {{{0,0,0,1}, {0,0,1}, {1,1,1}}, {{0,0,0,1}, {0,0,2}, {1,1,1}}};
    const uint64_t id1 = scene.add_actor(p1);

    DirectorActor v1{};
    v1.name = "Car";
    v1.kind = XIAOHU_ACTOR_VEHICLE;
    v1.modelHash = 0x2222333344445555ULL;
    v1.position = {-2390.0f, -5660.0f, 5.0f};
    tracks::EntityAppearance vap{};
    vap.appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT;
    vap.primary_color = 99;
    vap.secondary_color = 11;
    vap.dirt_level = 0.25f;
    v1.appearance = vap;
    const uint64_t id2 = scene.add_actor(v1);

    const world::Clock liveClock{2, 14, 5, 2026, 10, 30, 0, 0};
    const WeatherSnapshot liveWeather{0x12340001u, 0x12340002u, 0.25f};
    assert(rt.rehearse(42, scene, liveClock, err, liveWeather));
    assert(rt.active());
    assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_SAVE_GATE) != 0);
    assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_PAUSE_SCRIPTS) != 0);
    assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_SUPPRESS_SPAWNS) != 0);
    assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_FREEZE_AMBIENT) != 0);
    assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_HIDE_PLAYER) != 0);

    // Step once more so delayed puppets finish loading -> ready.
    const auto sr = rt.step(scene, liveClock);
    assert(sr == DirectorRuntime::StepResult::ready);
    const auto sum = rt.summary();
    assert(sum.total == 2 && sum.ready == 2 && sum.failed == 0);
    assert(g_host.appearances.size() == 2); // ped outfit + vehicle paint/dirt!

    assert(!g_host.applied.empty());
    const auto& lastApp = g_host.applied.back();
    assert(lastApp.poses.size() == 2);
    assert(lastApp.bones[0].size() == 2);
    assert(lastApp.poses[0].pose_flags == XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY);
    assert(lastApp.hasCalendar && lastApp.calendar[4] == 22 && lastApp.calendar[5] == 15);
    assert(lastApp.weatherFrom == 0xAAAA1111u && lastApp.weatherTo == 0xBBBB2222u);

    // 3. Live edit: re-cast vehicle model and remove actor -> destroys old puppet cleanly.
    const unsigned destroysBefore = g_host.destroyCalls;
    scene.find_actor(id2)->modelHash = 0x3333444455556666ULL;
    assert(rt.step(scene, liveClock) == DirectorRuntime::StepResult::pending);
    assert(g_host.destroyCalls > destroysBefore);
    assert(rt.step(scene, liveClock) == DirectorRuntime::StepResult::ready);
    assert(rt.summary().ready == 2);

    // Validate model INSIDE active rehearsal lease (does not exit rehearsal lease!).
    const uint64_t leaseBeforeProbe = g_host.activeLease;
    assert(rt.start_model_validation(42, XIAOHU_ACTOR_PED, 0x777788889999AAAAULL, {-2395.f, -5664.f, 5.f}, err));
    assert(g_host.activeLease == leaseBeforeProbe);
    assert(rt.step(scene, liveClock) == DirectorRuntime::StepResult::ready);
    assert(!rt.validation_in_progress());
    assert(g_host.activeLease == leaseBeforeProbe);
    events = rt.take_validation_events();
    bool sawProbeValid = false;
    for (const auto& ev : events) {
        if (ev.modelHash == 0x777788889999AAAAULL && ev.result == ValidationState::valid) sawProbeValid = true;
    }
    assert(sawProbeValid);

    // Remove actor #1 live.
    assert(scene.remove_actor(id1));
    assert(rt.step(scene, liveClock, liveWeather) == DirectorRuntime::StepResult::ready);
    assert(rt.summary().total == 1 && rt.summary().ready == 1);

    // Turning off weather override mid-rehearsal restores the pre-rehearsal weather once.
    scene.weather.overrideEnabled = false;
    assert(rt.step(scene, liveClock, liveWeather) == DirectorRuntime::StepResult::ready);
    assert(g_host.applied.back().weatherFrom == 0x12340001u &&
           g_host.applied.back().weatherTo == 0x12340002u &&
           g_host.applied.back().weatherBlend == 0.25f);
    assert(rt.step(scene, liveClock, liveWeather) == DirectorRuntime::StepResult::ready);
    assert(g_host.applied.back().weatherFrom == 0 && g_host.applied.back().weatherTo == 0);

    // 4. Teardown must restore pre-rehearsal clock (10:30), destroy all puppets, and exit lease.
    assert(rt.teardown());
    assert(!rt.active());
    assert(g_host.activeLease == 0);
    assert(g_host.livePuppets() == 0);
    assert(g_host.applied.back().poses.empty());
    assert(g_host.applied.back().hasCalendar && g_host.applied.back().calendar[4] == 10 && g_host.applied.back().calendar[5] == 30);
}

void test_wave4_director_host_queries() {
    init_fake_host();
    g_host.reset();
    g_host.api.scene_capabilities |= XIAOHU_SCENE_DIRECTOR_QUERIES | XIAOHU_SCENE_CALENDAR_RESTORE;
    static unsigned queryCalls = 0;
    static unsigned weatherCalls = 0;
    queryCalls = 0;
    weatherCalls = 0;
    g_host.api.query_model_valid = [](uint64_t hash, uint32_t kind) -> int32_t {
        ++queryCalls;
        if (hash == 0xBAD000000000DEADULL) return 0;
        if (kind == XIAOHU_ACTOR_PED || kind == XIAOHU_ACTOR_VEHICLE) return 1;
        return 0;
    };
    g_host.api.list_weather_hashes = [](uint32_t* out, uint32_t cap) -> uint32_t {
        ++weatherCalls;
        static constexpr uint32_t kHashes[3] = {0x10101010u, 0x20202020u, 0x30303030u};
        if (out && cap > 0) {
            const uint32_t n = std::min<uint32_t>(cap, 3u);
            for (uint32_t i = 0; i < n; ++i) out[i] = kHashes[i];
            return n;
        }
        return 3u;
    };
    g_host.api.puppet_play_anim = [](uint64_t, uint64_t, uint64_t, uint64_t, uint32_t, float) -> int32_t {
        return 0;
    };

    DirectorRuntime rt(&g_host.api);
    assert(rt.supports_query_model_valid());
    assert(rt.supports_list_weather_hashes());
    assert(rt.supports_calendar_restore());
    // This host does not offer animations:
    assert(!rt.supports_puppet_anim());

    // 1. Synchronous model validation completes immediately with ZERO scene_enter / puppet_create!
    std::string err;
    assert(rt.start_model_validation(42, XIAOHU_ACTOR_PED, 0x1111222233334444ULL, {0, 0, 0}, err));
    assert(!rt.validation_in_progress());
    assert(g_host.enterCalls == 0 && g_host.createCalls == 0 && queryCalls == 1);
    auto evs = rt.take_validation_events();
    assert(evs.size() == 1 && evs[0].result == ValidationState::valid);

    assert(rt.start_model_validation(42, XIAOHU_ACTOR_VEHICLE, 0xBAD000000000DEADULL, {0, 0, 0}, err));
    assert(!rt.validation_in_progress());
    assert(g_host.enterCalls == 0 && g_host.createCalls == 0 && queryCalls == 2);
    evs = rt.take_validation_events();
    assert(evs.size() == 1 && evs[0].result == ValidationState::invalid);

    // 2. Host weather list query returns all 3 hashes.
    std::vector<uint32_t> weathers;
    assert(rt.query_weather_hashes(weathers));
    assert(weathers.size() == 3 && weathers[0] == 0x10101010u && weathers[2] == 0x30303030u);
    assert(weatherCalls >= 2);

    // 3. Pre-rehearse rejects an all-invalid scene BEFORE calling scene_enter!
    DirectorScene badScene{};
    DirectorActor badActor{};
    badActor.kind = XIAOHU_ACTOR_PED;
    badActor.modelHash = 0xBAD000000000DEADULL;
    badActor.position = {0, 0, 1};
    badScene.add_actor(badActor);
    assert(!rt.rehearse(42, badScene, std::nullopt, err));
    assert(g_host.enterCalls == 0 && g_host.createCalls == 0);

    // 4. Mixed scene (1 valid + 1 invalid) enters rehearsal for the valid actor and NEVER calls puppet_create for the invalid one!
    DirectorActor goodActor{};
    goodActor.kind = XIAOHU_ACTOR_PED;
    goodActor.clonePlayer = true;
    goodActor.position = {1, 0, 1};
    badScene.add_actor(goodActor);
    assert(rt.rehearse(42, badScene, std::nullopt, err));
    assert(g_host.enterCalls == 1 && g_host.createCalls == 1);
    const auto sum = rt.summary();
    assert(sum.total == 2 && sum.failed == 1);
    assert(rt.teardown());
}

// Props: shelf, hands, scene file, and what the host is told.
void test_props() {
    // 1. Angles there and back, also for a thing lying on its side.
    DirectorActor a{};
    a.kind = XIAOHU_ACTOR_PROP;
    a.modelHash = 0xffd55382f29e7638ULL;
    a.position = {10, 20, 3};
    a.pitchDegrees = 35;
    a.rollDegrees = -120;
    a.headingDegrees = 77;
    DirectorActor b = a;
    b.pitchDegrees = b.rollDegrees = b.headingDegrees = 0;
    set_actor_transform(b, actor_transform(a));
    assert(std::fabs(b.pitchDegrees - 35) < 0.05f && std::fabs(b.rollDegrees + 120) < 0.05f &&
           std::fabs(b.headingDegrees - 77) < 0.05f);

    // 2. Names, slots.
    assert(!props::catalog().empty());
    for (const auto& e : props::catalog()) {
        assert(e.model_hash && e.model_hash != tracks::camera_rig_model);
        assert(props::find_known(e.model_hash) == &e && props::default_label(e.model_hash) == e.english);
    }
    assert(props::default_label(0x1234567800000001ULL) == "Prop 12345678");
    assert(props::parse_attach_slot("left_hand") == props::AttachSlot::left_hand);
    assert(!props::parse_attach_slot("tail") && !props::valid_attach_slot(0) && props::valid_attach_slot(5));

    // 3. Only people hold, only props are held; removing the holder lets go.
    DirectorScene scene{};
    scene.name = "Props";
    DirectorActor ped{};
    ped.clonePlayer = true;
    ped.position = {0, 0, 1};
    const auto pedId = scene.add_actor(ped);
    DirectorActor car{};
    car.kind = XIAOHU_ACTOR_VEHICLE;
    car.modelHash = 0xBB;
    const auto carId = scene.add_actor(car);
    const auto propId = scene.add_actor(a);
    assert(scene.find_actor(propId)->name == "Garden sprinkler");
    std::string why;
    assert(!attach_prop(scene, propId, carId, 1, why) && !why.empty());
    why.clear();
    assert(!attach_prop(scene, propId, pedId, 0, why) && !why.empty());
    assert(!attach_prop(scene, pedId, pedId, 1, why));
    assert(attach_prop(scene, propId, pedId, 2, why));
    scene.find_actor(propId)->attachOffset = {0.1f, 0.02f, -0.03f};
    scene.find_actor(propId)->attachDegrees = {10, 20, 30};

    // 4. The scene file keeps it all; a scene without a prop line still loads; nonsense does not.
    const std::string text = serialize_scene(scene);
    DirectorScene back{};
    std::string err;
    assert(deserialize_scene(text, back, err));
    const auto* p = back.find_actor(propId);
    assert(p && p->kind == XIAOHU_ACTOR_PROP && p->parentActorId == pedId && p->seatOrSlot == 2);
    assert(std::fabs(p->attachOffset[0] - 0.1f) < 1e-5f && std::fabs(p->attachDegrees[2] - 30) < 1e-3f);
    assert(std::fabs(p->rollDegrees + 120) < 1e-3f);
    auto without = text;
    const auto line = without.find("prop=");
    without.erase(line, without.find('\n', line) - line + 1);
    assert(deserialize_scene(without, back, err));
    assert(!deserialize_scene(text + "prop=999|0,0,0|0,0,0\n", back, err) && !err.empty());
    assert(!deserialize_scene(text + "prop=" + std::to_string(propId) + "|0,0|0,0,0\n", back, err));
    auto orphan = scene;
    assert(orphan.remove_actor(pedId));
    assert(orphan.find_actor(propId)->parentActorId == 0);

    // 5. Room for props ends before the scene is full, so that people still fit.
    DirectorScene full{};
    for (std::size_t i = 0; i < max_director_props; ++i) assert(full.add_actor(a));
    assert(!full.add_actor(a));
    assert(full.add_actor(ped));

    // 6. The prop in the middle of the picture; never the title's helper at the camera.
    tracks::Frame frame{};
    auto& list = frame.props.emplace();
    const auto stand = [&](std::uint64_t model, float x, float y, float z) {
        tracks::Prop q{};
        q.model_hash = model;
        q.stable_id = model;
        q.transform.position = {x, y, z};
        list.push_back(q);
    };
    stand(tracks::camera_rig_model, 0.0f, 0.5f, 1.5f);
    stand(0x11, 0.2f, 12, 1);
    stand(0x22, 3, 8, 1);
    stand(0x33, 0, -5, 1);
    stand(0x44, 0, 60, 1);
    const auto hit = props::prop_in_view(frame, {0, 0, 1.5f}, {0, 1, 0});
    assert(hit && list[*hit].model_hash == 0x11);
    assert(!props::prop_in_view(frame, {0, 0, 1.5f}, {1, 0, 0}));
    std::vector<CastModelEntry> cast;
    std::vector<WeatherEntry> weathers;
    collect_catalog_from_frame(frame, "live", cast, weathers);
    std::size_t shelf = 0;
    for (const auto& c : cast) {
        shelf += c.kind == XIAOHU_ACTOR_PROP;
        assert(c.modelHash != tracks::camera_rig_model);
    }
    assert(shelf == 4);

    // 7. An old host: the prop fails with a reason, the actors play on.
    init_fake_host();
    g_host.reset();
    DirectorRuntime rt(&g_host.api);
    assert(!rt.supports_props());
    assert(rt.rehearse(42, scene, std::nullopt, err));
    for (const auto& st : rt.summary().actors) {
        assert(st.status == (st.actorId == propId ? -1 : 1));
        if (st.actorId == propId) assert(st.detail.find("cannot place props") != std::string::npos);
    }
    assert(g_host.createCalls == 2);
    assert(!rt.snap_to_ground(scene, propId, err));
    rt.teardown();

    // 8. Today's host. The holder comes later than the prop: it stays unseen until then.
    init_fake_host();
    g_host.reset();
    g_host.api.scene_capabilities |= XIAOHU_SCENE_PROP_PUPPETS;
    static std::int32_t answer = 0;
    static unsigned asked = 0;
    answer = 0;
    asked = 0;
    g_host.api.puppet_snap_to_ground = [](uint64_t, uint64_t) -> int32_t { ++asked; return 1; };
    g_host.api.puppet_snap_result = [](uint64_t, uint64_t, XiaohuTransform* out) -> int32_t {
        if (answer == 1) {
            *out = {};
            out->axes[0][0] = out->axes[1][1] = out->axes[2][2] = 1.0f;
            out->pos[0] = 10; out->pos[1] = 20; out->pos[2] = 2.25f;
        }
        return answer;
    };
    assert(rt.supports_props());
    g_host.rejectStatusModel = 0;
    assert(rt.rehearse(42, scene, std::nullopt, err));
    const auto& held = g_host.applied.back().poses.back();
    assert(held.pose_flags == XIAOHU_PUPPET_POSE_PROP_ATTACH && held.parent_puppet_id != 0 &&
           held.seat_or_slot == XIAOHU_ATTACH_LEFT_HAND && held.visible == 1);
    assert(std::fabs(held.transform.pos[0] - 0.1f) < 1e-5f);
    assert(!rt.snap_to_ground(scene, propId, err) && err.find("held") != std::string::npos);

    // Taken out of the hand it stands where it stood, and can be set down.
    assert(attach_prop(scene, propId, 0, 0, why));
    assert(rt.step(scene, std::nullopt) == DirectorRuntime::StepResult::ready);
    const auto& free = g_host.applied.back().poses.back();
    assert(free.pose_flags == 0 && free.parent_puppet_id == 0 && std::fabs(free.transform.pos[2] - 3) < 1e-5f);
    assert(rt.snap_to_ground(scene, propId, err) && asked == 1 && rt.snap_in_progress());
    rt.step(scene, std::nullopt);
    assert(rt.snap_in_progress() && rt.take_snap_events().empty());
    answer = 1;
    rt.step(scene, std::nullopt);
    auto events = rt.take_snap_events();
    assert(!rt.snap_in_progress() && events.size() == 1 && events[0].actorId == propId && events[0].place);
    assert(std::fabs(events[0].place->position[2] - 2.25f) < 1e-5f);
    // No ground, and no answer at all, both end the waiting.
    answer = -1;
    assert(rt.snap_to_ground(scene, propId, err));
    rt.step(scene, std::nullopt);
    events = rt.take_snap_events();
    assert(events.size() == 1 && !events[0].place);
    answer = 0;
    assert(rt.snap_to_ground(scene, propId, err));
    for (int i = 0; i < 130; ++i) rt.step(scene, std::nullopt);
    events = rt.take_snap_events();
    assert(events.size() == 1 && !events[0].place);

    // A prop whose holder is not there (yet) is not seen.
    g_host.rejectCreateModel = 0xDEAD;
    DirectorActor ghost{};
    ghost.modelHash = 0xDEAD;
    ghost.position = {1, 1, 1};
    const auto ghostId = scene.add_actor(ghost);
    assert(attach_prop(scene, propId, ghostId, 1, why));
    rt.step(scene, std::nullopt);
    const auto& last = g_host.applied.back().poses;
    assert(std::any_of(last.begin(), last.end(), [](const XiaohuPuppetPose& q) {
        return q.visible == 0 && q.pose_flags == 0 && q.parent_puppet_id == 0;
    }));
    rt.teardown();
    assert(g_host.livePuppets() == 0);
}


void test_animations() {
    assert(anim_hash("Story000") == 0x5b5eeffeu); // as the game's own code hashes names
    assert(anim_hash("bonemask_all") == 0x0540bb62u);
    uint32_t h = 0;
    assert(parse_anim_token("0x0540bb62", h) && h == 0x0540bb62u);
    assert(parse_anim_token("BONEMASK_ALL", h) && h == 0x0540bb62u);
    assert(!parse_anim_token("", h) && !parse_anim_token("0x", h) && !parse_anim_token("0x123456789", h));
    assert(!parse_anim_token("two words", h) && !parse_anim_token("0x0", h));
    size_t count = 0;
    const auto* presets = anim_presets(count);
    for (size_t i = 0; i < count; ++i) assert(presets[i].candidateCount && presets[i].candidates[0].dict && presets[i].candidates[0].clip);

    // 1. The list: nothing is asked before it is wanted; then only what is there can be pressed.
    init_fake_host();
    g_host.reset();
    install_fake_anims(g_host.api);
    AnimCatalogue cat;
    cat.set_api(&g_host.api);
    for (int i = 0; i < 5; ++i) cat.tick();
    assert(g_anims.listCalls == 0 && !cat.settled());
    cat.want();
    for (int i = 0; i < 60 && !cat.settled(); ++i) cat.tick();
    assert(cat.settled() && cat.dictionaries().size() == 3);
    const auto* wave = cat.find("wave");
    assert(wave && wave->availability == AnimAvailability::available);
    assert(wave->dictHash == ready_made("wave").dict && wave->clipHash == ready_made("wave").clip);
    assert(wave->lengthSeconds == 2.5f && !wave->loop);
    assert(cat.find("handsup")->availability == AnimAvailability::missing); // group there, clip not
    assert(cat.find("dance")->availability == AnimAvailability::missing);

    // Opening a group while the ready-made ones are still looked for must not lose one of them.
    {
        AnimCatalogue early;
        early.set_api(&g_host.api);
        early.want();
        for (int i = 0; i < 4; ++i) early.tick(); // the first group is being loaded now
        early.browse(anim_hash("odd@group"));
        for (int i = 0; i < 60 && !early.settled(); ++i) early.tick();
        assert(early.settled() && early.find("wave")->availability == AnimAvailability::available);
        assert(early.find("handsup")->availability == AnimAvailability::missing);
        assert(early.browsing().clips.size() == 1);
    }

    cat.browse(anim_hash("odd@group"));
    assert(cat.browsing().loading);
    for (int i = 0; i < 5; ++i) cat.tick();
    assert(!cat.browsing().loading && cat.browsing().clips.size() == 1 && cat.browsing().clips[0].name == "odd_clip");
    cat.browse(0x12345u);
    for (int i = 0; i < 5; ++i) cat.tick();
    assert(!cat.browsing().loading && cat.browsing().refusal == XIAOHU_ANIM_NO_SUCH_DICT);

    // 2. The player's own list, kept in a file; a broken line does not spoil the rest.
    const fs::path root = fs::temp_directory_path() / "replay_director_anims_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    std::string err;
    const uint32_t waveDict = wave->dictHash, waveClip = wave->clipHash; // keep() may move the list
    assert(cat.keep(root, " My | wave ", waveDict, waveClip, 2.5f, true, err));
    assert(cat.keep(root, "Odd", anim_hash("odd@group"), anim_hash("odd_clip"), 4.0f, false, err));
    assert(!cat.keep(root, "None", 0, 1, 0.0f, false, err));
    {
        std::ofstream more(director_directory(root) / "animations.txt", std::ios::app | std::ios::binary);
        more << "nonsense\n|0x1|0x2|1\n";
    }
    AnimCatalogue again;
    err.clear();
    assert(again.load_own(root, err) && err.empty());
    const auto* mine = again.find("My  wave");
    assert(mine && mine->own && mine->loop && mine->clipHash == waveClip);
    assert(again.find("Odd") && !again.find("Odd")->loop);
    assert(std::count_if(again.choices().begin(), again.choices().end(),
                         [](const AnimChoice& c) { return c.own; }) == 2);
    assert(again.forget(root, anim_hash("odd@group"), anim_hash("odd_clip"), err) && !again.find("Odd"));
    assert(cat.write_report(root / "report.txt", err) && fs::file_size(root / "report.txt") > 200);

    // 3. On stage: given once, status read back, replaced, stopped, refused with a reason.
    DirectorRuntime rt(&g_host.api);
    assert(rt.supports_puppet_anim());
    DirectorScene scene{};
    DirectorActor actor{};
    actor.clonePlayer = true;
    actor.name = "One";
    actor.anim.active = true;
    actor.anim.label = "Wave|1";
    actor.anim.dictHash = waveDict;
    actor.anim.clipHash = waveClip;
    actor.anim.loop = false;
    actor.anim.holdLast = true;
    actor.anim.rate = 0.5f;
    actor.anim.revision = next_anim_revision();
    const uint64_t id = scene.add_actor(actor);
    assert(rt.rehearse(42, scene, std::nullopt, err));
    for (int i = 0; i < 4; ++i) rt.step(scene, std::nullopt);
    assert(g_anims.played.size() == 1);
    assert(g_anims.played[0].flags == XIAOHU_ANIM_HOLD_LAST_FRAME && g_anims.played[0].rate == 0.5f);
    auto sum = rt.summary();
    assert(sum.actors[0].animState == XIAOHU_ANIM_PLAYING && sum.actors[0].animLengthSeconds == 2.5f);

    auto* a = scene.find_actor(id);
    a->anim.clipHash = anim_hash("not_there");
    a->anim.revision = next_anim_revision();
    for (int i = 0; i < 3; ++i) rt.step(scene, std::nullopt);
    sum = rt.summary();
    assert(g_anims.played.size() == 2 && sum.actors[0].animState == XIAOHU_ANIM_REFUSED);
    assert(sum.actors[0].animRefusal == XIAOHU_ANIM_NO_SUCH_CLIP);
    a->anim.rate = 9.0f; // never sent
    a->anim.revision = next_anim_revision();
    rt.step(scene, std::nullopt);
    assert(g_anims.played.size() == 2 && rt.summary().actors[0].animRefusal == XIAOHU_ANIM_BAD_REQUEST);
    const int stops = g_anims.stops;
    a->anim = {};
    rt.step(scene, std::nullopt);
    rt.step(scene, std::nullopt);
    assert(g_anims.stops == stops + 1 && rt.summary().actors[0].animState == XIAOHU_ANIM_NONE);
    assert(rt.teardown());

    // 4. The scene file keeps it; an impossible one is refused, an old file still loads.
    a->anim = actor.anim;
    const std::string text = serialize_scene(scene);
    DirectorScene back{};
    assert(deserialize_scene(text, back, err));
    const auto& b = back.actors[0].anim;
    assert(b.active && b.label == "Wave|1" && b.clipHash == waveClip && b.holdLast && !b.loop);
    assert(b.rate == 0.5f && b.revision != 0 && b.revision != actor.anim.revision);
    const std::string who = "anim=" + std::to_string(id);
    assert(!deserialize_scene(text + who + "|x|0x0|0x1|1|0|1|0|0\n", back, err));
    assert(!deserialize_scene(text + "anim=77|x|0x1|0x1|1|0|1|0|0\n", back, err));
    DirectorScene older{};
    assert(deserialize_scene(text.substr(0, text.find("anim=")), older, err) && !older.actors[0].anim.active);

    // 5. An older game layer: nothing is called, the reason is said.
    g_host.reset();
    g_host.api.prefix.prefix.prefix.size = 264;
    g_anims.reset();
    DirectorRuntime old(&g_host.api);
    assert(!old.supports_puppet_anim() && !anim_catalogue_supported(&g_host.api));
    assert(old.rehearse(42, scene, std::nullopt, err));
    old.step(scene, std::nullopt);
    assert(g_anims.played.empty() && old.summary().actors[0].animRefusal == XIAOHU_ANIM_UNSUPPORTED);
    old.teardown();
    fs::remove_all(root, ec);
}


// Added one after the other from the same camera: beside each other, not inside each other.
void test_new_actors_do_not_stand_in_each_other() {
    DirectorScene scene;
    const std::array<float, 3> spot{-2395.69f, -5664.74f, 3.78f};
    const std::uint32_t kinds[] = {XIAOHU_ACTOR_PED, XIAOHU_ACTOR_PED, XIAOHU_ACTOR_VEHICLE, XIAOHU_ACTOR_VEHICLE};
    for (const auto kind : kinds) {
        DirectorActor a;
        a.kind = kind;
        a.modelHash = 7;
        a.position = free_spot(scene, kind, spot, 68.9f);
        assert(a.position[2] == spot[2]);
        assert(scene.add_actor(std::move(a)));
    }
    assert(scene.actors[0].position == spot);
    const auto apart = [&](int i, int k) {
        return std::hypot(scene.actors[i].position[0] - scene.actors[k].position[0],
                          scene.actors[i].position[1] - scene.actors[k].position[1]);
    };
    assert(apart(0, 1) > .99f && apart(0, 1) < 1.6f);
    assert(apart(0, 2) > 3.4f && apart(1, 2) > 3.4f && apart(2, 3) > 5.9f);
    assert(free_spot(scene, XIAOHU_ACTOR_PROP, spot, 68.9f) == spot);
}
} // namespace

int main() {
    test_new_actors_do_not_stand_in_each_other();
    test_props();
    test_math_and_camera_placement();
    test_pose_capture_catalog_and_persistence();
    test_runtime_rehearse_live_edits_validation_and_teardown();
    test_wave4_director_host_queries();
    test_animations();
    std::cout << "director_test: all assertions passed\n";
    return 0;
}
