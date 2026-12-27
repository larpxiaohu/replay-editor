// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();

#include "controller/controller.hpp"
#include "replay/freecam/flight_input.hpp"
#include "controller/recording_modules.hpp"
#include "replay/director.hpp"
#include "replay/entity_tracks.hpp"
#include "xiaohu_mod_api_v4.h"
#include "fake_anims.hpp"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

using namespace replay;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

struct SynthDirectorHost {
    XiaohuModApi api1{};
    XiaohuModApiV2 api2{};
    XiaohuModApiV3 api3{};
    XiaohuModApiV4 api4{};

    std::atomic<uint64_t> epoch{77};
    bool disableStaging{false};
    int32_t delayPolls{1};
    uint64_t invalidModelHash{0xDEAD00000000BAD1ULL};

    XiaohuPresentCallback presentCb{};
    XiaohuInputCallback inputCb{};
    XiaohuRetiredCallback retiredCb{};
    XiaohuPreViewCallback preViewCb{};
    XiaohuSceneCaptureCallback sceneCaptureCb{};

    std::mutex logMutex;
    std::vector<std::string> logs;

    struct FakePuppet {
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

    uint64_t activeLease{0};
    uint64_t nextLease{300};
    uint64_t nextPuppet{900};
    uint32_t lastTheatreFlags{0};
    unsigned enterCalls{0}, exitCalls{0}, createCalls{0}, destroyCalls{0};
    unsigned queryModelCalls{0}, listWeatherCalls{0};
    bool enableDirectorQueries{false};
    std::map<uint64_t, FakePuppet> puppets;
    std::vector<AppliedFrame> applied;
    std::vector<AppearCall> appearances;

    size_t livePuppets() const {
        size_t n = 0;
        for (const auto& kv : puppets) if (!kv.second.destroyed) ++n;
        return n;
    }

    bool hasLog(const std::string& sub) {
        std::lock_guard lock(logMutex);
        for (const auto& l : logs) if (l.find(sub) != std::string::npos) return true;
        return false;
    }

    std::string findLog(const std::string& sub) {
        std::lock_guard lock(logMutex);
        for (const auto& l : logs) if (l.find(sub) != std::string::npos) return l;
        return {};
    }

    void reset() {
        epoch.store(77);
        disableStaging = false;
        delayPolls = 1;
        presentCb = nullptr;
        inputCb = nullptr;
        retiredCb = nullptr;
        preViewCb = nullptr;
        sceneCaptureCb = nullptr;
        activeLease = 0;
        lastTheatreFlags = 0;
        enterCalls = exitCalls = createCalls = destroyCalls = 0;
        queryModelCalls = listWeatherCalls = 0;
        enableDirectorQueries = false;
        puppets.clear();
        applied.clear();
        appearances.clear();
        std::lock_guard lock(logMutex);
        logs.clear();
    }
} g_host;

void init_host() {
    g_host.api1 = {};
    g_host.api1.size = sizeof(XiaohuModApi);
    g_host.api1.version = XIAOHU_MOD_API_VERSION;
    g_host.api1.on_present = [](XiaohuPresentCallback cb) -> int32_t { g_host.presentCb = cb; return 1; };
    g_host.api1.on_input = [](XiaohuInputCallback cb) -> int32_t { g_host.inputCb = cb; return 1; };
    g_host.api1.set_clock = [](uint32_t, float) -> int32_t { return 1; };
    g_host.api1.log = [](const char* utf8, size_t len) {
        std::lock_guard lock(g_host.logMutex);
        g_host.logs.emplace_back(utf8, len);
    };

    g_host.api2 = {};
    g_host.api2.prefix = g_host.api1;
    g_host.api2.prefix.size = sizeof(XiaohuModApiV2);
    g_host.api2.prefix.version = 2;
    g_host.api2.local_epoch = []() -> uint64_t { return g_host.epoch.load(); };
    g_host.api2.on_retired = [](XiaohuRetiredCallback cb) -> int32_t { g_host.retiredCb = cb; return 1; };
    g_host.api2.unregister_callback = [](uint32_t kind, uintptr_t) -> int32_t {
        if (kind == XIAOHU_SCENE_CAPTURE) { g_host.sceneCaptureCb = nullptr; return 1; }
        return 0;
    };

    g_host.api3 = {};
    g_host.api3.prefix = g_host.api2;
    g_host.api3.prefix.prefix.size = sizeof(XiaohuModApiV3);
    g_host.api3.prefix.prefix.version = XIAOHU_MOD_API_VERSION_3;
    g_host.api3.on_pre_view = [](XiaohuPreViewCallback cb) -> int32_t { g_host.preViewCb = cb; return 1; };
    g_host.api3.view_capabilities = XIAOHU_VIEW_PRE_CULL | XIAOHU_VIEW_WITHOUT_TITLE_UI | XIAOHU_VIEW_TITLE_PUBLISHER;
    g_host.api3.present_without_title_ui = []() {};

    g_host.api4 = {};
    g_host.api4.prefix = g_host.api3;
    g_host.api4.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
    g_host.api4.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
    g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                     XIAOHU_SCENE_POSE_CAPTURE |
                                     XIAOHU_SCENE_PUPPET_PLAYBACK |
                                     XIAOHU_SCENE_POSE_OVERRIDE |
                                     XIAOHU_SCENE_WORLD_THEATRE |
                                     XIAOHU_SCENE_APPEARANCE |
                                     XIAOHU_SCENE_THEATRE_ISOLATION;
    g_host.api4.on_scene_capture = [](XiaohuSceneCaptureCallback cb, uint32_t, uint32_t) -> int32_t {
        g_host.sceneCaptureCb = cb;
        return 1;
    };
    g_host.api4.scene_enter = [](uint64_t expectedEpoch, uint32_t flags, uint64_t* outLease) -> int32_t {
        ++g_host.enterCalls;
        if (!outLease) return XIAOHU_SCENE_ENTER_REFUSED;
        *outLease = 0;
        if (g_host.activeLease || expectedEpoch != g_host.epoch.load()) return XIAOHU_SCENE_ENTER_REFUSED;
        g_host.lastTheatreFlags = flags;
        g_host.activeLease = ++g_host.nextLease;
        *outLease = g_host.activeLease;
        return XIAOHU_SCENE_ENTER_OK;
    };
    g_host.api4.scene_exit = [](uint64_t leaseId) -> int32_t {
        ++g_host.exitCalls;
        if (!g_host.activeLease || leaseId != g_host.activeLease) return 0;
        for (auto& kv : g_host.puppets) {
            kv.second.destroyed = true;
            kv.second.status = -1;
        }
        g_host.activeLease = 0;
        return 1;
    };
    g_host.api4.puppet_create = [](uint64_t leaseId, const XiaohuPuppetDesc* desc, uint64_t* outId) -> int32_t {
        ++g_host.createCalls;
        if (!outId || !desc || desc->size != sizeof(XiaohuPuppetDesc) || !g_host.activeLease || leaseId != g_host.activeLease)
            return 0;
        *outId = 0;
        SynthDirectorHost::FakePuppet p{};
        p.id = ++g_host.nextPuppet;
        p.desc = *desc;
        p.pollsLeft = g_host.delayPolls;
        p.status = (g_host.delayPolls > 0) ? 0 : ((desc->model_hash == g_host.invalidModelHash) ? -1 : 1);
        g_host.puppets.emplace(p.id, p);
        *outId = p.id;
        return 1;
    };
    g_host.api4.puppet_status = [](uint64_t leaseId, uint64_t pid) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease) return -1;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return -1;
        if (it->second.status == 0) {
            if (it->second.pollsLeft > 0) --it->second.pollsLeft;
            if (it->second.pollsLeft == 0)
                it->second.status = (it->second.desc.model_hash == g_host.invalidModelHash) ? -1 : 1;
        }
        return it->second.status;
    };
    g_host.api4.puppet_destroy = [](uint64_t leaseId, uint64_t pid) -> int32_t {
        ++g_host.destroyCalls;
        if (!g_host.activeLease || leaseId != g_host.activeLease) return 0;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        it->second.destroyed = true;
        it->second.status = -1;
        return 1;
    };
    g_host.api4.scene_apply_frame = [](uint64_t leaseId, uint64_t serial,
                                       const XiaohuPuppetPose* poses, uint32_t count,
                                       const int32_t* cal8, uint32_t wf, uint32_t wt, float wb) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease) return 0;
        SynthDirectorHost::AppliedFrame a{};
        a.lease = leaseId;
        a.serial = serial;
        if (poses && count) {
            a.poses.assign(poses, poses + count);
            a.bones.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                if (poses[i].bone_count && poses[i].bones)
                    a.bones[i].assign(poses[i].bones, poses[i].bones + poses[i].bone_count);
            }
        }
        if (cal8) {
            a.hasCalendar = true;
            std::copy_n(cal8, 8, a.calendar.begin());
        }
        a.weatherFrom = wf;
        a.weatherTo = wt;
        a.weatherBlend = wb;
        g_host.applied.push_back(std::move(a));
        return 1;
    };
    g_host.api4.puppet_set_appearance = [](uint64_t leaseId, uint64_t pid, const XiaohuEntityAppearance* app) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease || !app) return 0;
        auto it = g_host.puppets.find(pid);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        g_host.appearances.push_back({leaseId, pid, *app});
        return 1;
    };
    g_host.api4.query_model_valid = [](uint64_t modelHash, uint32_t kind) -> int32_t {
        ++g_host.queryModelCalls;
        if (modelHash == g_host.invalidModelHash || modelHash == 0) return 0;
        if (kind == XIAOHU_ACTOR_PED || kind == XIAOHU_ACTOR_VEHICLE || kind == XIAOHU_ACTOR_PROP) return 1;
        return 0;
    };
    g_host.api4.list_weather_hashes = [](uint32_t* out, uint32_t cap) -> uint32_t {
        ++g_host.listWeatherCalls;
        static constexpr uint32_t kWeathers[3] = {0x99887766u, 0x55443322u, 0x11223344u};
        if (out && cap > 0) {
            const uint32_t n = std::min<uint32_t>(cap, 3u);
            for (uint32_t i = 0; i < n; ++i) out[i] = kWeathers[i];
            return n;
        }
        return 3u;
    };
    g_host.api4.puppet_play_anim = [](uint64_t, uint64_t, uint64_t, uint64_t, uint32_t, float) -> int32_t {
        return 0;
    };
}

// Gives init_host's host the props of today's one. The ground is at z = 3.9.
void add_props_to_host() {
    g_host.api4.scene_capabilities |= XIAOHU_SCENE_PROP_PUPPETS | XIAOHU_SCENE_DIRECTOR_QUERIES;
    g_host.api4.puppet_snap_to_ground = [](uint64_t, uint64_t) -> int32_t { return 1; };
    g_host.api4.puppet_snap_result = [](uint64_t, uint64_t pid, XiaohuTransform* out) -> int32_t {
        for (auto f = g_host.applied.rbegin(); f != g_host.applied.rend(); ++f)
            for (const auto& p : f->poses)
                if (p.puppet_id == pid) {
                    *out = p.transform;
                    if (out->pos[2] - 3.9f > 10.0f) return -1;
                    out->pos[2] = 3.9f;
                    return 1;
                }
        return -1;
    };
}

struct WarpScreen {
    unsigned width{256}, height{144};
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    uint64_t frameIndex{0};
    uint64_t stepNs{50000000ULL};

    WarpScreen() {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
        assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
        assert(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
        D3D12_COMMAND_QUEUE_DESC q{};
        assert(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
        assert(SUCCEEDED(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc))));
        assert(SUCCEEDED(device->CreateCommandList(0, q.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.Width = width; rd.Height = height;
        rd.MipLevels = rd.DepthOrArraySize = rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        assert(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&target))));
        D3D12_DESCRIPTOR_HEAP_DESC rtvd{};
        rtvd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvd.NumDescriptors = 1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&rtvd, IID_PPV_ARGS(&rtv))));
        device->CreateRenderTargetView(target.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
        assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
        assert(SUCCEEDED(list->Close()));
    }

    void tick(float camX = -2395.0f, float camY = -5668.0f, float camZ = 5.5f) {
        ++frameIndex;
        const uint64_t ts = frameIndex * stepNs;
        if (g_host.preViewCb) {
            XiaohuViewPose vp{{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, -1.0f, 0.0f},
                              {camX, camY, camZ}, 60.0f};
            g_host.preViewCb(frameIndex, &vp);
        }
        if (g_host.sceneCaptureCb) {
            XiaohuBoneQts bones[5]{};
            for (int b = 0; b < 5; ++b) {
                bones[b].quat[3] = 1.0f;
                bones[b].trans[2] = 0.25f * float(b);
                bones[b].scale[0] = bones[b].scale[1] = bones[b].scale[2] = 1.0f;
            }
            XiaohuEntitySample ents[3]{};
            // 0: local player ped
            ents[0].stable_id = 1001;
            ents[0].model_hash = 0xAA11223344556601ULL;
            ents[0].kind = XIAOHU_ACTOR_PED;
            ents[0].outfit_or_flags = 55;
            ents[0].seat_or_slot = -3;
            ents[0].bone_count = 5;
            ents[0].bone_offset = 0;
            ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
            ents[0].transform.axes[0][0] = 1.0f;
            ents[0].transform.axes[1][1] = 1.0f;
            ents[0].transform.axes[2][2] = 1.0f;
            ents[0].transform.pos[0] = -2395.5f;
            ents[0].transform.pos[1] = -5664.25f;
            ents[0].transform.pos[2] = 4.7f;
            // 1: ambient ped
            ents[1].stable_id = 1002;
            ents[1].model_hash = 0xAA11223344556602ULL;
            ents[1].kind = XIAOHU_ACTOR_PED;
            ents[1].seat_or_slot = -3;
            ents[1].transform.axes[0][0] = 1.0f;
            ents[1].transform.axes[1][1] = 1.0f;
            ents[1].transform.axes[2][2] = 1.0f;
            ents[1].transform.pos[0] = -2393.0f;
            ents[1].transform.pos[1] = -5663.0f;
            ents[1].transform.pos[2] = 4.7f;
            // 2: vehicle
            ents[2].stable_id = 2001;
            ents[2].model_hash = 0xBB11223344556603ULL;
            ents[2].kind = XIAOHU_ACTOR_VEHICLE;
            ents[2].seat_or_slot = -3;
            ents[2].transform.axes[0][0] = 1.0f;
            ents[2].transform.axes[1][1] = 1.0f;
            ents[2].transform.axes[2][2] = 1.0f;
            ents[2].transform.pos[0] = -2390.0f;
            ents[2].transform.pos[1] = -5662.0f;
            ents[2].transform.pos[2] = 4.5f;

            uint64_t layouts[3] = {0x99990001ULL, 0, 0};
            XiaohuSceneSnapshot snap{};
            snap.size = sizeof(snap);
            snap.flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER |
                         XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                         XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
            snap.session_epoch = g_host.epoch.load();
            snap.tick_id = frameIndex;
            snap.timestamp_ns = ts;
            snap.calendar[0] = 1; snap.calendar[1] = 15; snap.calendar[2] = 5; snap.calendar[3] = 2026;
            snap.calendar[4] = 9; snap.calendar[5] = 15; snap.calendar[6] = 0; snap.calendar[7] = 0;
            snap.weather_from = 0x5A112233u;
            snap.weather_to = 0x5A112233u;
            snap.weather_blend = 0.0f;
            snap.entity_count = 3;
            snap.entities = ents;
            snap.bone_count = 5;
            snap.bones = bones;
            snap.entity_bone_layouts = layouts;
            g_host.sceneCaptureCb(&snap);
        }
        assert(SUCCEEDED(alloc->Reset()));
        assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        const float color[4]{0.2f, 0.3f, 0.5f, 1.0f};
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(), color, 0, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        XiaohuPresent p{device.Get(), queue.Get(), target.Get(), list.Get(),
                        width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 0,
                        frameIndex, ts};
        if (g_host.presentCb) g_host.presentCb(&p);
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList* cls[] = {list.Get()};
        queue->ExecuteCommandLists(1, cls);
        assert(SUCCEEDED(queue->Signal(fence.Get(), frameIndex)));
        if (fence->GetCompletedValue() < frameIndex) {
            HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            fence->SetEventOnCompletion(frameIndex, ev);
            WaitForSingleObject(ev, 5000);
            CloseHandle(ev);
        }
        if (g_host.retiredCb) g_host.retiredCb(frameIndex, 1);
    }
};

void set_test_script(const std::string& script) {
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());
}

void test_full_director_workflow() {
    init_host();
    g_host.reset();

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_full";
    std::error_code ec;
    fs::remove_all(root, ec);

    const std::string script =
        "f3 record start; "
        "f10 record stop; "
        "f14 editor on; "
        "f16 clip open_latest; "
        "f18 director new ParkingLotTake; "
        "f19 director cast player; "
        "f20 director cast ped; "
        "f21 director cast vehicle; "
        "f22 director validate ped 0x1111222233334444; "
        "f26 director validate ped 0xDEAD00000000BAD1; "
        "f30 director rehearse; "
        "f34 freecam on; "
        "f36 move 2.0 1.5 0.5 25; "
        "f39 director place 1 camera dist=4.0; "
        "f40 director heading 2 -90; "
        "f41 director pose 1 player time=0.2; "
        "f42 director appearance 3 primary=42 secondary=7 dirt=0.35; "
        "f43 director weather observed to=0x778899AA blend=0.5; "
        "f44 director time 18:30; "
        "f45 director save ParkingLotTake; "
        "f46 director action; "
        "f54 director cut; "
        "f56 freecam off; "
        "f58 director teardown; "
        "f60 director new Blank; "
        "f62 director load ParkingLotTake; "
        "f64 editor off";
    set_test_script(script);

    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 95; ++i) screen.tick();
    }

    if (!g_host.hasLog("TEST clip_open_latest ok"))
        for (const auto& line : g_host.logs)
            if (line.rfind("TEST ", 0) == 0) std::cerr << line << std::endl;
    assert(g_host.hasLog("TEST record_start ok"));
    assert(g_host.hasLog("TEST record_stop ok"));
    assert(g_host.hasLog("TEST clip_open_latest ok"));
    assert(g_host.hasLog("TEST director_new ok f=18"));
    assert(g_host.hasLog("TEST director_cast ok f=19"));
    assert(g_host.hasLog("TEST director_cast ok f=20"));
    assert(g_host.hasLog("TEST director_cast ok f=21"));
    assert(g_host.hasLog("TEST director_validate ok f=22"));
    assert(g_host.findLog("TEST director_validate ok f=22").find("result=valid") != std::string::npos);
    assert(g_host.hasLog("TEST director_validate ok f=26"));
    assert(g_host.findLog("TEST director_validate ok f=26").find("result=invalid") != std::string::npos);
    assert(g_host.hasLog("TEST director_rehearse ok f=30"));
    assert(g_host.findLog("TEST director_rehearse ok f=30").find("ready=3") != std::string::npos);
    assert(g_host.hasLog("TEST freecam_on ok f=34"));
    assert(g_host.hasLog("TEST director_place ok f=39"));
    assert(g_host.hasLog("TEST director_heading ok f=40"));
    assert(g_host.hasLog("TEST director_pose ok f=41"));
    assert(g_host.findLog("TEST director_pose ok f=41").find("bones=5") != std::string::npos);
    assert(g_host.hasLog("TEST director_appearance ok f=42"));
    assert(g_host.hasLog("TEST director_weather ok f=43"));
    assert(g_host.hasLog("TEST director_time ok f=44"));
    assert(g_host.hasLog("TEST director_save ok f=45"));
    assert(g_host.hasLog("TEST director_action ok f=46"));
    assert(g_host.hasLog("TEST director_cut ok f=54"));
    assert(g_host.hasLog("TEST director_teardown ok f=58"));
    assert(g_host.hasLog("TEST director_load ok f=62"));
    assert(g_host.findLog("TEST director_load ok f=62").find("actors=3") != std::string::npos);

    // Verify scene file exists on disk and contains all 3 actors + pose + weather + time.
    director::DirectorScene reloaded{};
    std::string err;
    assert(director::load_scene(root, "ParkingLotTake", reloaded, err));
    assert(reloaded.actors.size() == 3);
    assert(reloaded.actors[0].pose.active && reloaded.actors[0].pose.bones.size() == 5);
    assert(reloaded.weather.overrideEnabled && reloaded.weather.weatherFrom == 0x5A112233u && reloaded.weather.weatherTo == 0x778899AAu);
    assert(reloaded.time.overrideEnabled && reloaded.time.hour == 18 && reloaded.time.minute == 30);

    // Verify Action recorded a second clip in <root>/clips!
    size_t clipCount = 0;
    for (const auto& entry : fs::directory_iterator(root / L"clips")) {
        if (entry.path().extension() == L".vclip") ++clipCount;
    }
    assert(clipCount >= 2);

    // Verify host received pose bones, appearance, weather/time, and full clean teardown (0 live puppets, 0 active lease, restored clock 09:15).
    bool sawStagedBonesAndWorld = false;
    for (const auto& af : g_host.applied) {
        if (af.poses.size() == 3 && !af.bones.empty() && af.bones[0].size() == 5 &&
            af.hasCalendar && af.calendar[4] == 18 && af.calendar[5] == 30 &&
            af.weatherFrom == 0x5A112233u && af.weatherTo == 0x778899AAu) {
            sawStagedBonesAndWorld = true;
            break;
        }
    }
    assert(sawStagedBonesAndWorld);
    assert(!g_host.appearances.empty());
    assert(g_host.activeLease == 0);
    assert(g_host.livePuppets() == 0);
    assert(!g_host.applied.empty() && g_host.applied.back().hasCalendar &&
           g_host.applied.back().calendar[4] == 9 && g_host.applied.back().calendar[5] == 15);

    fs::remove_all(root, ec);
}

void test_props_from_script() {
    init_host();
    g_host.reset();
    add_props_to_host();
    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_props";
    std::error_code ec;
    fs::remove_all(root, ec);
    set_test_script(
        "f3 director new PropTake; "
        "f4 director cast player pos=-2395,-5664,4.7; "
        "f5 director cast prop model=0xffd55382f29e7638 pos=-2394,-5662,5.2 heading=45 ground; "
        "f6 director cast prop pos=-2393,-5662,40; "
        "f7 director snap 2; "
        "f8 director rehearse; "
        "f14 director turn 2 up=0.5 rot=0,0,90; "
        "f16 director snap 2; "
        "f20 director snap 3; "
        "f24 director attach 2 1 right_hand offset=0.05,0,0.02; "
        "f26 director snap 2; "
        "f28 director attach 2 3 right_hand; "
        "f29 director save PropTake; "
        "f30 director remove 3; "
        "f31 director attach 2 none; "
        "f33 director pick; "
        "f35 director teardown; "
        "f37 director load PropTake");
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));
        WarpScreen screen;
        for (int i = 0; i < 90; ++i) {
            screen.tick();
            if (g_host.hasLog("TEST director_load ok")) break;
        }
    }
    const auto is = [](const char* tag, const char* part) {
        const auto line = g_host.findLog(tag);
        if (line.find(part) == std::string::npos) std::cerr << tag << " wants " << part << ": " << line << "\n";
        return line.find(part) != std::string::npos;
    };
    assert(is("TEST director_cast ok f=5", "kind=prop"));
    assert(is("TEST director_cast ok f=6", "model=0x")); // the first prop of the shelf
    assert(is("TEST director_snap fail f=7", "rehearsal"));
    assert(is("TEST director_rehearse ok f=8", "ready=3"));
    // f5 asked for the ground: it was set down by itself once it stood in the world.
    assert(is("TEST director_turn ok f=14", "z=4.40"));
    assert(is("TEST director_snap ok f=16", "ground=1 moved_z=-0.50"));
    assert(is("TEST director_snap fail f=20", "ground=0"));
    assert(is("TEST director_attach ok f=24", "slot=right_hand"));
    assert(is("TEST director_snap fail f=26", "held"));
    assert(is("TEST director_attach fail f=28", "Only a person"));
    assert(is("TEST director_remove ok f=30", "actors=2"));
    assert(g_host.hasLog("TEST director_attach ok f=31"));
    assert(is("TEST director_pick fail f=33", "No prop"));
    assert(is("TEST director_load ok", "actors=3"));
    bool held = false;
    for (const auto& f : g_host.applied)
        for (const auto& p : f.poses)
            held |= p.pose_flags == XIAOHU_PUPPET_POSE_PROP_ATTACH && p.seat_or_slot == 1 && p.parent_puppet_id;
    assert(held);
    assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
    fs::remove_all(root, ec);
}

// The test steps of the run in the game: choice, by name, any, stop, report; saved and loaded.
void test_animations() {
    init_host();
    g_host.reset();
    install_fake_anims(g_host.api4);
    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_anims";
    std::error_code ec;
    fs::remove_all(root, ec);
    char waveGroup[16];
    std::snprintf(waveGroup, sizeof(waveGroup), "0x%08x", ready_made("wave").dict);
    set_test_script((std::string(
        "f3 director new AnimTake; "
        "f4 director cast player pos=-2395,-5664,4.7; "
        "f5 director rehearse; "
        "f8 director animreport tonight; "
        "f10 director anim selected wave; "
        "f12 director anim 1 odd@group/odd_clip rate=0.5 loop=0 hold=1; "
        "f14 director anim 1 dance; "
        "f16 director anim 1 any; "
        "f18 director anim 1 odd@group/nothing refuse=1; "
        "f20 director anim 1 ") + waveGroup + "/wave_b; "
        "f22 director save AnimTake; "
        "f24 director anim 1 stop; "
        "f26 director teardown; "
        "f28 director load AnimTake"));
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));
        WarpScreen screen;
        for (int i = 0; i < 400; ++i) {
            screen.tick();
            if (g_host.hasLog("TEST director_load ok")) break;
        }
    }
    const auto is = [](const char* tag, const char* part) {
        const auto line = g_host.findLog(tag);
        if (line.find(part) == std::string::npos) std::cerr << tag << " wants " << part << ": " << line << "\n";
        return line.find(part) != std::string::npos;
    };
    assert(is("TEST director_anim_report ok", "groups=3"));
    assert(is("TEST director_anim_report ok", "in_game=1"));
    assert(is("TEST director_anim_report ok", "tonight.txt"));
    assert(is("TEST director_anim ok f=10", "state=2 length=2.50"));
    assert(is("TEST director_anim ok f=12", "length=4.00"));
    assert(is("TEST director_anim fail f=14", "not_in_this_game"));
    assert(is("TEST director_anim ok f=16", "length=2.50"));
    assert(is("TEST director_anim ok f=18", "refusal=2"));
    assert(is("TEST director_anim ok f=20", "length=3.00"));
    assert(is("TEST director_anim ok f=24", "state=stopped"));
    assert(is("TEST director_load ok", "actors=1"));
    assert(g_anims.played.size() == 5 && g_anims.played[1].flags == XIAOHU_ANIM_HOLD_LAST_FRAME);
    assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
    fs::remove_all(root, ec);
}

void test_epoch_loss() {
    init_host();
    g_host.reset();

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_epoch";
    std::error_code ec;
    fs::remove_all(root, ec);

    // Epoch loss mid-action must automatically tear down lease and puppets.
    set_test_script("f3 director cast player; f5 director rehearse; f9 director action");
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 15; ++i) screen.tick();
        assert(g_host.activeLease != 0);
        assert(g_host.livePuppets() == 1);

        // Simulate session epoch loss (return to menu / online).
        g_host.epoch.store(0);
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease == 0);
        assert(g_host.livePuppets() == 0);
    }
    fs::remove_all(root, ec);
}

// While a scene is on the game cannot save: closing the editor ends it, and lets a take go
// on to its end first. A run of its own: the overlay is registered once in a process.
void test_close_editor() {
    init_host();
    g_host.reset();

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_close";
    std::error_code ec;
    fs::remove_all(root, ec);

    set_test_script("f3 director cast player; f5 director rehearse");
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 12; ++i) screen.tick();
        assert(g_host.activeLease != 0);
        ctrl.submit({replay_editor::ui::Action::closeEditor});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);

        ctrl.submit({replay_editor::ui::Action::directorAction});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease != 0);
        ctrl.submit({replay_editor::ui::Action::closeEditor});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease != 0);
        ctrl.submit({replay_editor::ui::Action::directorCut});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease != 0); // the window is back and keeps it
        ctrl.submit({replay_editor::ui::Action::closeEditor});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
    }
    fs::remove_all(root, ec);
}

// Flying in the Director's scene with the pad alone: A puts the chosen actor before the camera,
// View by itself brings the window back. M does the same as A.
void test_director_flight() {
    init_host();
    g_host.reset();
    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_flight";
    std::error_code ec;
    fs::remove_all(root, ec);
    set_test_script("f3 director cast player; f5 director rehearse");
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));
        WarpScreen screen;
        for (int i = 0; i < 12; ++i) screen.tick();
        assert(g_host.activeLease != 0);
        const auto where = [] {
            assert(!g_host.applied.empty() && !g_host.applied.back().poses.empty());
            const auto& t = g_host.applied.back().poses.front().transform;
            return std::array<float, 3>{t.pos[0], t.pos[1], t.pos[2]};
        };
        const auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
            return std::hypot(a[0] - b[0], a[1] - b[1]);
        };
        const auto key = [](unsigned vk, bool down) {
            XiaohuInput ev{1, down ? unsigned(WM_KEYDOWN) : unsigned(WM_KEYUP), 0, vk, 0, nullptr};
            return g_host.inputCb(&ev);
        };
        const auto windowOpen = [&] { const bool open = key('X', true) == 2; key('X', false); return open; };
        XiaohuPad pad{};
        const auto buttons = [&](uint32_t mask, float forward = 0) {
            pad.buttons = mask;
            pad.left_y = forward;
            XiaohuInput ev{2, 0, 0, 0, 0, &pad};
            g_host.inputCb(&ev);
            if (forward) Sleep(8); // the flight goes by the clock
            screen.tick();
        };
        ctrl.submit({replay_editor::ui::Action::toggleFreecam});
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(!windowOpen());
        buttons(0);
        const auto first = where();
        for (int i = 0; i < 60; ++i) buttons(0, 1.f); // away from where the actor was cast
        for (int i = 0; i < 20; ++i) buttons(0);
        assert(apart(first, where()) < .01f);
        buttons(freecam::kPadA); buttons(0);
        for (int i = 0; i < 4; ++i) screen.tick();
        const auto placed = where();
        assert(apart(first, placed) > .2f);
        for (int i = 0; i < 60; ++i) buttons(0, 1.f); // fly on
        for (int i = 0; i < 20; ++i) buttons(0);
        assert(apart(placed, where()) < .01f);
        key('M', true); screen.tick(); key('M', false);
        for (int i = 0; i < 4; ++i) screen.tick();
        assert(apart(placed, where()) > .2f);
        assert(!windowOpen());
        buttons(0); buttons(freecam::kPadBack); buttons(0);
        for (int i = 0; i < 6; ++i) screen.tick();
        assert(windowOpen() && g_host.activeLease != 0);
    }
    fs::remove_all(root, ec);
}

void test_no_host() {
    init_host();
    g_host.reset();
    g_host.disableStaging = true;

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_nohost";
    std::error_code ec;
    fs::remove_all(root, ec);

    // Host without v4 staging: draft save/load still works, rehearse refuses cleanly.
    set_test_script("f3 director new OfflineDraft; f4 director cast player; f5 director save OfflineDraft; f6 director rehearse");
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 12; ++i) screen.tick();
    }
    assert(g_host.hasLog("TEST director_save ok f=5"));
    assert(g_host.hasLog("TEST director_rehearse fail f=6"));
    assert(g_host.enterCalls == 0);

    fs::remove_all(root, ec);
}

void test_director_queries_wave4() {
    init_host();
    g_host.reset();
    g_host.enableDirectorQueries = true;
    g_host.api4.scene_capabilities |= XIAOHU_SCENE_DIRECTOR_QUERIES | XIAOHU_SCENE_CALENDAR_RESTORE;

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_queries";
    std::error_code ec;
    fs::remove_all(root, ec);

    // 1. Validate valid + invalid synchronously (0 leases/creates!), pick host weather from list_weather_hashes
    //    (0x99887766, NOT observed 0x5A112233!), reject all-invalid cast before rehearse, then cast valid & rehearse!
    set_test_script(
        "f3 director validate ped 0x1111222233334444; "
        "f4 director validate vehicle 0xDEAD00000000BAD1; "
        "f5 director weather host; "
        "f6 director new BadOnly; "
        "f7 director cast vehicle model=0xDEAD00000000BAD1; "
        "f8 director rehearse; "
        "f10 director new ValidScene; "
        "f11 director cast player; "
        "f12 director weather host; "
        "f13 director rehearse; "
        "f18 director teardown"
    );
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 32; ++i) {
            screen.tick();
            if (g_host.hasLog("TEST director_teardown ok")) break;
        }
    }

    assert(g_host.queryModelCalls >= 3);
    assert(g_host.listWeatherCalls >= 2);
    assert(g_host.hasLog("TEST director_validate ok f=3"));
    assert(g_host.findLog("TEST director_validate ok f=3").find("result=valid") != std::string::npos);
    assert(g_host.hasLog("TEST director_validate ok f=4"));
    assert(g_host.findLog("TEST director_validate ok f=4").find("result=invalid") != std::string::npos);
    // Host weather table entry 0x99887766 won over snapshot observed 0x5A112233!
    const auto wLog = g_host.findLog("TEST director_weather ok f=5");
    assert(wLog.find("from=0x99887766") != std::string::npos);
    // BadOnly scene refused BEFORE scene_enter!
    assert(g_host.hasLog("TEST director_rehearse fail f=8"));
    // ValidScene entered cleanly (only 1 enter call total, 0 probe leases!)
    assert(g_host.hasLog("TEST director_rehearse ok f=13"));
    assert(g_host.enterCalls == 1);
    assert(g_host.createCalls == 1);
    assert(g_host.hasLog("TEST director_teardown ok f=18"));
    assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);

    fs::remove_all(root, ec);
}

void test_director_export_parity(const fs::path& ffmpegPath) {
    init_host();
    g_host.reset();
    g_host.api4.scene_capabilities |= XIAOHU_SCENE_DIRECTOR_QUERIES | XIAOHU_SCENE_CALENDAR_RESTORE;

    const fs::path root = fs::temp_directory_path() / L"replay_director_ctrl_export";
    std::error_code ec;
    fs::remove_all(root, ec);

    // Director take -> Action/Cut -> teardown -> open take -> apply re-parity-100 look + title + codec -> 3D Replay export MP4!
    set_test_script(
        "f3 director new ParityTake; "
        "f4 director cast player; "
        "f5 director rehearse; "
        "f9 director action; "
        "f21 director cut; "
        "f24 director teardown; "
        "f26 editor on; "
        "f27 help on; "
        "f29 help off; "
        "f30 clip open_latest; "
        "f32 filter set teal_orange vignette=0.3; "
        "f33 cue title 0 350 x=0.5 y=0.8 size=0.07 align=center shadow=1 DIRECTOR CUT; "
        "f34 export options codec=h264_cpu quality=high; "
        "f35 scene enter; "
        "f38 scene export; "
        "f39 export wait; "
        "f42 scene exit; "
        "f44 editor off"
    );
    {
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10;
        mods->exportDefaults.fpsDenominator = 1;
        controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl.attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 400; ++i) {
            screen.tick();
            if (g_host.hasLog("TEST editor_off ok") || g_host.hasLog("TEST export_wait fail")) break;
            if (g_host.hasLog("TEST scene_export ok") && !g_host.hasLog("TEST export_wait ok")) Sleep(15);
        }
    }

    assert(g_host.hasLog("TEST director_action ok"));
    assert(g_host.hasLog("TEST director_cut ok"));
    assert(g_host.hasLog("TEST director_teardown ok"));
    assert(g_host.hasLog("TEST help ok f=27"));
    assert(g_host.hasLog("TEST help ok f=29"));
    assert(g_host.hasLog("TEST filter_set ok"));
    assert(g_host.hasLog("TEST cue_title ok"));
    assert(g_host.hasLog("TEST export_options ok"));
    assert(g_host.hasLog("TEST scene_enter ok"));
    assert(g_host.hasLog("TEST scene_export ok"));
    const auto expDone = g_host.findLog("TEST export_wait ok f=39");
    if (expDone.empty()) {
        for (const auto& l : g_host.logs) std::cerr << "LOG: " << l << "\n";
    }
    assert(!expDone.empty());
    assert(expDone.find("exists=1") != std::string::npos);
    assert(expDone.find("bytes=0 ") == std::string::npos);
    assert(expDone.find(".mp4") != std::string::npos);
    assert(g_host.hasLog("TEST scene_exit ok"));
    assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);

    fs::remove_all(root, ec);
}

} // namespace

extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t version) {
    if (version == 1) return &g_host.api1;
    if (version == 2) return &g_host.api2.prefix;
    if (version == 3) return &g_host.api3.prefix.prefix;
    if (version == 4) {
        if (g_host.disableStaging) return nullptr;
        return &g_host.api4.prefix.prefix.prefix;
    }
    return nullptr;
}

extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() {
    return g_host.epoch.load();
}

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? std::string(argv[1]) : std::string("full");
    if (mode == "epoch-loss") {
        test_epoch_loss();
    } else if (mode == "close-editor") {
        test_close_editor();
    } else if (mode == "flight") {
        test_director_flight();
    } else if (mode == "anims") {
        test_animations();
    } else if (mode == "no-host") {
        test_no_host();
    } else if (mode == "queries") {
        test_director_queries_wave4();
    } else if (mode == "props") {
        test_props_from_script();
    } else if (mode == "export-parity") {
        assert(argc >= 3);
        test_director_export_parity(fs::u8path(argv[2]));
    } else {
        test_full_director_workflow();
    }
    std::cout << "director_controller_test (" << mode << "): all assertions passed\n";
    return 0;
}
