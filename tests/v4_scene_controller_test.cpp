// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();
struct XiaohuPresentV2;
extern "C" __declspec(dllexport) int32_t xiaohu_on_present_v2(void (*)(const XiaohuPresentV2*));

#include "controller/controller.hpp"
#include "controller/recording_modules.hpp"
#include "picture/track.hpp"
#include "replay/clip_format.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/freecam/flight_input.hpp"
#include "replay/gallery.hpp"
#include "replay_editor/i18n.hpp"
#include "replay/marker_format.hpp"
#include "xiaohu_mod_api_v4.h"
#include "xiaohu_present_v2.h"
#include "replay/clip_world.hpp"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

using namespace replay;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

struct SynthHost {
    XiaohuModApi api1{};
    XiaohuModApiV2 api2{};
    XiaohuModApiV3 api3{};
    XiaohuModApiV3 api3NoTitle{};
    XiaohuModApiV4 api4{};
    XiaohuModApiV4 api4None{};

    bool lateAttachMode{false};
    bool disableScenePlayback{false};
    bool forcePuppetFail{false};
    std::atomic<bool> titleCameraReady{true};
    std::atomic<uint32_t> sceneCaps{
        XIAOHU_SCENE_ENTITY_CAPTURE | XIAOHU_SCENE_PUPPET_PLAYBACK | XIAOHU_SCENE_WORLD_THEATRE};
    std::atomic<bool> subscribedOffCallback{false};
    std::atomic<unsigned> refusedInCallback{0};
    std::atomic<unsigned> refusedCapsZero{0};

    std::atomic<uint64_t> epoch{100};
    XiaohuPresentCallback presentCb{};
    XiaohuInputCallback inputCb{};
    XiaohuRetiredCallback retiredCb{};
    XiaohuPreViewCallback preViewCb{};
    XiaohuSceneCaptureCallback sceneCaptureCb{};
    uint32_t captureMaxHz{}, captureMaxPose{};

    std::mutex logMutex;
    std::vector<std::string> logs;

    struct FakePuppet {
        uint64_t id{};
        XiaohuPuppetDesc desc{};
        int32_t pollsUntilReady{0};
        int32_t status{1};
        bool destroyed{};
    };
    struct Applied {
        uint64_t lease{};
        uint64_t serial{};
        std::vector<XiaohuPuppetPose> poses;
        std::vector<std::vector<XiaohuBoneQts>> bones;
        std::array<int32_t, 8> calendar{};
        uint32_t weatherFrom{}, weatherTo{};
    };
    bool speaksV2{false};       // a host that tells the colour space and gives depth pictures
    bool givesDepth{false};
    uint32_t pictureFlags{};    // what the editor said of its pass during the last Present
    unsigned depthAskedFrames{}, depthGivenFrames{};
    XiaohuPresentCallbackV2 presentV2Cb{};
    struct AppearanceCall {
        uint64_t lease{};
        uint64_t puppet{};
        int32_t statusAtCall{};
        XiaohuEntityAppearance app{};
    };
    struct PaintExtCall {
        uint64_t lease{};
        uint64_t puppet{};
        int32_t statusAtCall{};
        XiaohuVehiclePaintExt paint{};
    };

    bool enforceRealHostRules{false};
    bool worldNotReady{false};
    bool puppetsNeverReady{false};
    int32_t defaultDelayPolls{0};
    uint64_t failCreateModelHash{0};
    uint64_t failStatusModelHash{0};
    uint32_t lastTheatreFlags{0};

    uint64_t activeLease{};
    uint64_t nextLease{500};
    uint64_t nextPuppet{2000};
    unsigned enterCalls{}, exitCalls{}, createCalls{}, destroyCalls{}, unregisterSceneCalls{}, clockCalls{};
    unsigned propCreateAttempts{};
    unsigned preViewAppliedCount{}, preViewDeclinedCount{};
    std::map<uint64_t, FakePuppet> puppets;
    std::vector<Applied> applied;
    std::vector<AppearanceCall> appearanceCalls;
    std::vector<PaintExtCall> paintExtCalls;
    XiaohuViewPose lastPublishedView{};
    bool viewModified{};
    bool cleanUiRequested{};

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
    void resetState() {
        presentCb = nullptr;
        presentV2Cb = nullptr;
        speaksV2 = givesDepth = false;
        pictureFlags = 0;
        depthAskedFrames = depthGivenFrames = 0;
        inputCb = nullptr;
        retiredCb = nullptr;
        preViewCb = nullptr;
        sceneCaptureCb = nullptr;
        enforceRealHostRules = false;
        worldNotReady = false;
        puppetsNeverReady = false;
        defaultDelayPolls = 0;
        failCreateModelHash = 0;
        failStatusModelHash = 0;
        lastTheatreFlags = 0;
        activeLease = 0;
        puppets.clear();
        applied.clear();
        appearanceCalls.clear();
        paintExtCalls.clear();
        viewModified = false;
        cleanUiRequested = false;
        disableScenePlayback = false;
        forcePuppetFail = false;
        enterCalls = exitCalls = createCalls = destroyCalls = unregisterSceneCalls = clockCalls = 0;
        propCreateAttempts = 0;
        preViewAppliedCount = preViewDeclinedCount = 0;
        subscribedOffCallback.store(false);
        refusedInCallback.store(0);
        refusedCapsZero.store(0);
        std::lock_guard lock(logMutex);
        logs.clear();
    }
} g_host;

thread_local bool t_inModCallback = false;

void init_host_apis() {
    g_host.api1 = {};
    g_host.api1.size = sizeof(XiaohuModApi);
    g_host.api1.version = XIAOHU_MOD_API_VERSION;
    g_host.api1.on_present = [](XiaohuPresentCallback cb) -> int32_t { g_host.presentCb = cb; return 1; };
    g_host.api1.on_input = [](XiaohuInputCallback cb) -> int32_t { g_host.inputCb = cb; return 1; };
    g_host.api1.set_clock = [](uint32_t, float) -> int32_t { ++g_host.clockCalls; return 1; };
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
        if (kind == XIAOHU_SCENE_CAPTURE) {
            ++g_host.unregisterSceneCalls;
            g_host.sceneCaptureCb = nullptr;
            return 1;
        }
        return 0;
    };

    g_host.api3 = {};
    g_host.api3.prefix = g_host.api2;
    g_host.api3.prefix.prefix.size = sizeof(XiaohuModApiV3);
    g_host.api3.prefix.prefix.version = XIAOHU_MOD_API_VERSION_3;
    g_host.api3.on_pre_view = [](XiaohuPreViewCallback cb) -> int32_t { g_host.preViewCb = cb; return 1; };
    g_host.api3.view_capabilities = XIAOHU_VIEW_PRE_CULL | XIAOHU_VIEW_WITHOUT_TITLE_UI | XIAOHU_VIEW_TITLE_PUBLISHER;
    g_host.api3.present_without_title_ui = []() { g_host.cleanUiRequested = true; };

    // Matches apps/xiaohu/src/mod_api.rs API_V3 (pre-attach: 2 | 4 = 6, without TITLE_PUBLISHER = 8).
    g_host.api3NoTitle = g_host.api3;
    g_host.api3NoTitle.view_capabilities = XIAOHU_VIEW_PRE_CULL | XIAOHU_VIEW_WITHOUT_TITLE_UI;

    g_host.api4 = {};
    g_host.api4.prefix = g_host.api3;
    g_host.api4.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
    g_host.api4.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
    g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                     XIAOHU_SCENE_PUPPET_PLAYBACK |
                                     XIAOHU_SCENE_WORLD_THEATRE;
    g_host.api4.on_scene_capture = [](XiaohuSceneCaptureCallback cb, uint32_t hz, uint32_t maxPose) -> int32_t {
        if (t_inModCallback) {
            g_host.refusedInCallback.fetch_add(1);
            return 0;
        }
        if ((g_host.sceneCaps.load(std::memory_order_acquire) & XIAOHU_SCENE_ENTITY_CAPTURE) == 0) {
            g_host.refusedCapsZero.fetch_add(1);
            return 0;
        }
        g_host.sceneCaptureCb = cb;
        g_host.captureMaxHz = hz;
        g_host.captureMaxPose = maxPose;
        g_host.subscribedOffCallback.store(true, std::memory_order_release);
        return 1;
    };
    g_host.api4.scene_enter = [](uint64_t expectedEpoch, uint32_t flags, uint64_t* outLease) -> int32_t {
        ++g_host.enterCalls;
        if (!outLease) return XIAOHU_SCENE_ENTER_REFUSED;
        *outLease = 0;
        if (g_host.activeLease || expectedEpoch != g_host.epoch.load())
            return XIAOHU_SCENE_ENTER_REFUSED;
        if (g_host.worldNotReady)
            return XIAOHU_SCENE_ENTER_NOT_READY;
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
        if (!outId) return 0;
        *outId = 0;
        if (!g_host.activeLease || leaseId != g_host.activeLease || !desc || desc->size != sizeof(XiaohuPuppetDesc))
            return 0;
        if (desc->kind == XIAOHU_ACTOR_PROP) ++g_host.propCreateAttempts;
        if (g_host.enforceRealHostRules) {
            const size_t cap = (g_host.api4.scene_capabilities & XIAOHU_SCENE_CROWDS_AND_PROPS) ? 128 : 64;
            if (g_host.livePuppets() >= cap) return 0;
            if (desc->kind != XIAOHU_ACTOR_PED && desc->kind != XIAOHU_ACTOR_VEHICLE) return 0;
            if (desc->kind == XIAOHU_ACTOR_VEHICLE && desc->model_hash == 0) return 0;
        }
        if (g_host.failCreateModelHash && desc->model_hash == g_host.failCreateModelHash)
            return 0;
        SynthHost::FakePuppet p{};
        p.id = ++g_host.nextPuppet;
        p.desc = *desc;
        p.pollsUntilReady = g_host.defaultDelayPolls;
        p.status = (g_host.puppetsNeverReady || g_host.defaultDelayPolls > 0) ? 0 : 1;
        if (!g_host.puppetsNeverReady && p.status == 1 &&
            g_host.failStatusModelHash && desc->model_hash == g_host.failStatusModelHash) {
            p.status = -1;
        }
        g_host.puppets.emplace(p.id, p);
        *outId = p.id;
        return 1;
    };
    g_host.api4.puppet_status = [](uint64_t leaseId, uint64_t puppetId) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease) return -1;
        auto it = g_host.puppets.find(puppetId);
        if (it == g_host.puppets.end() || it->second.destroyed) return -1;
        if (g_host.forcePuppetFail) return -1;
        if (!g_host.puppetsNeverReady && it->second.status == 0) {
            if (it->second.pollsUntilReady > 0) --it->second.pollsUntilReady;
            if (it->second.pollsUntilReady == 0) {
                it->second.status = (g_host.failStatusModelHash &&
                                     it->second.desc.model_hash == g_host.failStatusModelHash) ? -1 : 1;
            }
        }
        return it->second.status;
    };
    g_host.api4.puppet_destroy = [](uint64_t leaseId, uint64_t puppetId) -> int32_t {
        ++g_host.destroyCalls;
        if (!g_host.activeLease || leaseId != g_host.activeLease) return 0;
        auto it = g_host.puppets.find(puppetId);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        it->second.destroyed = true;
        it->second.status = -1;
        return 1;
    };
    g_host.api4.scene_apply_frame = [](uint64_t leaseId, uint64_t serial,
                                       const XiaohuPuppetPose* poses, uint32_t count,
                                       const int32_t* calendar, uint32_t weatherFrom, uint32_t weatherTo,
                                       float) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease) return 0;
        SynthHost::Applied a{leaseId, serial, {}, {}};
        if (calendar) std::copy_n(calendar, 8, a.calendar.begin());
        a.weatherFrom = weatherFrom;
        a.weatherTo = weatherTo;
        if (poses && count) {
            a.poses.assign(poses, poses + count);
            a.bones.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                if (poses[i].bone_count && poses[i].bones)
                    a.bones[i].assign(poses[i].bones, poses[i].bones + poses[i].bone_count);
            }
        }
        g_host.applied.push_back(std::move(a));
        return 1;
    };
    g_host.api4.puppet_set_appearance = [](uint64_t leaseId, uint64_t puppetId,
                                           const XiaohuEntityAppearance* app) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease || !app) return 0;
        auto it = g_host.puppets.find(puppetId);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        g_host.appearanceCalls.push_back({leaseId, puppetId, it->second.status, *app});
        return 1;
    };
    g_host.api4.puppet_set_vehicle_paint = [](uint64_t leaseId, uint64_t puppetId,
                                              const XiaohuVehiclePaintExt* paint) -> int32_t {
        if (!g_host.activeLease || leaseId != g_host.activeLease || !paint) return 0;
        auto it = g_host.puppets.find(puppetId);
        if (it == g_host.puppets.end() || it->second.destroyed) return 0;
        g_host.paintExtCalls.push_back({leaseId, puppetId, it->second.status, *paint});
        return 1;
    };

    // Matches apps/xiaohu/src/mod_api.rs API_V4_NONE returned before mod_api::attach():
    // size=208, version=4, prefix.view_capabilities=6, scene_capabilities=0.
    g_host.api4None = g_host.api4;
    g_host.api4None.prefix = g_host.api3NoTitle;
    g_host.api4None.prefix.prefix.prefix.size = sizeof(XiaohuModApiV4);
    g_host.api4None.prefix.prefix.prefix.version = XIAOHU_MOD_API_VERSION_4;
    g_host.api4None.scene_capabilities = 0;
}

} // namespace
// Only the modes that set speaksV2 get the newer Present and its depth picture.
extern "C" __declspec(dllexport) int32_t xiaohu_on_present_v2(XiaohuPresentCallbackV2 cb) {
    if (!g_host.speaksV2) return 0;
    g_host.presentV2Cb = cb;
    return 1;
}
extern "C" __declspec(dllexport) uint32_t xiaohu_picture_pass_v1(uint32_t flags) {
    g_host.pictureFlags |= flags;
    return flags & 3u;
}
namespace {
struct WarpScreen {
    unsigned width{256}, height{144};
    DXGI_FORMAT format{DXGI_FORMAT_R8G8B8A8_UNORM};
    bool scenePattern{false};
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    uint64_t frameIndex{0};
    uint64_t stepNs{50000000ULL}; // 50 ms per frame => 20 Hz

    explicit WarpScreen(unsigned w = 256, unsigned h = 144,
                        DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM, bool pattern = false)
        : width(w), height(h), format(fmt), scenePattern(pattern) {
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
        rd.Format = format;
        rd.Width = width; rd.Height = height;
        rd.MipLevels = rd.DepthOrArraySize = rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        assert(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&target))));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv))));
        device->CreateRenderTargetView(target.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
        assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
    }

    ComPtr<ID3D12Resource> depth;
    ComPtr<ID3D12DescriptorHeap> depthRtv;
    void make_depth() { // about 50 m everywhere, recorded into the open list
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        auto rd = target->GetDesc();
        rd.Format = DXGI_FORMAT_R32_FLOAT;
        rd.Width = width / 2; rd.Height = height / 2;
        assert(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&depth))));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&depthRtv))));
        device->CreateRenderTargetView(depth.Get(), nullptr, depthRtv->GetCPUDescriptorHandleForHeapStart());
        const float far_[4]{.002f, 0, 0, 0};
        list->ClearRenderTargetView(depthRtv->GetCPUDescriptorHandleForHeapStart(), far_, 0, nullptr);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {depth.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        list->ResourceBarrier(1, &b);
    }
    void push_snapshot(uint64_t tick, float pedX, bool includeSecondPed = false) {
        if (!g_host.sceneCaptureCb) return;
        XiaohuEntitySample ents[3]{};
        ents[0].stable_id = 101;
        ents[0].model_hash = 0x101010ULL;
        ents[0].kind = XIAOHU_ACTOR_PED;
        ents[0].outfit_or_flags = 42;
        ents[0].seat_or_slot = -3;
        ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
        ents[0].transform = {{{1,0,0},{0,1,0},{0,0,1}}, {pedX, 1.0f, 0.0f}};

        ents[1].stable_id = 202;
        ents[1].model_hash = 0x202020ULL;
        ents[1].kind = XIAOHU_ACTOR_VEHICLE;
        ents[1].seat_or_slot = -3;
        ents[1].transform = {{{1,0,0},{0,1,0},{0,0,1}}, {pedX + 5.0f, -2.0f, 0.0f}};

        uint32_t count = 2;
        if (includeSecondPed) {
            ents[2].stable_id = 102;
            ents[2].model_hash = 0x102020ULL;
            ents[2].kind = XIAOHU_ACTOR_PED;
            ents[2].seat_or_slot = -3;
            ents[2].transform = {{{1,0,0},{0,1,0},{0,0,1}}, {pedX - 3.0f, 4.0f, 0.0f}};
            count = 3;
        }

        XiaohuSceneSnapshot snap{};
        snap.size = sizeof(XiaohuSceneSnapshot);
        snap.flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER;
        snap.session_epoch = g_host.epoch.load();
        snap.tick_id = tick;
        snap.timestamp_ns = (frameIndex + 1) * stepNs;
        snap.calendar[0] = 1; snap.calendar[1] = 1; snap.calendar[3] = 2026; snap.calendar[4] = 12;
        snap.weather_from = 1; snap.weather_to = 2; snap.weather_blend = 0.5f;
        snap.entity_count = count;
        snap.entities = ents;
        g_host.sceneCaptureCb(&snap);
    }

    void present_frame() {
        ++frameIndex;
        XiaohuViewPose view{{1,0,0},{0,0,1},{0,-1,0},{0,0,0},60.f};
        g_host.cleanUiRequested = false;
        if (g_host.preViewCb) {
            t_inModCallback = true;
            const int32_t applied = g_host.preViewCb(frameIndex, &view);
            t_inModCallback = false;
            if (applied) {
                ++g_host.preViewAppliedCount;
                g_host.lastPublishedView = view;
                if (std::fabs(view.position[0]) > 0.1f || std::fabs(view.position[2]) > 0.1f)
                    g_host.viewModified = true;
            } else {
                ++g_host.preViewDeclinedCount;
            }
        }
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        const auto rtvHandle = rtv->GetCPUDescriptorHandleForHeapStart();
        if (scenePattern) {
            // Render a high-contrast scene-like 16:9 viewport centered inside ultrawide (with pillarboxes
            // matching XIAOHU_RESOLUTION=1920x1080 on a 3440x1440 swapchain).
            const float black[4]{0.0f, 0.0f, 0.0f, 1.0f};
            list->ClearRenderTargetView(rtvHandle, black, 0, nullptr);
            const LONG viewW = std::min<LONG>(LONG(width), LONG(height) * 16 / 9);
            const LONG x0 = (LONG(width) - viewW) / 2;
            const LONG x1 = x0 + viewW;
            const LONG midY = LONG(height) / 2;
            const float sky[4]{0.85f, 0.56f, 0.36f, 1.0f};
            const D3D12_RECT skyRect{x0, 0, x1, midY};
            list->ClearRenderTargetView(rtvHandle, sky, 1, &skyRect);
            const float road[4]{0.26f, 0.30f, 0.38f, 1.0f};
            const D3D12_RECT roadRect{x0, midY, x1, LONG(height)};
            list->ClearRenderTargetView(rtvHandle, road, 1, &roadRect);
            const float sun[4]{0.98f, 0.86f, 0.44f, 1.0f};
            const D3D12_RECT sunRect{x0 + viewW * 3 / 8, midY - LONG(height) / 5, x0 + viewW * 5 / 8, midY};
            list->ClearRenderTargetView(rtvHandle, sun, 1, &sunRect);
            const float actor[4]{0.88f, 0.22f, 0.20f, 1.0f};
            const D3D12_RECT actorRect{x0 + viewW * 45 / 100, midY - LONG(height) / 10, x0 + viewW * 55 / 100, midY + LONG(height) / 5};
            list->ClearRenderTargetView(rtvHandle, actor, 1, &actorRect);
            const float pickup[4]{0.14f, 0.24f, 0.52f, 1.0f};
            const D3D12_RECT vehRect{x0 + viewW * 35 / 100, midY + LONG(height) / 8, x0 + viewW * 65 / 100, LONG(height) * 85 / 100};
            list->ClearRenderTargetView(rtvHandle, pickup, 1, &vehRect);
        } else {
            const float color[4]{0.2f, 0.4f, 0.6f, 1.0f};
            list->ClearRenderTargetView(rtvHandle, color, 0, nullptr);
        }
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);

        XiaohuPresent p{device.Get(), queue.Get(), target.Get(), list.Get(),
                        width, height, static_cast<uint32_t>(format), 0,
                        frameIndex, frameIndex * stepNs};
        if (g_host.presentV2Cb) {
            XiaohuPresentV2 v2{};
            v2.size = sizeof(v2);
            v2.frame = p;
            v2.color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
            // The first picture comes a few frames after it was asked for.
            g_host.depthAskedFrames = (g_host.pictureFlags & XIAOHU_PICTURE_DEPTH) ? g_host.depthAskedFrames + 1 : 0;
            if (g_host.givesDepth && g_host.depthAskedFrames > 3) {
                if (!depth) make_depth();
                ++g_host.depthGivenFrames;
                v2.depth = depth.Get();
                v2.depth_width = width / 2;
                v2.depth_height = height / 2;
                v2.depth_near = .1f;
                v2.depth_far = 1000.f;
                v2.depth_flags = 1;
                v2.vertical_fov = 1.f;
            }
            v2.picture_width = width;
            v2.picture_height = height;
            g_host.pictureFlags = 0;
            t_inModCallback = true;
            g_host.presentV2Cb(&v2);
            t_inModCallback = false;
        } else if (g_host.presentCb) {
            t_inModCallback = true;
            g_host.presentCb(&p);
            t_inModCallback = false;
        }
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        assert(SUCCEEDED(queue->Signal(fence.Get(), frameIndex)));
        assert(SUCCEEDED(fence->SetEventOnCompletion(frameIndex, nullptr)));
        if (g_host.retiredCb) g_host.retiredCb(frameIndex, 1);
        assert(SUCCEEDED(alloc->Reset()));
        assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        Sleep(4);
    }
};

__declspec(noinline) void run_codecs_filters_still(const fs::path& root, const fs::path& ffmpegPath,
                                                   const fs::path& ffprobePath) {
    // Verify 3D Replay exports honor chosen codec & container (H264Nvenc, HevcNvenc, Av1Nvenc, Ffv1),
    // apply SDR filters (noir + vignette + 180 deg blur + 2.39:1 letterbox + light grain + chapters),
    // overlay cues (styled title + transition), and live 3D Replay PNG still capture!
    g_host.resetState();
    auto runCapture = [](const std::wstring& cmdLine) -> std::string {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE r = nullptr, w = nullptr;
        assert(CreatePipe(&r, &w, &sa, 0));
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{}; si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = w; si.hStdError = w;
        PROCESS_INFORMATION pi{};
        std::wstring mutableCmd = cmdLine;
        assert(CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                              CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
        CloseHandle(w);
        std::string out;
        char buf[512];
        DWORD n = 0;
        while (ReadFile(r, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
        CloseHandle(r);
        WaitForSingleObject(pi.hProcess, 15000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        assert(code == 0);
        return out;
    };
    auto extractOutputPath = [](const std::string& logLine) -> fs::path {
        const auto pos = logLine.find("output=");
        assert(pos != std::string::npos);
        const size_t start = pos + 7;
        size_t end = logLine.find(' ', start);
        if (end == std::string::npos) end = logLine.size();
        return fs::u8path(logLine.substr(start, end - start));
    };

    const std::string script =
        "f2 record start; "
        "f14 record stop; "
        "f22 editor on; "
        "f24 clip open_latest; "
        "f25 marker3d add 0.10 free pos=1,2,3; "
        "f26 cue title 0 800 x=0.5 y=0.5 size=0.08 align=center shadow=1 Styled 3D Title; "
        "f27 cue transition wipe_left 150 450; "
        "f28 filter set noir vignette=0.4; "
        "f29 export options codec=h264_nvenc quality=high preset=original blur=180 letterbox=2.39 grain=light chapters=1; "
        "f30 scene enter; "
        "f32 scene seek 0.10; "
        "f34 scene still; "
        "f38 scene export; "
        "f40 export wait; "
        "f44 filter set original vignette=0; "
        "f45 export options codec=hevc_nvenc quality=medium blur=off letterbox=off grain=off chapters=0; "
        "f46 scene export; "
        "f48 export wait; "
        "f50 export options codec=av1_nvenc quality=low settle=2; "
        "f52 scene export; "
        "f54 export wait; "
        "f56 export options codec=ffv1; "
        "f58 scene export; "
        "f60 export wait; "
        "f62 scene exit";
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

    auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
    mods->exportDefaults.ffmpeg = ffmpegPath;
    mods->exportDefaults.fpsNumerator = 10;
    mods->exportDefaults.fpsDenominator = 1;
    {
        auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl->attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 360; ++i) {
            screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f);
            screen.present_frame();
            if (g_host.hasLog("TEST scene_exit ok") || g_host.hasLog("TEST export_wait fail")) break;
        }

        assert(!g_host.hasLog("TEST export_wait fail"));
        assert(g_host.hasLog("TEST export_options ok f=29 "));
        assert(g_host.hasLog("TEST filter_set ok f=28 "));
        assert(g_host.hasLog("TEST cue_transition ok f=27 "));
        assert(g_host.hasLog("TEST scene_still ok f=34 "));

        // settle=2: two pictures of every moment go by before one is taken.
        const auto settledFilm = g_host.findLog("TEST export_wait ok f=54 ");
        const auto number = [&](const char* name) {
            const auto at = settledFilm.find(name);
            return at == std::string::npos ? 0 : std::atoi(settledFilm.c_str() + at + std::strlen(name));
        };
        assert(number(" total=") > 0 && number(" waited_frames=") >= 3 * number(" total=") - 3);

        // 1. Verify H.264 NVENC .mp4 + noir filter + 2.39:1 letterbox + chapters!
        const auto h264Done = g_host.findLog("TEST export_wait ok f=40 ");
        assert(!h264Done.empty());
        const fs::path h264File = extractOutputPath(h264Done);
        assert(h264File.extension() == L".mp4" && fs::file_size(h264File) > 500);
        if (fs::exists(ffprobePath)) {
            const std::string codec = runCapture(L"\"" + ffprobePath.wstring() +
                L"\" -v error -select_streams v:0 -show_entries stream=codec_name -of default=nw=1:nk=1 \"" +
                h264File.wstring() + L"\"");
            assert(codec.find("h264") != std::string::npos);
            const std::string chaps = runCapture(L"\"" + ffprobePath.wstring() +
                L"\" -v error -show_chapters -of default=nw=1 \"" + h264File.wstring() + L"\"");
            assert(chaps.find("TAG:title=") != std::string::npos);
        }
        {
            const fs::path raw = root / L"h264_frame0.rgb";
            runCapture(L"\"" + ffmpegPath.wstring() + L"\" -v error -y -i \"" + h264File.wstring() +
                L"\" -vframes 1 -f rawvideo -pix_fmt rgb24 \"" + raw.wstring() + L"\"");
            std::ifstream in(raw, std::ios::binary);
            std::vector<uint8_t> rgb((std::istreambuf_iterator<char>(in)), {});
            assert(rgb.size() == 256u * 144u * 3u);
            const size_t topIdx = (2u * 256u + 10u) * 3u;
            assert(rgb[topIdx] < 20 && rgb[topIdx + 1] < 20 && rgb[topIdx + 2] < 20);
            const size_t midIdx = (72u * 256u + 20u) * 3u;
            const int rgDiff = std::abs(int(rgb[midIdx]) - int(rgb[midIdx + 1]));
            const int gbDiff = std::abs(int(rgb[midIdx + 1]) - int(rgb[midIdx + 2]));
            assert(rgDiff < 18 && gbDiff < 18);
            assert(rgb[midIdx] > 35);
        }

        // 2. Verify HEVC NVENC .mp4!
        const auto hevcDone = g_host.findLog("TEST export_wait ok f=48 ");
        assert(!hevcDone.empty());
        const fs::path hevcFile = extractOutputPath(hevcDone);
        assert(hevcFile.extension() == L".mp4" && fs::file_size(hevcFile) > 500);
        if (fs::exists(ffprobePath)) {
            const std::string codec = runCapture(L"\"" + ffprobePath.wstring() +
                L"\" -v error -select_streams v:0 -show_entries stream=codec_name -of default=nw=1:nk=1 \"" +
                hevcFile.wstring() + L"\"");
            assert(codec.find("hevc") != std::string::npos);
        }

        // 3. Verify AV1 NVENC .mp4!
        const auto av1Done = g_host.findLog("TEST export_wait ok f=54 ");
        assert(!av1Done.empty());
        const fs::path av1File = extractOutputPath(av1Done);
        assert(av1File.extension() == L".mp4" && fs::file_size(av1File) > 500);
        if (fs::exists(ffprobePath)) {
            const std::string codec = runCapture(L"\"" + ffprobePath.wstring() +
                L"\" -v error -select_streams v:0 -show_entries stream=codec_name -of default=nw=1:nk=1 \"" +
                av1File.wstring() + L"\"");
            assert(codec.find("av1") != std::string::npos);
        }

        // 4. Verify FFV1 .mkv!
        const auto ffv1Done = g_host.findLog("TEST export_wait ok f=60 ");
        assert(!ffv1Done.empty());
        const fs::path ffv1File = extractOutputPath(ffv1Done);
        assert(ffv1File.extension() == L".mkv" && fs::file_size(ffv1File) > 500);
        if (fs::exists(ffprobePath)) {
            const std::string codec = runCapture(L"\"" + ffprobePath.wstring() +
                L"\" -v error -select_streams v:0 -show_entries stream=codec_name -of default=nw=1:nk=1 \"" +
                ffv1File.wstring() + L"\"");
            assert(codec.find("ffv1") != std::string::npos);
        }

        // 5. Verify live 3D Replay PNG still exists with PNG signature!
        fs::path still3d;
        if (fs::exists(root / "stills")) {
            for (const auto& entry : fs::directory_iterator(root / "stills")) {
                if (entry.path().extension() == L".png") { still3d = entry.path(); break; }
            }
        }
        assert(!still3d.empty() && fs::file_size(still3d) > 100);
        {
            std::ifstream png(still3d, std::ios::binary);
            unsigned char sig[8]{};
            assert(png.read(reinterpret_cast<char*>(sig), 8));
            const unsigned char expected[8]{0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};
            assert(std::memcmp(sig, expected, 8) == 0);
        }
        assert(g_host.hasLog("TEST scene_exit ok"));
    }
}

bool press_freecam() {
    XiaohuInput ctrlDown{1, WM_KEYDOWN, 0, VK_LCONTROL, 0, nullptr}, ctrlUp{1, WM_KEYUP, 0, VK_LCONTROL, 0, nullptr};
    XiaohuInput down{1, WM_KEYDOWN, 0, VK_F2, 0, nullptr}, up{1, WM_KEYUP, 0, VK_F2, 0, nullptr};
    g_host.inputCb(&ctrlDown);
    const bool taken = g_host.inputCb(&down) && g_host.inputCb(&up);
    g_host.inputCb(&ctrlUp);
    return taken;
}

// The game takes the scene away while the player flies in it with the window closed: a mission,
// another game read. The camera and the controls go back at once and the player is told.
__declspec(noinline) void run_scene_lost(const fs::path& root) {
    namespace ui = replay_editor::ui;
    using ui::Action;
    std::vector<tracks::TimedFrame> frames;
    for (int i = 0; i <= 400; ++i) {
        tracks::TimedFrame tf{};
        tf.time_us = uint64_t(i) * 50000ULL;
        tf.frame.generation = 100;
        tf.frame.tick_id = uint64_t(i + 1);
        tf.frame.has_v2_scene = true;
        tf.frame.camera = replay_editor::camera::Pose{{1,0,0}, {0,0,1}, {0,-1,0}, {700.f, -5.f, 2.f}, 50.f};
        auto& ped = tf.frame.characters.emplace().emplace_back();
        ped.stable_id = 101; ped.model_hash = 0x101;
        ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {700.f, float(i) * .01f, 0.f}};
        tf.frame.vehicles.emplace();
        tf.frame.props.emplace();
        frames.push_back(std::move(tf));
    }
    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(tracks::build_scene_track(frames, etrk, assets));
    std::string err;
    assert(format::save(root / "clips" / "Lost.vclip", format::Clip{20000, {etrk}, assets}, err));

    struct ObservingModules : controller::RecordingModules {
        using RecordingModules::RecordingModules;
        ui::Snapshot last;
        void snapshot(ui::Snapshot& s) override { RecordingModules::snapshot(s); last = s; }
    };
    // A clip that somebody holds while the list is made: a virus scanner, or its own saving.
    const auto held = root / "clips" / "Held.vclip";
    fs::copy_file(root / "clips" / "Lost.vclip", held);
    const auto hold = [&] { return CreateFileW(held.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };
    HANDLE holder = hold();
    assert(holder != INVALID_HANDLE_VALUE);

    g_host.resetState();
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", nullptr);
    auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
    auto* mods = owned.get();
    auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
    assert(ctrl->attach(g_host.api1));
    WarpScreen screen;
    const auto& s = mods->last;
    const auto until = [&](const char* what, auto done, int tries = 600) {
        for (int i = 0; i < tries; ++i) {
            screen.present_frame();
            if (done()) return;
            Sleep(5);
        }
        std::fprintf(stderr, "scene lost: %s did not happen. Status: %s\n", what, s.status.c_str());
        assert(false);
    };
    const auto lose = [&] { // what the host does when a mission begins
        for (auto& kv : g_host.puppets) kv.second.destroyed = true;
        g_host.activeLease = 0;
    };
    const auto camera_is_the_games = [&] {
        for (int i = 0; i < 20; ++i) { screen.present_frame(); Sleep(5); }
        const auto held = g_host.preViewAppliedCount;
        for (int i = 0; i < 10; ++i) { screen.present_frame(); Sleep(5); }
        return g_host.preViewAppliedCount == held;
    };

    until("both clips", [&] { return s.clips.size() == 2; });
    const auto in3d = [&] { return std::count_if(s.clips.begin(), s.clips.end(), [](const ui::Clip& c) { return c.hasSceneTrack; }); };
    assert(in3d() == 1);
    CloseHandle(holder);
    until("the scene of the clip that was held", [&] { return in3d() == 2; }, 2000);
    holder = hold();
    std::thread release([&] { Sleep(100); CloseHandle(holder); });
    format::Clip patient;
    assert(format::load(held, patient, err) && patient.duration_ms == 20000);
    release.join();
    fs::remove(held);
    until("the clip", [&] { return s.clips.size() == 1; }, 2000);
    ctrl->submit({Action::openClip, s.clips.front().id});
    until("opening the clip", [&] { return s.activeClip != 0 && s.clipHasSceneTrack; });
    // The replay buffer runs before, and stands still in the clip: the street around it is empty.
    uint64_t tick = 0;
    const auto play_on = [&](int pictures) {
        for (int i = 0; i < pictures; ++i) { screen.push_snapshot(++tick, float(tick)); screen.present_frame(); Sleep(4); }
        mods->scene_history().flush(2000);
        return mods->scene_history().stats().accepted;
    };
    const auto played = play_on(20);
    ctrl->submit({Action::flyCamera, s.activeClip});
    until("flying", [&] { return s.sceneReplayActive && s.sceneFreecamActive; });
    const auto entered = play_on(3);
    assert(played > 0 && play_on(20) == entered);
    ctrl->submit({Action::togglePlayback, s.activeClip, 0, 1.});
    until("the clip to play", [&] { return s.playing && s.playheadSeconds > .1; });
    lose();
    until("the end of the scene", [&] { return !s.sceneReplayActive; });
    until("the reason on the screen", [&] { return !s.toast.empty(); }, 5);
    assert(!s.sceneFreecamActive && camera_is_the_games() && !s.playing);

    // Play, and the window closed before the worker has said that it plays.
    ctrl->submit({Action::toggleEditor});
    for (int i = 0; i < 20; ++i) { screen.present_frame(); Sleep(5); }
    ctrl->submit({Action::togglePlayback, s.activeClip, 0, 1.});
    ctrl->submit({Action::closeEditor});
    assert(camera_is_the_games() && !s.playing);

    // Recording is of the game, not of a clip that is open: it ends the clip first.
    ctrl->submit({Action::flyCamera, s.activeClip});
    until("flying again", [&] { return s.sceneReplayActive && s.sceneFreecamActive; });
    ctrl->submit({Action::toggleRecording});
    until("recording the game", [&] { return s.recording && !s.sceneReplayActive; });
    assert(!g_host.activeLease && camera_is_the_games() && s.recording);
    ctrl->submit({Action::toggleRecording});
    until("the end of the recording", [&] { return !s.recording; });

    // The Director's scene, flown through with the window closed.
    ctrl->submit({Action::directorRehearse});
    until("the rehearsal", [&] { return s.director.rehearsing && g_host.activeLease; });
    ctrl->submit({Action::toggleFreecam});
    until("flying in the Director's scene", [&] { return s.director.freecamActive; });
    for (int i = 0; i < 200 && !s.toast.empty(); ++i) screen.present_frame();
    assert(s.toast.empty());
    lose();
    until("the end of the Director's scene", [&] { return !s.director.rehearsing; });
    until("its reason on the screen", [&] { return !s.toast.empty(); }, 5);
    assert(!s.director.freecamActive && camera_is_the_games());
}

// The host's step of a frozen world, for run_anything: late at times, refused at times.
struct { bool frozen{}, refuses{}, waits{}; int late{}, polls{}; } g_step;
extern "C" __declspec(dllexport) int32_t xiaohu_frozen_step_v1(float seconds) {
    if (!g_step.frozen || g_step.refuses) return -1;
    if (g_step.waits && ++g_step.polls > g_step.late) g_step.waits = false;
    if (seconds == 0 || g_step.waits) return !g_step.waits;
    g_step.waits = true;
    g_step.polls = 0;
    return 1;
}

// Anything in any order: what a player presses and what the game does to them. Whatever came
// before, closing the editor gives everything back: the scene, the clock, the camera, the keys.
__declspec(noinline) int run_anything(const fs::path& root, const fs::path& ffmpegPath, unsigned seed, int rounds) {
    namespace ui = replay_editor::ui;
    using ui::Action;
    std::string err;
    for (int n = 0; n < 3; ++n) {
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i <= 60; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100 + n;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            tf.frame.camera = replay_editor::camera::Pose{{1,0,0}, {0,0,1}, {0,-1,0}, {700.f + n, -5.f, 2.f}, 50.f};
            auto& people = tf.frame.characters.emplace();
            for (uint64_t who = 0; who < 3; ++who) {
                auto& ped = people.emplace_back();
                ped.stable_id = 101 + who + 10 * n; ped.model_hash = 0x101 + who;
                if (!who) ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
                ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {700.f + float(who), float(i) * .05f, 0.f}};
            }
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        const auto name = "Any" + std::to_string(n) + ".vclip";
        assert(format::save(root / "clips" / name, n == 2 ? format::Clip{1000, {}} : format::Clip{3000, {etrk}, assets}, err));
    }
    format::Project film{"Film", {{"Any0.vclip", 3000, 0, 500, {}}, {"Any1.vclip", 3000, 1000, 1600, {}}, {"Any2.vclip", 1000, 0, 300, {}}}};
    for (int i = 0; i < 2; ++i) assert(format::write_segment_scene_mode(film.clips[i], true, err));
    assert(format::save(root / "projects" / "Film.vproj", film, err));

    struct ObservingModules : controller::RecordingModules {
        using RecordingModules::RecordingModules;
        ui::Snapshot last;
        void snapshot(ui::Snapshot& s) override { RecordingModules::snapshot(s); last = s; }
    };
    g_host.resetState();
    static bool frozen, clockRefuses;
    frozen = clockRefuses = false;
    g_host.api1.set_clock = [](uint32_t on, float) -> int32_t { if (clockRefuses) return 0; frozen = g_step.frozen = on == 1; g_step.waits = false; return 1; };
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", nullptr);
    auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
    auto* mods = owned.get();
    const unsigned doings = fs::is_regular_file(ffmpegPath) ? 53 : 46; // films are written only with the real program
    mods->exportDefaults.ffmpeg = ffmpegPath;
    mods->exportDefaults.fpsNumerator = 10;
    mods->exportDefaults.fpsDenominator = 1;
    mods->exportDefaults.codec = exporting::Codec::Ffv1;
    auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
    assert(ctrl->attach(g_host.api1));
    WarpScreen screen;
    const auto& s = mods->last;
    uint64_t random = 0x9e3779b97f4a7c15ull * (seed + 1), tick = 0;
    const auto dice = [&](unsigned n) { random ^= random << 13; random ^= random >> 7; random ^= random << 17; return unsigned((random >> 11) % n); };
    std::vector<std::string> story;
    int films = 0, written = 0;
    const auto show = [&](int pictures) {
        for (int i = 0; i < pictures; ++i) {
            const bool was = s.exporting, had = s.exportedOnce;
            screen.push_snapshot(++tick, float(tick % 1000));
            screen.present_frame();
            films += !was && s.exporting;
            written += !had && s.exportedOnce;
        }
    };
    const auto key = [&](unsigned vk, bool down) {
        XiaohuInput ev{1, UINT(down ? WM_KEYDOWN : WM_KEYUP), 0, vk, 0, nullptr};
        return g_host.inputCb(&ev);
    };
    const auto focus = [&](bool on) { XiaohuInput ev{1, UINT(on ? WM_SETFOCUS : WM_KILLFOCUS), 0, 0, 0, nullptr}; g_host.inputCb(&ev); };
    const auto lose = [&] { for (auto& kv : g_host.puppets) kv.second.destroyed = true; g_host.activeLease = 0; };
    const auto send = [&](Action action, double value = 0, uint64_t clip = 0) {
        ui::Command c{action, clip ? clip : s.activeClip, 0, value};
        c.project = s.activeProject;
        c.segment = s.activeSegment;
        ctrl->submit(c);
    };
    static constexpr unsigned keys[] = {VK_F2, VK_F4, 'M', 'V', 'H', 'K', 'W', VK_LCONTROL, VK_LSHIFT, VK_LEFT, VK_RIGHT, 'Z', 'P', VK_F7, VK_LMENU};
    show(30);
    for (int round = 0; round < rounds; ++round) {
        story.clear();
        for (int step = 0, steps = 5 + int(dice(40)); step < steps; ++step) {
            const auto what = dice(doings);
            story.push_back(std::to_string(what));
            switch (what) {
            case 0: case 1: send(Action::toggleEditor); break;
            case 2: send(Action::closeEditor); break;
            case 3: send(Action::hideUi); break;
            case 4: case 5: send(Action::toggleFreecam); break;
            case 6: send(Action::toggleRecording); break;
            case 7: send(Action::saveBuffer); break;
            case 8: case 9: if (!s.clips.empty()) send(Action::openClip, 0, s.clips[dice(unsigned(s.clips.size()))].id); break;
            case 10: case 11: send(Action::enterSceneReplay); break;
            case 12: send(Action::exitSceneReplay); break;
            case 13: case 14: send(Action::flyCamera); break;
            case 15: send(Action::sceneSetKey); break;
            case 16: send(Action::sceneJump, double(dice(5)) - 2.); break;
            case 17: send(Action::scenePlayShot); break;
            case 18: case 19: send(Action::togglePlayback); break;
            case 20: send(Action::seek, dice(30) * .1); break;
            case 21: send(Action::stop); break;
            case 22: if (!s.projects.empty()) { ui::Command c{Action::openProject}; c.project = s.projects.front().id; ctrl->submit(c); } break;
            case 23: case 24: send(Action::playFilm); break;
            case 25: send(Action::stopFilm); break;
            case 26: if (!s.segments.empty()) { ui::Command c{Action::openSegment}; c.project = s.activeProject; c.segment = s.segments[dice(unsigned(s.segments.size()))].id; ctrl->submit(c); } break;
            case 27: { ui::Command c{Action::directorAddActor}; c.director.kind = XIAOHU_ACTOR_PED; c.director.modelHash = 0x500 + dice(4); ctrl->submit(c); break; }
            case 28: case 29: send(Action::directorRehearse); break;
            case 30: send(Action::directorAction); break;
            case 31: send(Action::directorCut); break;
            case 32: send(Action::directorTeardown); break;
            case 33: { ui::Command c{Action::directorSetTime}; c.director.flag = dice(2) != 0; c.director.timeHour = int(dice(24)); ctrl->submit(c); break; }
            case 34: send(Action::frozenAddMarker); send(Action::frozenTogglePreview); break;
            case 35: send(Action::directorNewScene); break;
            case 36: lose(); break; // a mission begins
            case 37: g_host.worldNotReady = dice(2) != 0; break;
            case 38: g_host.defaultDelayPolls = int(dice(12)); break;
            case 39: clockRefuses = dice(2) != 0; break;
            case 40: focus(false); show(1 + int(dice(3))); focus(true); break;
            case 41: lose(); g_host.epoch.store(0); show(1 + int(dice(4))); g_host.epoch.store(200 + tick); break;
            case 42: case 43: case 44: { const auto vk = keys[dice(unsigned(std::size(keys)))]; key(vk, true); show(1); if (dice(4)) key(vk, false); break; }
            case 46: case 47: send(Action::exportClip); break;
            case 48: send(Action::exportProject); break;
            case 49: show(1 + int(dice(40))); break;
            case 50: case 51: // a film of a frozen moment, with its keys, and the world creeping on or not
                if (!s.frozen.active) { send(Action::toggleFreecam); show(3); }
                g_step.late = int(dice(6)); g_step.refuses = !dice(5);
                send(Action::frozenAddMarker); show(2); key('W', true); show(3); key('W', false); send(Action::frozenAddMarker);
                send(Action::frozenSetDuration, .5);
                send(Action::frozenSetWorldSpeed, dice(4) * .1);
                send(Action::frozenExportDolly);
                break;
            case 52: show(1); send(Action::closeEditor); break;
            default: Sleep(dice(60)); break;
            }
            show(1 + int(dice(4)));
        }
        // The way out, as a player takes it. A take holds a Director's scene on purpose: it ends first.
        g_host.worldNotReady = clockRefuses = false;
        g_host.defaultDelayPolls = 0;
        for (const auto vk : keys) key(vk, false);
        focus(true);
        const auto free_again = [&] {
            return !g_host.activeLease && !frozen && !s.sceneReplayActive && !s.sceneFreecamActive && !s.director.rehearsing &&
                !s.director.freecamActive && !s.frozen.active && !s.playing && !s.recording && !s.film.playing && !s.exporting;
        };
        if (dice(2)) send(Action::stop); // half of the films are cancelled
        bool out = false;
        for (int tries = 0; tries < 6 && !out; ++tries) {
            if (s.recording) send(Action::toggleRecording);
            show(3);
            if (s.frozen.active) send(Action::toggleFreecam);
            show(3);
            send(Action::closeEditor);
            for (int i = 0; i < 40 && !out; ++i) { show(2); Sleep(3); out = free_again(); }
            for (int i = 0; i < 4000 && s.exporting; ++i) { show(2); Sleep(3); } // it is written to its end
            Sleep(30); // a film that waited for its clips begins only now
            show(3);
            out = free_again();
        }
        show(3);
        const auto held = g_host.preViewAppliedCount;
        show(5);
        const bool camera = g_host.preViewAppliedCount == held, keysFree = !key('X', true) && !key('X', false);
        if (!out || !camera || !keysFree || g_host.livePuppets()) {
            std::string all;
            for (const auto& part : story) all += part + " ";
            std::fprintf(stderr, "anything: seed %u round %d is not free again: lease=%llu frozen=%d scene=%d flying=%d director=%d/%d shot=%d playing=%d recording=%d film=%d camera=%d keys=%d puppets=%zu fault=%d clip=%llu status=%s\nsteps: %s\n",
                seed, round, static_cast<unsigned long long>(g_host.activeLease), frozen, s.sceneReplayActive, s.sceneFreecamActive, s.director.rehearsing,
                s.director.freecamActive, s.frozen.active, s.playing, s.recording, s.film.playing, camera, keysFree, g_host.livePuppets(),
                g_host.hasLog("stopped after an internal fault"), static_cast<unsigned long long>(s.activeClip), s.exporting, s.status.c_str(), all.c_str());
            return 1;
        }
    }
    assert(!g_host.hasLog("stopped after an internal fault"));
    std::printf("films begun %d, written %d; last status: %s\n", films, written, s.status.c_str());
    return 0;
}

// A player's first five minutes with nothing but keys and the buttons on the
// screen: open the clip, fly, two camera keys, look at the shot, export, close.
__declspec(noinline) void run_first_use(const fs::path& root, const fs::path& ffmpegPath) {
    namespace ui = replay_editor::ui;
    using ui::Action;
    std::vector<tracks::TimedFrame> frames;
    for (int i = 0; i <= 40; ++i) {
        tracks::TimedFrame tf{};
        tf.time_us = uint64_t(i) * 50000ULL;
        tf.frame.generation = 100;
        tf.frame.tick_id = uint64_t(i + 1);
        tf.frame.has_v2_scene = true;
        auto& ped = tf.frame.characters.emplace().emplace_back();
        ped.stable_id = 101; ped.model_hash = 0x101;
        ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
        tf.frame.vehicles.emplace();
        tf.frame.props.emplace();
        frames.push_back(std::move(tf));
    }
    format::Track etrk;
    std::vector<format::AssetEntry> assets;
    assert(tracks::build_scene_track(frames, etrk, assets));
    std::string err;
    const auto clipPath = root / "clips" / "First.vclip";
    assert(format::save(clipPath, format::Clip{2000, {etrk}, assets}, err));

    struct ObservingModules : controller::RecordingModules {
        using RecordingModules::RecordingModules;
        ui::Snapshot last;
        void snapshot(ui::Snapshot& s) override { RecordingModules::snapshot(s); last = s; }
    };
    g_host.resetState();
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", "");
    settings::Values quick;
    quick.exportPreset = 0; quick.fps = 10; quick.codec = static_cast<int>(exporting::Codec::Ffv1);
    const auto settingsPath = root / "ReplayEditor.settings";
    assert(settings::save(settingsPath, quick) == settings::Result::ok);
    auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
    auto* mods = owned.get();
    mods->exportDefaults.ffmpeg = ffmpegPath;
    auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
    ctrl->loadSettings(root / "ReplayEditor.dll");
    assert(ctrl->attach(g_host.api1));
    WarpScreen screen;
    const auto until = [&](const char* what, auto done, int tries = 600) {
        for (int i = 0; i < tries; ++i) {
            screen.present_frame();
            if (done()) return;
            Sleep(5);
        }
        std::fprintf(stderr, "first use: %s did not happen. Status: %s\n", what, mods->last.status.c_str());
        assert(false);
    };
    const auto key = [&](unsigned vk, bool down) {
        XiaohuInput ev{1, UINT(down ? WM_KEYDOWN : WM_KEYUP), 0, vk, 0, nullptr};
        return g_host.inputCb(&ev);
    };
    const auto tap = [&](unsigned vk) { key(vk, true); screen.present_frame(); key(vk, false); screen.present_frame(); };
    const auto& s = mods->last;

    until("the greeting and the clip", [&] { return !s.clips.empty() && !s.toast.empty(); });
    assert(s.guideVisible && s.toast.find("F4") != std::string::npos && s.toast.find("F2") != std::string::npos);
    // 2: the window is open and has the keyboard. 1: taken, and the pointer stays with the camera.
    const auto windowOpen = [&] { return key('X', true) == 2 && key('X', false) == 2; };
    tap(VK_F2);
    until("the editor for the first time", windowOpen, 6000); // its pipelines are made on a worker
    ctrl->submit({Action::openClip, s.clips.front().id});
    until("opening the clip", [&] { return s.activeClip != 0 && s.clipHasSceneTrack; });
    assert(ui::guideStep(s) == replay_editor::first_run::Step::enter);

    // One button: into the clip, camera free, window gone.
    ctrl->submit({Action::flyCamera, s.activeClip});
    until("flying", [&] { return s.sceneReplayActive && s.sceneFreecamActive && g_host.preViewAppliedCount; });
    assert(key('X', true) == 1 && key('X', false) == 1);
    for (int i = 0; i < 3; ++i) screen.present_frame();
    // Without a camera key the same button plays the clip around the player, and stops it.
    tap('V');
    until("the clip plays around them", [&] { return s.playing && s.sceneFreecamActive && !s.shotPreview && s.playheadSeconds > 0.; });
    tap('V');
    until("the clip stands", [&] { return !s.playing && s.sceneFreecamActive; });
    ctrl->submit({Action::seek, s.activeClip});
    until("back at the beginning", [&] { return s.playheadSeconds == 0.; });
    tap('M');
    until("the first key", [&] { return ui::cameraKeyCount(s) == 1; });
    assert(s.markers[0].seconds == 0. && s.markers[0].blend != ui::Blend::cut);
    assert(s.toast.find("0:00.0") != std::string::npos);
    assert(ui::guideStep(s) == replay_editor::first_run::Step::secondKey);
    tap(VK_RIGHT);
    until("one second on", [&] { return std::abs(s.playheadSeconds - 1.) < 1e-6; });
    key('D', true);
    for (int i = 0; i < 20; ++i) { screen.present_frame(); Sleep(10); }
    key('D', false);
    screen.present_frame();
    tap('M');
    until("the second key", [&] { return ui::cameraKeyCount(s) == 2; });
    const auto keys = s.markers;
    assert(std::abs(keys[1].seconds - 1.) < 1e-6 && keys[1].position[0] > keys[0].position[0] + .3f);
    // The same moment again changes the key and adds none.
    tap('M');
    for (int i = 0; i < 10; ++i) { screen.present_frame(); Sleep(5); }
    assert(ui::cameraKeyCount(s) == 2 && ui::guideStep(s) == replay_editor::first_run::Step::play);
    tap(VK_RIGHT); tap(VK_RIGHT); tap(VK_RIGHT);
    until("the end of the clip", [&] { return s.playheadSeconds == s.trimEndSeconds; });

    // Alt+Tab: the release of Alt goes to the other window. Coming back, the keys work.
    XiaohuInput focus{1, WM_KILLFOCUS, 0, 0, 0, nullptr};
    key(VK_LMENU, true); screen.present_frame();
    g_host.inputCb(&focus);
    focus.message = WM_SETFOCUS;
    g_host.inputCb(&focus);
    screen.present_frame();
    tap(VK_LEFT);
    until("a step back after Alt+Tab", [&] { return std::abs(s.playheadSeconds - 1.) < 1e-6; });

    // Fifteen quiet seconds (50 ms a picture here) and the keys are on the disk, with the clip's own date.
    const auto recorded = fs::last_write_time(clipPath);
    until("the quiet save", [&] { return !s.unsavedEdits; }, 1200);
    assert(fs::last_write_time(clipPath) == recorded);

    // Undo and redo while flying.
    assert(s.canUndo && !s.canRedo);
    key(VK_LCONTROL, true); tap('Z'); tap('Z'); key(VK_LCONTROL, false);
    until("undo", [&] { return ui::cameraKeyCount(s) == 1; });
    key(VK_LCONTROL, true); tap('Y'); tap('Y'); key(VK_LCONTROL, false);
    until("redo", [&] { return ui::cameraKeyCount(s) == 2; });

    // The shot: the camera follows its keys, then the player flies on.
    tap('V');
    until("the shot", [&] { return s.shotPreview && s.playing; });
    until("the way between the keys", [&] {
        const float x = g_host.lastPublishedView.position[0];
        return s.shotPreview && x > keys[0].position[0] + .05f && x < keys[1].position[0] - .05f;
    });
    until("the end of the shot", [&] { return !s.shotPreview && !s.playing; }, 1200);
    assert(s.sceneFreecamActive && s.shotPlayed && ui::guideStep(s) == replay_editor::first_run::Step::exportVideo);

    // The same with a pad: View alone goes to the editor, View + Y does it once, not twice.
    XiaohuPad pad{};
    const auto buttons = [&](uint32_t mask) {
        pad.buttons = mask;
        XiaohuInput ev{2, 0, 0, 0, 0, &pad};
        g_host.inputCb(&ev);
        screen.present_frame();
    };
    buttons(0); buttons(freecam::kPadDpadLeft); buttons(0);
    until("one second back", [&] { return s.playheadSeconds < s.trimEndSeconds && s.padInUse; });
    buttons(freecam::kPadBack); buttons(0);
    until("the editor by View", windowOpen);
    ctrl->submit({Action::flyCamera, s.activeClip});
    until("flying again", [&] { return !windowOpen(); });
    buttons(0); buttons(freecam::kPadBack); buttons(freecam::kPadBack | freecam::kPadY); buttons(freecam::kPadBack); buttons(0);
    until("the editor by View + Y", windowOpen);
    for (int i = 0; i < 10; ++i) { screen.present_frame(); assert(windowOpen()); }
    ctrl->submit({Action::flyCamera, s.activeClip});
    until("flying a third time", [&] { return !windowOpen(); });
    // Leaving Free Camera in 3D Replay returns the editor window instead of leaving the scene
    // open with no window and a closed save gate.
    ctrl->submit({Action::toggleFreecam});
    until("window back after leaving free camera", [&] {
        return windowOpen() && s.sceneReplayActive && !s.sceneFreecamActive;
    });
    ctrl->submit({Action::toggleFreecam});
    until("window hidden entering free camera from editor", [&] {
        return !windowOpen() && s.sceneReplayActive && s.sceneFreecamActive;
    });
    ctrl->submit({Action::toggleFreecam});
    until("window back after Ctrl+F2 toggle", [&] {
        return windowOpen() && s.sceneReplayActive && !s.sceneFreecamActive;
    });
    ctrl->submit({Action::toggleFreecam});
    until("flying again before F2 return", [&] {
        return !windowOpen() && s.sceneReplayActive && s.sceneFreecamActive;
    });

    // Back to the editor and out. The clip keeps its keys, nobody pressed Save.
    tap(VK_F2);
    until("the editor", [&] { return key('X', true) == 2 && key('X', false) == 2; });
    assert(s.sceneReplayActive);
    ctrl->submit({Action::closeEditor});
    until("leaving the clip", [&] { return !s.sceneReplayActive && !g_host.activeLease; });
    assert(!g_host.livePuppets() && !key('X', true) && !key('X', false));
    until("the clip's file", [&] {
        format::Clip saved;
        std::string ignored;
        if (!format::load(clipPath, saved, ignored)) return false;
        format::ProjectClip adapter;
        adapter.edits = saved.tracks;
        std::optional<format::MarkerPath> path;
        return format::read_marker_path(adapter, path, ignored) && path && path->markers.size() == 2;
    });

    // Export from the window. The camera keys count although nobody went back into 3D.
    const auto enters = g_host.enterCalls;
    tap(VK_F2);
    ctrl->submit({Action::exportClip, s.activeClip});
    until("the video", [&] { return s.exportedOnce || s.status.find("ailed") != std::string::npos; }, 4000);
    assert(s.exportedOnce && g_host.enterCalls == enters + 1);
    until("the settings", [&] {
        settings::Values kept;
        return settings::load(settingsPath, kept) == settings::Result::ok && kept.guideDone && kept.fps == 10;
    });
    assert(s.guideVisible); // the finished list stays until it is closed
    settings::Values greeted;
    assert(settings::load(settingsPath, greeted) == settings::Result::ok && greeted.greetings == 1);
    ctrl->submit({Action::closeEditor});
    until("the game", [&] { return !s.sceneReplayActive; });
    ctrl.reset();
}

__declspec(noinline) void run_live_settings_editing(const fs::path& root, const fs::path& langSrc) {
    // Verify live language switch + restart persistence + all new settings + undo/redo +
    // project rename + clip thumbnail + help toggle + marker3d shake presets.
    g_host.resetState();
    if (!langSrc.empty() && fs::exists(langSrc)) {
        fs::create_directories(root / "ReplayEditor" / "lang");
        for (const auto& entry : fs::directory_iterator(langSrc)) {
            if (entry.path().extension() == L".lang")
                fs::copy_file(entry.path(), root / "ReplayEditor" / "lang" / entry.path().filename(),
                              fs::copy_options::overwrite_existing);
        }
    }
    const fs::path fakeDll = root / "ReplayEditor.dll";

    // Session 1: change settings live, switch language to German, edit clip/project with undo/redo/rename/thumbnail/help.
    {
        const std::string script1 =
            "f2 record start; "
            "f10 record stop; "
            "f18 editor on; "
            "f20 clip open_latest; "
            "f22 clip thumbnail; "
            "f24 marker3d add 0.15 free pos=1,2,3 shake=80 shake_preset=gunshot shake_hz=14 shake_seed=99; "
            "f26 edit undo; "
            "f28 edit redo; "
            "f30 project new; "
            "f32 project append_latest; "
            "f34 project rename Sunset Showdown; "
            "f36 help on; "
            "f38 help off; "
            "f40 settings set language de; "
            "f41 settings set codec hevc_nvenc; "
            "f42 settings set quality 2; "
            "f43 settings set motion_blur 2; "
            "f44 settings set letterbox 3; "
            "f45 settings set film_grain 2; "
            "f46 settings set ui_scale 115; "
            "f47 settings set rec_indicator 1; "
            "f48 settings readback";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script1.c_str());

        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        ctrl->loadSettings(fakeDll);
        assert(ctrl->attach(g_host.api1));

        WarpScreen screen;
        for (int i = 0; i < 80; ++i) {
            screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f);
            screen.present_frame();
            if (g_host.hasLog("TEST settings_readback ok f=48 ")) break;
        }
        assert(g_host.hasLog("TEST clip_thumbnail ok f=22 "));
        assert(g_host.hasLog("TEST marker3d_add ok f=24 "));
        assert(g_host.hasLog("TEST edit_undo ok f=26 "));
        assert(g_host.hasLog("TEST edit_redo ok f=28 "));
        assert(g_host.hasLog("TEST project_rename ok f=34 "));
        assert(g_host.hasLog("TEST help ok f=36 "));
        assert(g_host.hasLog("TEST help ok f=38 "));
        const auto rb1 = g_host.findLog("TEST settings_readback ok f=48 ");
        assert(!rb1.empty());
        assert(rb1.find("language=de") != std::string::npos);
        assert(rb1.find("codec=HevcNvenc") != std::string::npos);
        assert(rb1.find("quality=2") != std::string::npos);
        assert(rb1.find("motion_blur=2") != std::string::npos);
        assert(rb1.find("letterbox=3") != std::string::npos);
        assert(rb1.find("film_grain=2") != std::string::npos);
        assert(rb1.find("ui_scale=115") != std::string::npos);
        assert(rb1.find("matches_draft=1") != std::string::npos);
        if (!langSrc.empty()) {
            assert(rb1.find("ui_label=Recorded Clips") == std::string::npos);
            assert(rb1.find("ui_label=Aufgenommene") != std::string::npos);
        }
    }

    // Session 2 (simulated restart): fresh Controller loads persisted settings & German catalog!
    g_host.resetState();
    {
        auto owned = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
        ctrl->loadSettings(fakeDll);

        settings::Values persisted{};
        assert(settings::load(root / "ReplayEditor.settings", persisted) == settings::Result::ok);
        assert(persisted.language == "de");
        assert(persisted.codec == 1); // HevcNvenc
        assert(persisted.quality == 2);
        assert(persisted.motionBlur == 2);
        assert(persisted.letterbox == 3);
        assert(persisted.filmGrain == 2);
        assert(persisted.uiScalePercent == 115);
        assert(persisted.recIndicator == 1);
        assert(mods->exportDefaults.codec == exporting::Codec::HevcNvenc);
        assert(mods->exportDefaults.quality == exporting::Quality::high);
        assert(mods->exportDefaults.motionBlur == exporting::MotionBlur::cinema180);
        assert(mods->exportDefaults.letterbox == exporting::Letterbox::flat185);
        assert(mods->exportDefaults.filmGrain == exporting::FilmGrain::medium);
        if (!langSrc.empty()) {
            const std::string lbl = i18n::Tr("home.recorded_clips", "Recorded Clips");
            assert(lbl.find("Aufgenommene") != std::string::npos);
        }
        i18n::SetActive(nullptr);
    }
}

__declspec(noinline) void run_ultrawide_export_regression(const fs::path& root, const fs::path& ffmpegPath,
                                                          const fs::path& ffprobePath) {
    // Offline reproduction of Wave 4 in-game run (fable-re-1215-wave4-4ea418):
    // - Ultrawide 3440x1440 BGRA swapchain with centered 16:9 scene picture + pillarboxes
    // - Realistic Wave 4 host caps (0xbff) with enforceRealHostRules=true (ACTOR_PROP refused, 128 cap)
    // - Budgets scene_max_peds=12, scene_max_vehicles=12, scene_max_props=8 with 15 peds, 15 vehicles, 10 props
    //   -> asserts puppets_ready=25, puppets_failed=0, 0 ACTOR_PROP puppet_create calls
    // - Exports EACH Wave 4 option alone AND ALL COMBINED (h264_nvenc, 1080p60, blur=180, letterbox=2.39,
    //   grain=light, chapters=1, teal_orange + vignette=0.30, styled title card, wipe_left 200 700)
    // - Decodes every exported video and the 0.60 s 3D still PNG, asserting non-black scene-like pixels!
    g_host.resetState();
    g_host.enforceRealHostRules = true;
    g_host.defaultDelayPolls = 1;
    g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                     XIAOHU_SCENE_POSE_CAPTURE |
                                     XIAOHU_SCENE_PUPPET_PLAYBACK |
                                     XIAOHU_SCENE_POSE_OVERRIDE |
                                     XIAOHU_SCENE_WORLD_THEATRE |
                                     XIAOHU_SCENE_APPEARANCE |
                                     XIAOHU_SCENE_THEATRE_ISOLATION |
                                     XIAOHU_SCENE_VEHICLE_PAINT_EXT |
                                     XIAOHU_SCENE_CROWDS_AND_PROPS |
                                     XIAOHU_SCENE_DIRECTOR_QUERIES |
                                     XIAOHU_SCENE_CALENDAR_RESTORE;

    auto runCapture = [](const std::wstring& cmdLine) -> std::string {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE r = nullptr, w = nullptr;
        assert(CreatePipe(&r, &w, &sa, 0));
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{}; si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = w; si.hStdError = w;
        PROCESS_INFORMATION pi{};
        std::wstring mutableCmd = cmdLine;
        assert(CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                              CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
        CloseHandle(w);
        std::string out;
        char buf[512];
        DWORD n = 0;
        while (ReadFile(r, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
        CloseHandle(r);
        WaitForSingleObject(pi.hProcess, 30000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        assert(code == 0);
        return out;
    };
    auto extractField = [](const std::string& logLine, const std::string& key) -> std::string {
        const auto pos = logLine.find(key);
        assert(pos != std::string::npos);
        const size_t start = pos + key.size();
        size_t end = logLine.find(' ', start);
        if (end == std::string::npos) end = logLine.size();
        return logLine.substr(start, end - start);
    };
    struct RegionStats {
        double meanLuma{};
        double maxLuma{};
        double minLuma{255.0};
        double stdDev{};
    };
    auto measureRegion = [](const std::vector<uint8_t>& rgb, unsigned w, unsigned h,
                            unsigned x0, unsigned y0, unsigned x1, unsigned y1) -> RegionStats {
        RegionStats st{};
        double sum = 0.0, sum2 = 0.0;
        size_t n = 0;
        for (unsigned y = y0; y < y1 && y < h; y += 2) {
            for (unsigned x = x0; x < x1 && x < w; x += 2) {
                const size_t i = (size_t(y) * w + x) * 3;
                const double lum = 0.2126 * rgb[i] + 0.7152 * rgb[i + 1] + 0.0722 * rgb[i + 2];
                sum += lum;
                sum2 += lum * lum;
                if (lum > st.maxLuma) st.maxLuma = lum;
                if (lum < st.minLuma) st.minLuma = lum;
                ++n;
            }
        }
        assert(n > 0);
        st.meanLuma = sum / double(n);
        const double var = std::max(0.0, sum2 / double(n) - st.meanLuma * st.meanLuma);
        st.stdDev = std::sqrt(var);
        return st;
    };
    auto decodeFrame = [&](const fs::path& media, unsigned expectedW, unsigned expectedH,
                           double seekSec, const std::wstring& tag) -> std::vector<uint8_t> {
        const fs::path raw = root / (tag + L".rgb");
        std::wstring cmd = L"\"" + ffmpegPath.wstring() + L"\" -v error -y ";
        if (seekSec > 0.0) {
            cmd += L"-ss " + std::to_wstring(seekSec) + L" ";
        }
        cmd += L"-i \"" + media.wstring() + L"\" -vframes 1 -f rawvideo -pix_fmt rgb24 \"" + raw.wstring() + L"\"";
        runCapture(cmd);
        std::ifstream in(raw, std::ios::binary);
        std::vector<uint8_t> rgb((std::istreambuf_iterator<char>(in)), {});
        in.close();
        assert(rgb.size() == size_t(expectedW) * expectedH * 3);
        fs::remove(raw);
        return rgb;
    };
    auto assertSceneFrame = [&](const std::vector<uint8_t>& rgb, unsigned w, unsigned h,
                                bool expect16x9Bars, bool cardDimmed, bool ultrawidePillar) {
        const unsigned x0 = ultrawidePillar ? (w - h * 16 / 9) / 2 + 40 : 40;
        const unsigned x1 = w - x0;
        const unsigned yTop = expect16x9Bars ? 160 : 40;
        const unsigned yBot = expect16x9Bars ? (h - 160) : (h - 40);
        const auto active = measureRegion(rgb, w, h, x0, yTop, x1, yBot);
        const auto sky = measureRegion(rgb, w, h, x0 + 60, yTop + 20, x1 - 60, h / 2 - 20);
        const auto road = measureRegion(rgb, w, h, x0 + 60, h / 2 + 20, x1 - 60, yBot - 20);
        const double minMean = cardDimmed ? 16.0 : 50.0;
        const double minMax = cardDimmed ? 55.0 : 160.0;
        const double minStd = cardDimmed ? 8.0 : 20.0;
        if (!(active.meanLuma > minMean && active.maxLuma > minMax && active.stdDev > minStd &&
              sky.meanLuma > road.meanLuma + (cardDimmed ? 8.0 : 20.0))) {
            std::cerr << "FAIL scene stats w=" << w << " h=" << h
                      << " active(mean=" << active.meanLuma << " max=" << active.maxLuma << " std=" << active.stdDev
                      << ") sky=" << sky.meanLuma << " road=" << road.meanLuma << std::endl;
        }
        assert(active.meanLuma > minMean);
        assert(active.maxLuma > minMax);
        assert(active.stdDev > minStd);
        assert(sky.meanLuma > road.meanLuma + (cardDimmed ? 8.0 : 20.0));
        if (expect16x9Bars) {
            const auto topBar = measureRegion(rgb, w, h, 40, 8, w - 40, 128);
            const auto botBar = measureRegion(rgb, w, h, 40, h - 128, w - 40, h - 8);
            if (!(topBar.meanLuma < 8.0 && topBar.maxLuma < 20.0 &&
                  botBar.meanLuma < 8.0 && botBar.maxLuma < 20.0)) {
                std::cerr << "FAIL bar stats top(mean=" << topBar.meanLuma << " max=" << topBar.maxLuma
                          << ") bot(mean=" << botBar.meanLuma << " max=" << botBar.maxLuma << ")" << std::endl;
            }
            assert(topBar.meanLuma < 8.0 && topBar.maxLuma < 20.0);
            assert(botBar.meanLuma < 8.0 && botBar.maxLuma < 20.0);
        }
    };

    const std::string script =
        "f2 record start; "
        "f20 record stop; "
        "f24 editor on; "
        "f26 settings set scene_max_peds 12; "
        "f27 settings set scene_max_vehicles 12; "
        "f28 settings set scene_max_props 8; "
        "f30 clip open_latest; "
        "f32 marker3d add 0.50 orbit player yaw=35 dist=4.5 blend=ease shake=35 shake_preset=handheld shake_hz=6 shake_seed=42; "
        "f34 scene enter; "
        "f38 scene seek 0.60; "
        // (1) preset=1080p60 alone
        "f40 export options codec=h264_nvenc quality=high preset=1080p60 blur=off letterbox=off grain=off chapters=0; "
        "f41 filter set original vignette=0; "
        "f42 scene export; "
        "f43 export wait; "
        // (2) blur=180 alone (3440x1440 original)
        "f45 export options codec=h264_nvenc quality=high preset=original blur=180 letterbox=off grain=off chapters=0; "
        "f46 scene export; "
        "f47 export wait; "
        // (3) letterbox=2.39 alone at 3440x1440 original (previously 100% black from drawbox h=0!)
        "f49 export options codec=h264_nvenc quality=high preset=original blur=off letterbox=2.39 grain=off chapters=0; "
        "f50 scene export; "
        "f51 export wait; "
        // (4) grain=light alone
        "f53 export options codec=h264_nvenc quality=high preset=original blur=off letterbox=off grain=light chapters=0; "
        "f54 scene export; "
        "f55 export wait; "
        // (5) teal_orange + vignette=0.30 alone
        "f57 export options codec=h264_nvenc quality=high preset=original blur=off letterbox=off grain=off chapters=0; "
        "f58 filter set teal_orange vignette=0.30; "
        "f59 scene export; "
        "f60 export wait; "
        // (6) styled title + wipe_left 200 700 alone
        "f62 filter set original vignette=0; "
        "f63 cue title 0 850 x=0.5 y=0.82 size=0.07 align=center shadow=1 card=000000B0 WAVE 4 PARITY; "
        "f64 cue transition wipe_left 200 700; "
        "f65 scene export; "
        "f66 export wait; "
        // (7) ALL Wave 4 options combined + 3D still at playhead 0.60 s
        "f68 filter set teal_orange vignette=0.30; "
        "f69 export options codec=h264_nvenc quality=high preset=1080p60 blur=180 letterbox=2.39 grain=light chapters=1; "
        "f70 scene seek 0.60; "
        "f72 scene still; "
        "f75 scene export; "
        "f76 export wait; "
        "f79 scene exit";
    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

    auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
    mods->exportDefaults.ffmpeg = ffmpegPath;
    mods->exportDefaults.fpsNumerator = 10;
    mods->exportDefaults.fpsDenominator = 1;
    {
        auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        ctrl->loadSettings(root / "ReplayEditor.dll");
        assert(ctrl->attach(g_host.api1));

        WarpScreen screen(3440, 1440, DXGI_FORMAT_B8G8R8A8_UNORM, true);
        // Every film waits for its encoder to be asked, so count time and not pictures. Two of the
        // seven films draw every picture eight times at 3440x1440 on the processor.
        const auto limit = GetTickCount64() + 900000;
        for (int i = 0; GetTickCount64() < limit; ++i) {
            if (g_host.sceneCaptureCb && i < 24) {
                std::vector<XiaohuEntitySample> ents;
                // 1 player + 15 peds + 15 vehicles + 10 props (matches dense Wave 4 parking scene)
                XiaohuEntitySample player{};
                player.stable_id = 10001; player.model_hash = 0x10001; player.kind = XIAOHU_ACTOR_PED;
                player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER; player.seat_or_slot = -3;
                player.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {float(i) * 0.2f, 0.0f, 1.0f}};
                ents.push_back(player);
                for (int k = 0; k < 15; ++k) {
                    XiaohuEntitySample ped{};
                    ped.stable_id = 10100 + k; ped.model_hash = 0x11000 + k; ped.kind = XIAOHU_ACTOR_PED;
                    ped.seat_or_slot = -3;
                    ped.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {3.0f + float(k), 2.0f, 1.0f}};
                    ents.push_back(ped);
                }
                for (int k = 0; k < 15; ++k) {
                    XiaohuEntitySample veh{};
                    veh.stable_id = 20100 + k; veh.model_hash = 0x21000 + k; veh.kind = XIAOHU_ACTOR_VEHICLE;
                    veh.seat_or_slot = -3;
                    veh.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {3.5f + float(k), -3.0f, 1.0f}};
                    ents.push_back(veh);
                }
                for (int k = 0; k < 10; ++k) {
                    XiaohuEntitySample pr{};
                    pr.stable_id = 30100 + k; pr.model_hash = 0x31000 + k; pr.kind = XIAOHU_ACTOR_PROP;
                    pr.seat_or_slot = -3;
                    pr.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {1.5f + float(k) * 0.5f, 1.0f, 1.0f}};
                    ents.push_back(pr);
                }
                XiaohuSceneSnapshot snap{};
                snap.size = sizeof(XiaohuSceneSnapshot);
                snap.flags = XIAOHU_SNAPSHOT_HAS_CALENDAR | XIAOHU_SNAPSHOT_HAS_WEATHER;
                snap.session_epoch = g_host.epoch.load();
                snap.tick_id = uint64_t(i + 1);
                snap.timestamp_ns = (screen.frameIndex + 1) * screen.stepNs;
                snap.entity_count = static_cast<uint32_t>(ents.size());
                snap.entities = ents.data();
                snap.prop_count = 10;
                snap.parked_vehicle_count = 15;
                g_host.sceneCaptureCb(&snap);
            }
            screen.present_frame();
            if (g_host.hasLog("TEST scene_exit ok") || g_host.hasLog("TEST export_wait fail") || safety::disabled.load()) break;
        }

        if (!g_host.hasLog("TEST scene_exit ok")) {
            if (safety::disabled.load()) std::cerr << "The editor stopped itself: " << safety::cause << std::endl;
            std::lock_guard lock(g_host.logMutex);
            // What the script did, and what came last.
            const size_t startIdx = g_host.logs.size() > 12 ? g_host.logs.size() - 12 : 0;
            for (size_t li = 0; li < g_host.logs.size(); ++li)
                if (li >= startIdx || g_host.logs[li].rfind("TEST ", 0) == 0) std::cerr << "[log] " << g_host.logs[li] << "\n";
        }
        assert(!safety::disabled.load());
        assert(!g_host.hasLog("TEST export_wait fail"));
        assert(g_host.hasLog("TEST cue_title ok"));
        assert(g_host.hasLog("TEST cue_transition ok"));
        assert(g_host.hasLog("TEST scene_exit ok"));

        // Verify Issue 3: 0 failed puppets, 25 ready (1 player + 12 peds + 12 vehicles), 0 ACTOR_PROP creates!
        const auto seekLog = g_host.findLog("TEST scene_seek ok f=38 ");
        assert(seekLog.find("puppets_total=25 puppets_ready=25 puppets_pending=0 puppets_failed=0") != std::string::npos);
        assert(g_host.propCreateAttempts == 0);

        // Verify Issue 1: Every single option alone AND all combined decode to non-black scene-like frames!
        auto checkExport = [&](const char* waitTag, unsigned expW, unsigned expH,
                               double sampleSec, bool bars, bool dimmed, bool uwPillar, const wchar_t* tag) {
            const auto line = g_host.findLog(waitTag);
            assert(!line.empty());
            const fs::path outPath = fs::u8path(extractField(line, "output="));
            const auto fsz = fs::exists(outPath) ? fs::file_size(outPath) : 0;
            assert(outPath.extension() == L".mp4" && fsz > 5000);
            if (fs::exists(ffprobePath)) {
                const std::string info = runCapture(L"\"" + ffprobePath.wstring() +
                    L"\" -v error -select_streams v:0 -show_entries stream=codec_name,width,height -of default=nw=1 \"" +
                    outPath.wstring() + L"\"");
                assert(info.find("codec_name=h264") != std::string::npos);
                assert(info.find("width=" + std::to_string(expW)) != std::string::npos);
                assert(info.find("height=" + std::to_string(expH)) != std::string::npos);
            }
            const auto rgb = decodeFrame(outPath, expW, expH, sampleSec, tag);
            assertSceneFrame(rgb, expW, expH, bars, dimmed, uwPillar);
            return outPath;
        };

        checkExport("TEST export_wait ok f=43 ", 1920, 1080, 0.40, false, false, false, L"opt1_1080p60");
        checkExport("TEST export_wait ok f=47 ", 2560, 1440, 0.40, false, false, false, L"opt2_blur180");
        checkExport("TEST export_wait ok f=51 ", 2560, 1440, 0.40, false, false, false, L"opt3_letterbox239_uw");
        checkExport("TEST export_wait ok f=55 ", 2560, 1440, 0.40, false, false, false, L"opt4_grain_light");
        checkExport("TEST export_wait ok f=60 ", 2560, 1440, 0.40, false, false, false, L"opt5_teal_orange_vig");
        checkExport("TEST export_wait ok f=66 ", 2560, 1440, 0.72, false, true,  false, L"opt6_title_wipe");
        const fs::path combinedPath =
            checkExport("TEST export_wait ok f=76 ", 1920, 1080, 0.72, true,  true,  false, L"opt7_all_combined_late");
        // Also check mid-wipe frame (t=0.50 s, p=0.60 of wipe_left 200..700) on ALL COMBINED:
        // right side (>45%) must be revealed scene picture, left strip (<35%) must be matted dark!
        {
            const auto midRgb = decodeFrame(combinedPath, 1920, 1080, 0.50, L"opt7_all_combined_mid");
            const auto rightSky = measureRegion(midRgb, 1920, 1080, 960, 180, 1840, 500);
            const auto rightRoad = measureRegion(midRgb, 1920, 1080, 960, 580, 1840, 900);
            const auto leftMatte = measureRegion(midRgb, 1920, 1080, 40, 180, 680, 900);
            assert(rightSky.meanLuma > rightRoad.meanLuma + 8.0);
            assert(rightSky.maxLuma > 55.0);
            assert(leftMatte.stdDev < 10.0 && leftMatte.meanLuma < 25.0);
        }

        // Verify Issue 2: 3D still at playhead 0.60 s (p=0.80 of wipe_left 200..700):
        // right 80% of 3440x1440 must show revealed scene picture (NOT flat dark navy!),
        // and narrow left strip (x in [460, 660], < 20% of width) is matted!
        const auto stillLog = g_host.findLog("TEST scene_still ok f=72 ");
        assert(!stillLog.empty());
        const fs::path stillPath = fs::u8path(extractField(stillLog, "path="));
        assert(fs::is_regular_file(stillPath) && fs::file_size(stillPath) > 5000);
        {
            // The black sides of the window are cut off, films and stills alike.
            const auto stillRgb = decodeFrame(stillPath, 2560, 1440, 0.0, L"still_3d_600ms");
            const auto revealedSky = measureRegion(stillRgb, 2560, 1440, 600, 100, 2460, 680);
            const auto revealedRoad = measureRegion(stillRgb, 2560, 1440, 600, 760, 2460, 1340);
            const auto leftMatte = measureRegion(stillRgb, 2560, 1440, 20, 100, 480, 1340);
            assert(revealedSky.meanLuma > revealedRoad.meanLuma + 8.0);
            assert(revealedSky.maxLuma > 55.0);
            assert(leftMatte.stdDev < 10.0 && leftMatte.meanLuma < 25.0);
        }
    }
}

} // namespace

extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() {
    return g_host.epoch.load();
}

extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t version) {
    if (version == 1) return &g_host.api1;
    if (version == 2) return &g_host.api2.prefix;
    if (version == 3) {
        if (g_host.lateAttachMode && !g_host.titleCameraReady.load(std::memory_order_acquire))
            return &g_host.api3NoTitle.prefix.prefix;
        return &g_host.api3.prefix.prefix;
    }
    if (version == 4) {
        if (g_host.disableScenePlayback)
            return &g_host.api4None.prefix.prefix.prefix;
        if (g_host.lateAttachMode) {
            constexpr uint32_t full = XIAOHU_SCENE_ENTITY_CAPTURE |
                                      XIAOHU_SCENE_PUPPET_PLAYBACK |
                                      XIAOHU_SCENE_WORLD_THEATRE;
            const bool title = g_host.titleCameraReady.load(std::memory_order_acquire);
            const uint32_t caps = g_host.sceneCaps.load(std::memory_order_acquire);
            if (!title || (caps & full) != full)
                return &g_host.api4None.prefix.prefix.prefix;
        }
        return &g_host.api4.prefix.prefix.prefix;
    }
    return nullptr;
}

int main(int argc, char** argv) {
    assert(argc >= 2);
    const fs::path ffmpegPath = fs::u8path(argv[1]);
    const std::string mode = argc >= 3 ? argv[2] : "roundtrip";
    init_host_apis();

    // 0. Parser validation for scene, marker3d, actor, and segment mode verbs
    for (auto bad : {"f1 scene", "f1 scene bogus", "f1 scene seek", "f1 scene seek -1", "f1 scene seek nan",
                     "f1 actor", "f1 actor bogus", "f1 actor pick", "f1 actor pick -1",
                     "f1 marker3d", "f1 marker3d add", "f1 marker3d add -1 free", "f1 marker3d add 1 bogus",
                     "f1 marker3d add 1 free speed=999", "f1 marker3d add 1 free blend=bogus",
                     "f1 film", "f1 film bogus", "f1 film seek", "f1 film seek -1", "f1 film join 0 1", "f1 film music",
                     "f1 first", "f1 first bogus", "f1 first jump", "f1 first jump nan", "f1 first fly now",
                     "f1 shot add bogus 0 1", "f1 shot add orbit 1 1", "f1 shot add orbit 0", "f1 shot orbit 0 1",
                     "f1 segment mode 0 bogus"})
        assert(!controller::parse_camera_script(bad));
    assert(controller::parse_camera_script(
        "f1 shot add orbit 0 4; f2 shot add whip_pan 0.5 3 picked; f3 marker3d add 1 free blend=film"));
    assert(controller::parse_camera_script(
        "f1 scene enter; f2 actor list; f3 actor pick 0; "
        "f4 marker3d add 0.5 orbit player blend=ease speed=50 dof=40 focus=auto shake=20 shake_preset=gunshot shake_hz=14 shake_seed=99; "
        "f5 scene seek 2.5; f6 scene play; f7 scene pause; f8 scene still; f9 scene export; f10 scene exit; "
        "f11 segment mode 0 3d; "
        "f12 export options codec=hevc_nvenc quality=high preset=original blur=180 letterbox=2.39 grain=light chapters=1; "
        "f13 filter set noir vignette=0.45 sat=0.8 contrast=1.1 brightness=0.05; "
        "f14 cue title 100 800 x=0.5 y=0.5 size=0.08 align=center shadow=1 Styled Title; "
        "f15 cue transition wipe_left 200 600; "
        "f16 film play; f16 film seek 1.5; f16 film length 0 2.5; f16 film join 1 1 0.8; f16 film place 0 1; f16 film music C:\\Music\\a b.mp3; f16 film wait; "
        "f16 help on; f16 first fly; f16 first jump -1.5; f16 first state; f17 help off; f18 edit undo; f19 edit redo; f20 project rename My Film; f21 clip thumbnail"));

    const fs::path root = fs::current_path() / ("v4-ctrl-" + mode + "-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root / "clips");
    fs::create_directories(root / "projects");

    if (mode == "roundtrip") {
        // 1. End-to-end capture -> save -> reopen -> scene enter -> seek -> freecam/move -> play -> pause -> export -> exit
        g_host.resetState();
        const std::string script =
            "f2 record start; "
            "f12 record stop; "
            "f14 record save; "
            "f16 editor on; "
            "f18 clip open_latest; "
            "f20 scene enter; "
            "f22 scene seek 0.25; "
            "f24 freecam on; "
            "f25 move 3 -1 1 20; "
            "f26 look -15 8; "
            "f28 freecam off; "
            "f29 scene play; "
            "f31 scene pause; "
            "f33 scene export; "
            "f35 export wait; "
            "f37 scene exit";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10; // 10 fps so ~0.5 s clip exports 5-6 frames quickly & deterministically
        mods->exportDefaults.fpsDenominator = 1;
        mods->exportDefaults.codec = exporting::Codec::Ffv1;

        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            assert(g_host.sceneCaptureCb != nullptr);
            assert(g_host.captureMaxHz == 30 && g_host.captureMaxPose == 9);

            WarpScreen screen;
            const auto limit = GetTickCount64() + 30000;
            for (int i = 0; i < 80 || GetTickCount64() < limit; ++i) { // the video is not ready sooner on a busy PC
                screen.push_snapshot(uint64_t(i + 1), float(i) * 0.5f);
                screen.present_frame();
                if (g_host.hasLog("TEST scene_exit ")) break;
                if (i >= 80) Sleep(5);
            }

            assert(g_host.hasLog("TEST record_start ok"));
            assert(g_host.hasLog("TEST record_stop ok"));
            assert(g_host.hasLog("TEST record_save ok"));
            assert(g_host.hasLog("TEST clip_open_latest ok"));
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(g_host.hasLog("TEST scene_seek ok"));
            assert(g_host.hasLog("TEST freecam_on ok"));
            assert(g_host.hasLog("TEST move ok"));
            assert(g_host.hasLog("TEST look ok"));
            assert(g_host.hasLog("TEST freecam_off ok"));
            assert(g_host.hasLog("TEST scene_play ok"));
            assert(g_host.hasLog("TEST scene_pause ok"));
            assert(g_host.hasLog("TEST scene_export ok"));
            assert(g_host.hasLog("TEST export_done ok"));
            assert(g_host.hasLog("TEST scene_exit ok"));

            // Verify gallery coverage & thumbnail on VCLP v2 clip open
            const auto openLine = g_host.findLog("TEST clip_open_latest ok");
            assert(openLine.find("has_thumb=1") != std::string::npos);
            assert(openLine.find("has_picture=1") != std::string::npos);
            assert(openLine.find("picture_pct=100.0") != std::string::npos);

            // Verify logging fields on scene_enter & scene_exit
            const auto enterLine = g_host.findLog("TEST scene_enter ok");
            assert(enterLine.find("lease=") != std::string::npos);
            assert(enterLine.find("puppets_total=2") != std::string::npos);
            assert(enterLine.find("puppets_ready=2") != std::string::npos);
            assert(enterLine.find("statuses=") != std::string::npos);

            const auto exitLine = g_host.findLog("TEST scene_exit ok");
            assert(exitLine.find("cleaned=1") != std::string::npos);
            assert(exitLine.find("puppets_total=0") != std::string::npos);

            // Verify freecam inside 3D Replay moved view WITHOUT pausing host clock!
            assert(g_host.viewModified);
            assert(g_host.clockCalls == 0);

            // Verify exact export frame count (frames == total > 0) and non-empty MKV
            const auto exportLine = g_host.findLog("TEST export_done ok");
            assert(exportLine.find("exists=1") != std::string::npos);
            const auto fPos = exportLine.find("frames=");
            const auto tPos = exportLine.find("total=");
            assert(fPos != std::string::npos && tPos != std::string::npos);
            const uint64_t exportedFrames = std::stoull(exportLine.substr(fPos + 7));
            const uint64_t totalFrames = std::stoull(exportLine.substr(tPos + 6));
            assert(totalFrames >= 4 && exportedFrames == totalFrames);

            // Verify saved .vclip files on disk are VCLP v2 with asset manifest, ETRK v2,
            // readable picture coverage, and valid .bmp thumbnails.
            size_t v2Count = 0;
            for (const auto& entry : fs::directory_iterator(root / "clips")) {
                if (entry.path().extension() != L".vclip") continue;
                format::Clip loaded;
                std::string err;
                assert(format::load(entry.path(), loaded, err));
                assert(loaded.assets.size() == 2);
                assert(tracks::SceneTrack::has_scene_track(loaded));
                bool hasPic = false;
                float picPct = -1.f;
                assert(picture::inspect_file_coverage(entry.path(), hasPic, picPct));
                assert(hasPic && picPct > 99.0f);
                std::vector<uint8_t> thumbRgba;
                assert(gallery::read_thumbnail(entry.path(), thumbRgba, err));
                assert(thumbRgba.size() == size_t(gallery::thumb_width) * gallery::thumb_height * 4);
                ++v2Count;
            }
            assert(v2Count >= 2); // manual recording + rolling buffer save!

            // Verify teardown after scene exit
            assert(g_host.activeLease == 0);
            assert(g_host.livePuppets() == 0);
        }
        // Verify Controller destructor unregistered on_scene_capture cleanly
        assert(g_host.unregisterSceneCalls == 1);
    } else if (mode == "unload") {
        // 2. Teardown on unload (destroy Controller while 3D Replay lease is still active)
        // Prepare one valid VCLP v2 clip on disk first.
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 10; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            auto& ped = tf.frame.characters.emplace().emplace_back();
            ped.stable_id = 101; ped.model_hash = 0x101;
            ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
            auto& veh = tf.frame.vehicles.emplace().emplace_back();
            veh.stable_id = 202; veh.model_hash = 0x202;
            veh.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i) + 4.f, 0.f, 0.f}};
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{500, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "Scene-unload.vclip", clip, err));

        g_host.resetState();
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 editor on; f4 clip open_latest; f6 scene enter");
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            WarpScreen screen;
            for (int i = 0; i < 10; ++i) screen.present_frame();
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(g_host.activeLease != 0);
            assert(g_host.livePuppets() == 2);
            // Controller goes out of scope WITHOUT scene exit!
        }
        assert(g_host.activeLease == 0);
        assert(g_host.livePuppets() == 0);
        assert(g_host.exitCalls == 1);
        assert(g_host.unregisterSceneCalls == 1);
    } else if (mode == "fault") {
        // A fault inside the editor must give the game back: theatre closed, player
        // visible, save gate open. Before, the latch left all of it as it was.
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 10; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100;
            tf.frame.has_v2_scene = true;
            auto& ped = tf.frame.characters.emplace().emplace_back();
            ped.stable_id = 101; ped.model_hash = 0x101;
            ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        std::string err;
        assert(format::save(root / "clips" / "Scene-fault.vclip", format::Clip{500, {etrk}, assets}, err));
        g_host.resetState();
        static int fault = 0;
        static decltype(g_host.api4.scene_apply_frame) apply;
        apply = g_host.api4.scene_apply_frame;
        g_host.api4.scene_apply_frame = [](uint64_t lease, uint64_t serial, const XiaohuPuppetPose* poses, uint32_t count,
                                           const int32_t* cal, uint32_t from, uint32_t to, float blend) -> int32_t {
            if (fault == 1) throw std::runtime_error("the disk is full");
            if (fault == 2) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
            return apply(lease, serial, poses, count, cal, from, to, blend);
        };
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", "f2 editor on; f4 clip open_latest; f6 scene enter");
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            WarpScreen screen;
            for (int i = 0; i < 10; ++i) screen.present_frame();
            assert(g_host.activeLease != 0 && g_host.livePuppets() == 1);
            // An ordinary error passes: message, next frame, everything still there.
            fault = 1;
            for (int i = 0; i < 5; ++i) screen.present_frame();
            fault = 0;
            for (int i = 0; i < 3; ++i) screen.present_frame();
            assert(!safety::disabled.load() && g_host.activeLease != 0);
            assert(g_host.hasLog("frame work failed: the disk is full"));
            // Memory damage ends the editor, not the game.
            fault = 2;
            screen.present_frame();
            assert(safety::disabled.load());
            assert(g_host.activeLease == 0 && g_host.exitCalls == 1 && g_host.livePuppets() == 0);
            assert(g_host.hasLog("The game was given back"));
            const auto declined = g_host.preViewDeclinedCount;
            for (int i = 0; i < 3; ++i) screen.present_frame();
            assert(g_host.exitCalls == 1 && g_host.preViewDeclinedCount == declined + 3);
        }
        g_host.api4.scene_apply_frame = apply;
    } else if (mode == "legacy-v1") {
        // 3. Old VCLP v1 clip still opens cleanly and refuses scene enter (falls back to picture playback)
        format::Clip legacy;
        legacy.duration_ms = 1000;
        tracks::Frame f{};
        f.generation = 1;
        std::vector<uint8_t> buf(256);
        size_t used = 0;
        assert(tracks::encode(f, buf.data(), buf.size(), used));
        format::Bytes snap(12 + used);
        uint64_t ts = 0;
        uint32_t sz = static_cast<uint32_t>(used);
        std::memcpy(snap.data(), &ts, 8);
        std::memcpy(snap.data() + 8, &sz, 4);
        std::memcpy(snap.data() + 12, buf.data(), used);
        legacy.tracks.push_back({format::fourcc('S','N','A','P'), 1, std::move(snap)});
        std::string err;
        assert(format::save(root / "clips" / "Legacy-v1.vclip", legacy, err));

        g_host.resetState();
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 editor on; f4 clip open_latest; f6 scene enter");
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto ctrl = std::make_unique<controller::Controller>(std::move(mods), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl->attach(g_host.api1));
        WarpScreen screen;
        for (int i = 0; i < 10; ++i) screen.present_frame();
        assert(g_host.hasLog("TEST clip_open_latest ok"));
        assert(g_host.hasLog("TEST scene_enter fail"));
        assert(g_host.activeLease == 0);
    } else if (mode == "scene-flight") {
        // 4. Verify 3D Replay camera uses frozen flight input (mouse/keyboard/wheel/gamepad)
        //    AND does not clash with Frozen Shot HUD/keys (M, V, H, Pad A/X, P).
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 10; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            auto& ped = tf.frame.characters.emplace().emplace_back();
            ped.stable_id = 101; ped.model_hash = 0x101;
            ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{500, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "Scene-flight.vclip", clip, err));

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };

        g_host.resetState();
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 editor on; f4 clip open_latest; f6 scene enter; f8 editor off");
        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            bool stillHookCalled = false;
            ctrl->set_still_capture_hook([&](const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE, replay_editor::ui::Snapshot&) {
                stillHookCalled = true;
                return true;
            });
            assert(ctrl->attach(g_host.api1));

            WarpScreen screen;
            for (int i = 0; i < 12; ++i) screen.present_frame();
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(mods->lastSnap.sceneReplayActive);
            assert(!mods->lastSnap.frozen.active);

            // Toggle 3D Replay Free Camera via Ctrl+F2 (editor is hidden).
            assert(press_freecam());
            screen.present_frame();
            screen.present_frame();
            assert(mods->lastSnap.sceneFreecamActive);
            assert(!mods->lastSnap.frozen.active); // Frozen Shot HUD must NOT activate!
            assert(g_host.clockCalls == 0);        // Host clock must NOT pause!

            // Fly right (+X) via held 'D', climb (+Z) via gamepad RT, rotate via mouse move,
            // and adjust FOV via Alt+wheel.
            XiaohuInput m0{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(400, 300), nullptr};
            XiaohuInput m1{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(460, 280), nullptr};
            assert(g_host.inputCb(&m0) && g_host.inputCb(&m1));
            XiaohuInput dDown{1, WM_KEYDOWN, 0, 'D', 0, nullptr};
            XiaohuInput dUp{1, WM_KEYUP, 0, 'D', 0, nullptr};
            assert(g_host.inputCb(&dDown));
            XiaohuPad pad{};
            pad.right_trigger = 0.85f;
            XiaohuInput padEv{2, 0, 0, 0, 0, &pad};
            for (int i = 0; i < 15; ++i) {
                assert(g_host.inputCb(&padEv));
                Sleep(10);
                screen.present_frame();
            }
            assert(g_host.inputCb(&dUp));
            pad = {};
            assert(g_host.inputCb(&padEv));
            // Alt + wheel zoom should adjust 3D Replay camera FOV just like Frozen Shot.
            XiaohuInput altDown{1, WM_KEYDOWN, 0, VK_LMENU, 0, nullptr};
            XiaohuInput altUp{1, WM_KEYUP, 0, VK_LMENU, 0, nullptr};
            XiaohuInput wheel{1, WM_MOUSEWHEEL, 0, MAKEWPARAM(0, WHEEL_DELTA * 2), 0, nullptr};
            assert(g_host.inputCb(&altDown) && g_host.inputCb(&wheel));
            screen.present_frame();
            assert(g_host.inputCb(&altUp));
            screen.present_frame();
            assert(g_host.lastPublishedView.position[0] > 0.3f);
            assert(g_host.lastPublishedView.position[2] > 0.15f);
            assert(std::fabs(g_host.lastPublishedView.right[1]) > 0.01f);
            assert(g_host.lastPublishedView.vertical_fov_degrees < 57.0f);

            // Press Frozen Shot keys (M, V, H, Pad A/X) while in 3D Replay free camera:
            // none may trigger Frozen Shot markers, preview, or banner toggle. They set and
            // play the clip's own camera keys instead (mode first-use).
            // Pressing P in 3D Replay now triggers live 3D Replay still capture via the still hook!
            auto tapKey = [&](unsigned vk) {
                XiaohuInput dn{1, WM_KEYDOWN, 0, vk, 0, nullptr};
                XiaohuInput up{1, WM_KEYUP, 0, vk, 0, nullptr};
                g_host.inputCb(&dn);
                screen.present_frame();
                g_host.inputCb(&up);
                screen.present_frame();
            };
            tapKey('M');
            tapKey('V');
            tapKey('H');
            pad.buttons = freecam::kPadA | freecam::kPadX;
            g_host.inputCb(&padEv);
            screen.present_frame();
            pad.buttons = 0;
            g_host.inputCb(&padEv);
            screen.present_frame();
            assert(!mods->lastSnap.frozen.active);
            assert(mods->lastSnap.frozen.markerCount == 0);
            assert(!mods->lastSnap.frozen.previewing);
            assert(mods->lastSnap.frozen.bannerVisible);
            assert(!stillHookCalled);
            tapKey('P');
            assert(stillHookCalled);
            stillHookCalled = false;

            // Exit 3D Replay, then verify real Frozen Shot via Ctrl+F2 still works cleanly!
            ctrl->submit({replay_editor::ui::Action::exitSceneReplay});
            screen.present_frame();
            screen.present_frame();
            assert(!mods->lastSnap.sceneReplayActive);
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);

            assert(press_freecam());
            screen.present_frame();
            screen.present_frame();
            assert(mods->lastSnap.frozen.active);
            assert(g_host.clockCalls == 1);
        }
    } else if (mode == "late-attach") {
        // Reproduces the exact real-host startup sequence (apps/xiaohu/src/mods.rs + mod_api.rs):
        // 1. Mod DLL attaches while mod_api::attach() has NOT run yet:
        //    xiaohu_get_mod_api(4) returns API_V4_NONE (size=208, version=4, caps=0, view_caps=6),
        //    xiaohu_get_mod_api(3) returns API_V3 (size=144, version=3, view_caps=6).
        // 2. Host later finishes mod_api::attach(): title_camera=true, scene_caps=0x15, so
        //    xiaohu_get_mod_api(4) switches to a different static table TITLE_API_V4_FULL
        //    (size=208, version=4, caps=0x15, view_caps=0x0e).
        // 3. Host refuses on_scene_capture() while inside Present (IN_CALLBACK == true).
        // Prove the mod discovers caps=0x15, subscribes capture off-callback, records ETRK v2,
        // and enters/exits 3D Replay cleanly.
        static_assert(sizeof(XiaohuModApi) == 80, "v1 size mismatch with host");
        static_assert(sizeof(XiaohuModApiV2) == 112, "v2 size mismatch with host");
        static_assert(sizeof(XiaohuModApiV3) == 144, "v3 size mismatch with host");
        static_assert(sizeof(XiaohuModApiV4) == 312, "v4 size mismatch with host");
        static_assert(sizeof(XiaohuSceneSnapshot) == 152, "v4 snapshot size mismatch with host");
        static_assert(sizeof(XiaohuVehiclePaintExt) == 160, "v4 paint ext size mismatch with host");
        static_assert(sizeof(XiaohuVehicleWheelState) == 72, "v4 wheel state size mismatch with host");
        static_assert(offsetof(XiaohuModApiV4, scene_capabilities) == 144, "v4 caps offset mismatch");
        static_assert(offsetof(XiaohuModApiV4, puppet_set_appearance) == 208, "v4 appearance setter offset mismatch");
        static_assert(offsetof(XiaohuModApiV4, puppet_set_vehicle_paint) == 216, "v4 paint ext setter offset mismatch");
        static_assert(offsetof(XiaohuModApiV4, query_model_valid) == 224, "v4 query_model_valid offset mismatch");
        static_assert(offsetof(XiaohuModApiV4, list_weather_hashes) == 232, "v4 list_weather_hashes offset mismatch");
        static_assert(offsetof(XiaohuModApiV4, puppet_play_anim) == 240, "v4 puppet_play_anim offset mismatch");

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };

        g_host.resetState();
        g_host.lateAttachMode = true;
        g_host.titleCameraReady.store(false, std::memory_order_release);
        g_host.sceneCaps.store(0, std::memory_order_release);

        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f8 record start; f16 record stop; f20 editor on; f22 clip open_latest; f24 scene enter; f28 scene exit; f30 editor off");
        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));

            // Immediately after attach, host still returned API_V4_NONE (caps=0).
            assert(g_host.sceneCaptureCb == nullptr);
            assert(g_host.refusedCapsZero.load() == 0);

            WarpScreen screen;
            screen.present_frame();
            screen.present_frame();
            assert(!mods->lastSnap.hostHasSceneReplay);
            assert(!mods->lastSnap.frozen.hasTitlePublisher);
            assert(g_host.sceneCaptureCb == nullptr);

            // Simulate host mod_api::attach() completing: TITLE_CAMERA=true, SCENE_CAPABILITIES=0x15.
            g_host.titleCameraReady.store(true, std::memory_order_release);
            g_host.sceneCaps.store(
                XIAOHU_SCENE_ENTITY_CAPTURE | XIAOHU_SCENE_PUPPET_PLAYBACK | XIAOHU_SCENE_WORLD_THEATRE,
                std::memory_order_release);

            // Present frames until the off-callback threadpool worker subscribes on_scene_capture.
            const auto deadline = GetTickCount64() + 5000;
            while (!g_host.subscribedOffCallback.load(std::memory_order_acquire) &&
                   GetTickCount64() < deadline) {
                screen.present_frame();
                Sleep(5);
            }
            assert(g_host.subscribedOffCallback.load(std::memory_order_acquire));
            assert(g_host.sceneCaptureCb != nullptr);
            assert(g_host.refusedInCallback.load() == 0);
            assert(g_host.captureMaxHz == 30 && g_host.captureMaxPose == 9);

            // One more frame binds the scene capture buffer on Present thread and updates snapshot.
            screen.present_frame();
            assert(mods->lastSnap.hostHasSceneReplay);
            assert(mods->lastSnap.frozen.hasTitlePublisher);

            // Push live scene snapshots while the script records, saves, opens, enters, and exits 3D Replay.
            for (int f = 0; f < 30; ++f) {
                screen.push_snapshot(uint64_t(f + 1), float(f) * 0.5f);
                screen.present_frame();
            }
            assert(g_host.hasLog("TEST record_start ok"));
            assert(g_host.hasLog("TEST save_done ok"));
            assert(g_host.hasLog("TEST clip_open_latest ok"));
            const auto enterLog = g_host.findLog("TEST scene_enter ok");
            assert(!enterLog.empty());
            assert(enterLog.find("has_track=1") != std::string::npos);
            assert(enterLog.find("caps=15") != std::string::npos);
            assert(enterLog.find("puppets_total=2") != std::string::npos);
            assert(enterLog.find("puppets_ready=2") != std::string::npos);
            const auto exitLog = g_host.findLog("TEST scene_exit ok");
            assert(!exitLog.empty());
            assert(exitLog.find("cleaned=1") != std::string::npos);
        }
        assert(g_host.unregisterSceneCalls == 1);
        g_host.lateAttachMode = false;
    } else if (mode == "pose-attach") {
        // End-to-end Stage B3 test: synthetic v4 host emitting walking-cycle dual-bank bones +
        // entity_bone_layouts -> Controller records & saves ETRK v3 -> reopens -> enters 3D Replay ->
        // selects Player + Head bone via Action::setSceneTarget -> seeks -> verifies scene_apply_frame
        // receives poses[].bones with XIAOHU_PUPPET_POSE_BONES_DUAL_BANK and on_pre_view follows head bone.
        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };

        g_host.resetState();
        g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                         XIAOHU_SCENE_POSE_CAPTURE |
                                         XIAOHU_SCENE_PUPPET_PLAYBACK |
                                         XIAOHU_SCENE_POSE_OVERRIDE |
                                         XIAOHU_SCENE_WORLD_THEATRE;
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 record start; f14 record stop; f16 editor on; f18 clip open_latest; f20 scene enter");

        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        {
            controller::Controller ctrl(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl.attach(g_host.api1));
            assert(g_host.sceneCaptureCb != nullptr);

            WarpScreen screen;
            constexpr uint32_t kM = 8;
            constexpr uint32_t kTotalBones = 2 * kM + 1;
            constexpr uint64_t kLayoutId = 0xB04E1A4000000008ULL;
            auto push_walking = [&](uint64_t tick) {
                const float t_s = float(tick) * 0.05f;
                const float bob = 0.06f * std::sin(2.0f * 3.14159265f * t_s);
                std::vector<XiaohuBoneQts> bones(kTotalBones);
                for (uint32_t i = 0; i < kTotalBones; ++i) {
                    bones[i].quat[3] = 1.0f;
                    bones[i].scale[0] = bones[i].scale[1] = bones[i].scale[2] = 1.0f;
                }
                // Populate Bank 2 (offset kM + 1) with distinct humanoid heights:
                // 0=Pelvis(0.92), 1=Spine(1.25), 2=Head(1.75 + bob), 3=LeftHand(-0.4, 1.0), 4=RightHand(+0.4, 1.0)
                bones[kM + 1 + 0].trans[2] = 0.92f + bob;
                bones[kM + 1 + 1].trans[2] = 1.25f + bob;
                bones[kM + 1 + 2].trans[2] = 1.75f + bob;
                bones[kM + 1 + 3].trans[0] = -0.40f; bones[kM + 1 + 3].trans[2] = 1.00f;
                bones[kM + 1 + 4].trans[0] = +0.40f; bones[kM + 1 + 4].trans[2] = 1.00f;
                bones[kM + 1 + 5].trans[2] = 0.50f;
                bones[kM + 1 + 6].trans[2] = 0.25f;
                bones[kM + 1 + 7].trans[2] = 0.05f;

                XiaohuEntitySample ent{};
                ent.stable_id = 701;
                ent.model_hash = 0x701ULL;
                ent.kind = XIAOHU_ACTOR_PED;
                ent.seat_or_slot = -3;
                ent.bone_count = kTotalBones;
                ent.bone_offset = 0;
                ent.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
                ent.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {3.0f + 1.2f * t_s, 2.0f, 0.5f}};
                const uint64_t layouts[1] = {kLayoutId};

                XiaohuSceneSnapshot snap{};
                snap.size = sizeof(XiaohuSceneSnapshot);
                snap.flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                             XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
                snap.session_epoch = g_host.epoch.load();
                snap.tick_id = tick;
                snap.timestamp_ns = (screen.frameIndex + 1) * screen.stepNs;
                snap.entity_count = 1;
                snap.entities = &ent;
                snap.bone_count = kTotalBones;
                snap.bones = bones.data();
                snap.entity_bone_layouts = layouts;
                g_host.sceneCaptureCb(&snap);
            };

            for (int f = 0; f < 24; ++f) {
                push_walking(uint64_t(f + 1));
                screen.present_frame();
            }
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(!g_host.applied.empty());
            const auto& firstApplied = g_host.applied.back();
            assert(firstApplied.poses.size() == 1);
            assert(firstApplied.poses[0].bone_count == kTotalBones);
            assert((firstApplied.poses[0].pose_flags & 0xFFFFu) == XIAOHU_PUPPET_POSE_BONES_DUAL_BANK);
            assert(firstApplied.bones[0].size() == kTotalBones);

            // Verify 3D Replay UI snapshot exposes the actor AND its Head/Spine/Hand bones!
            assert(!mods->lastSnap.cameraTargets.empty());
            const auto& actor = mods->lastSnap.cameraTargets.front();
            assert(actor.entity.name.find("Player") != std::string::npos);
            assert(actor.bones.size() >= 3);

            // Simulate picking Player + Head bone in the 3D Replay UI (Attached mode)
            replay_editor::ui::Command pick{replay_editor::ui::Action::setSceneTarget};
            pick.settings.camera = replay_editor::ui::Camera::attached;
            pick.settings.attach = {actor.entity.id, tracks::bone_id_head};
            ctrl.submit(pick);
            screen.present_frame();
            screen.present_frame();

            // Verify on_pre_view camera moved to follow the Head bone height (~0.5 root Z + 1.75 head Z + 0.15 attach offset = ~2.4 m)!
            const float headCamX0 = g_host.lastPublishedView.position[0];
            const float headCamZ0 = g_host.lastPublishedView.position[2];
            assert(headCamZ0 > 2.15f && headCamZ0 < 2.65f);

            // Seek forward by 0.4 s and verify the attached camera moved along +X with the walking player's head!
            replay_editor::ui::Command seekCmd{replay_editor::ui::Action::seek};
            seekCmd.clip = mods->lastSnap.activeClip;
            seekCmd.value = 0.4;
            ctrl.submit(seekCmd);
            for (int k = 0; k < 4; ++k) screen.present_frame();
            assert(g_host.lastPublishedView.position[0] > headCamX0 + 0.25f);
            assert(g_host.lastPublishedView.position[2] > 2.15f && g_host.lastPublishedView.position[2] < 2.65f);

            ctrl.submit({replay_editor::ui::Action::exitSceneReplay});
            screen.present_frame();
            screen.present_frame();
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
        assert(g_host.unregisterSceneCalls == 1);
    } else if (mode == "markers-modes") {
        // 5. Markers + camera modes evaluated at times + actor list/pick + retimed 3D export parity.
        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };
        g_host.resetState();
        const std::string script =
            "f2 record start; "
            "f20 record stop; "
            "f22 editor on; "
            "f24 clip open_latest; "
            "f26 actor list; "
            "f28 actor pick 2; "
            "f30 scene enter; "
            "f32 marker3d add 0.00 behind player blend=linear speed=50 dof=40 focus=auto shake=25; "
            "f33 marker3d add 0.20 orbit player yaw=90 dist=5 blend=ease speed=100 dof=20 focus=auto shake=10; "
            "f34 marker3d add 0.35 side 202 blend=linear speed=200; "
            "f35 marker3d add 0.50 front player blend=cut speed=100; "
            "f36 marker3d add 0.60 target 202 pos=0,-4,2 blend=dolly speed=100; "
            "f37 marker3d add 0.70 attach 202 pos=0,-2,1 blend=cut speed=100; "
            "f39 scene seek 0.10; "
            "f42 scene seek 0.25; "
            "f45 scene seek 0.40; "
            "f48 scene seek 0.55; "
            "f51 scene seek 0.65; "
            "f54 scene seek 0.70; "
            "f57 scene export; "
            "f59 export wait; "
            "f62 scene exit";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10;
        mods->exportDefaults.fpsDenominator = 1;
        mods->exportDefaults.codec = exporting::Codec::Ffv1;

        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));

            WarpScreen screen;
            std::map<int, XiaohuViewPose> capturedViews;
            for (int i = 0; i < 160; ++i) {
                screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f, i >= 10);
                screen.present_frame();
                if (i == 40 || i == 43 || i == 46 || i == 49 || i == 52 || i == 55) {
                    capturedViews[i] = g_host.lastPublishedView;
                }
                if (g_host.hasLog("TEST scene_exit ")) break;
            }

            assert(g_host.hasLog("TEST actor_list ok"));
            const auto actorLog = g_host.findLog("TEST actor_list ok");
            assert(actorLog.find("count=3") != std::string::npos);
            assert(actorLog.find("player:101:0x101010") != std::string::npos);
            assert(actorLog.find("ped:102:0x102020") != std::string::npos);
            assert(actorLog.find("vehicle:202:0x202020") != std::string::npos);

            assert(g_host.hasLog("TEST actor_pick ok"));
            const auto pickLog = g_host.findLog("TEST actor_pick ok");
            assert(pickLog.find("actor=202") != std::string::npos);
            assert(pickLog.find("kind=vehicle") != std::string::npos);

            // Verify all 6 markers added and evaluated across distinct camera modes.
            assert(g_host.hasLog("TEST marker3d_add ok"));
            assert(mods->lastSnap.markers.size() == 6);
            // Distinct evaluated poses across behind/orbit/side/front/target/attach seeks!
            const auto& vBehind = capturedViews.at(40);
            const auto& vOrbit  = capturedViews.at(43);
            const auto& vSide   = capturedViews.at(46);
            const auto& vFront  = capturedViews.at(49);
            const auto& vTarget = capturedViews.at(52);
            const auto& vAttach = capturedViews.at(55);
            auto dist3 = [](const XiaohuViewPose& a, const XiaohuViewPose& b) {
                return std::hypot(a.position[0] - b.position[0],
                    std::hypot(a.position[1] - b.position[1], a.position[2] - b.position[2]));
            };
            assert(dist3(vBehind, vOrbit) > 0.5f);
            assert(dist3(vOrbit, vSide) > 0.5f);
            assert(dist3(vSide, vFront) > 0.5f);
            assert(dist3(vFront, vTarget) > 0.5f);
            assert(dist3(vTarget, vAttach) > 0.5f);

            // Verify 3D export completed with exact retimed frame count (50% speed span increases frames!).
            assert(g_host.hasLog("TEST scene_export ok"));
            const auto exportDone = g_host.findLog("TEST export_done ok");
            assert(!exportDone.empty());
            assert(exportDone.find("exists=1") != std::string::npos);
            const auto fPos = exportDone.find("frames=");
            const auto tPos = exportDone.find("total=");
            assert(fPos != std::string::npos && tPos != std::string::npos);
            const uint64_t exportedFrames = std::stoull(exportDone.substr(fPos + 7));
            const uint64_t totalFrames = std::stoull(exportDone.substr(tPos + 6));
            assert(totalFrames >= 8 && exportedFrames == totalFrames);
            assert(g_host.hasLog("TEST scene_exit ok"));
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "film-moves") {
        // A ready-made move from the script: played, looked at from the free camera, exported.
        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };
        g_host.resetState();
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 record start; f20 record stop; f22 editor on; f24 clip open_latest; f30 scene enter; "
            "f32 shot add orbit 0.0 0.6 player; "
            "f36 scene seek 0.10; f39 scene seek 0.30; f42 scene seek 0.50; "
            "f45 freecam on; f47 move 0 -6 3 0; f53 freecam off; "
            "f57 scene export; f59 export wait; f62 scene exit");
        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10;
        mods->exportDefaults.fpsDenominator = 1;
        mods->exportDefaults.codec = exporting::Codec::Ffv1;
        auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl->attach(g_host.api1));
        WarpScreen screen;
        std::map<int, XiaohuViewPose> views;
        for (int i = 0; i < 160; ++i) {
            screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f, i >= 10);
            screen.present_frame();
            if (i == 37 || i == 40 || i == 43) views[i] = g_host.lastPublishedView;
            if (g_host.hasLog("TEST scene_exit ")) break;
        }
        assert(g_host.hasLog("TEST shot_add ok"));
        assert(mods->lastSnap.markers.size() == 9);
        for (const auto& m : mods->lastSnap.markers) assert(m.id && m.film && m.film->constantSpeed && m.attach.entity == 101);
        const auto apart = [&](int a, int b) {
            return std::hypot(views[a].position[0] - views[b].position[0], views[a].position[1] - views[b].position[1]);
        };
        assert(apart(37, 40) > 1.f && apart(40, 43) > 1.f);
        assert(g_host.findLog("TEST export_done ok").find("exists=1") != std::string::npos);
        assert(g_host.hasLog("TEST scene_exit ok"));
        assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
    } else if (mode == "live-look" || mode == "live-look-no-depth") {
        // The look, the blur and the clip's own time and weather, while playing and in a film.
        const bool gives = mode == "live-look";
        g_host.resetState();
        g_host.speaksV2 = true;
        g_host.givesDepth = gives;
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 record start; f20 record stop; f22 editor on; f24 clip open_latest; "
            "f26 marker3d add 0.0 free pos=0,-5,1 focus=5 dof=100; f30 scene enter; "
            "f40 world time=23:30 weather=rain; f50 world recorded; f56 world time=06:00; "
            "f60 filter set noir; f130 scene export; f132 export wait; f136 scene exit");
        auto owned = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        owned->exportDefaults.ffmpeg = ffmpegPath;
        owned->exportDefaults.fpsNumerator = 10;
        owned->exportDefaults.fpsDenominator = 1;
        owned->exportDefaults.codec = exporting::Codec::Ffv1;
        auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
        assert(ctrl->attach(g_host.api1));
        assert(g_host.presentV2Cb);
        WarpScreen screen(256, 144, DXGI_FORMAT_R8G8B8A8_UNORM, true);
        std::map<int, uint32_t> flags;
        std::map<int, SynthHost::Applied> scene;
        for (int i = 0; i < 700; ++i) {
            screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f, i >= 10);
            screen.present_frame();
            flags[i] = g_host.pictureFlags;
            if (!g_host.applied.empty()) scene[i] = g_host.applied.back();
            if (g_host.hasLog("TEST scene_exit ")) break;
        }
        assert(!flags[21]); // nothing set: the host is asked for nothing
        assert(flags[36] == (XIAOHU_PICTURE_DEPTH | XIAOHU_PICTURE_CHANGED));
        const auto rain = tracks::weather_hash("rain");
        assert(g_host.hasLog("TEST world_set ok"));
        assert(scene[36].calendar[4] == 12 && scene[36].weatherFrom == 1 && scene[36].weatherTo == 2);
        assert(scene[46].calendar[4] == 23 && scene[46].calendar[5] == 30 && scene[46].calendar[3] == 2026);
        assert(scene[46].weatherFrom == rain && scene[46].weatherTo == rain);
        assert(scene[54].calendar[4] == 12 && scene[54].weatherFrom == 1 && scene[54].weatherTo == 2);
        assert(scene.rbegin()->second.calendar[4] == 6); // in the film too
        assert(g_host.hasLog("look in the picture: first one drawn"));
        assert(g_host.hasLog("depth of field: first picture") == gives);
        assert((g_host.depthGivenFrames > 0) == gives);
        // Without a depth picture the film is made all the same.
        assert(g_host.findLog("TEST export_done ok").find("exists=1") != std::string::npos);
        assert(!g_host.hasLog("left out, error"));
        assert(g_host.hasLog("TEST scene_exit ok") && g_host.activeLease == 0);
    } else if (mode == "mixed-project") {
        // 6. Mixed project combining 3D Replay segment + Picture-only segment exported in ONE pass
        //    (all within one Controller instance so host singleton callbacks stay clean).
        g_host.resetState();
        const std::string script =
            "f2 record start; "
            "f12 record stop; "
            "f22 editor on; "
            "f24 clip open_latest; "
            "f26 project new; "
            "f28 project append_latest; "
            "f30 segment open 0; "
            "f32 marker3d add 0.00 behind player blend=linear speed=50 focus=auto; "
            "f34 segment mode 0 3d; "
            "f36 project save; "
            "f50 segment mode 1 3d; "
            "f52 project save; "
            "f54 project reopen; "
            "f56 export project; "
            "f58 export wait";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };
        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10;
        mods->exportDefaults.fpsDenominator = 1;
        mods->exportDefaults.codec = exporting::Codec::Ffv1;

        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));

            WarpScreen screen;
            bool clipBCreated = false;
            bool clipBAppended = false;
            uint64_t clipADurMs = 0;
            uint64_t clipBDurMs = 0;
            for (int i = 0; i < 220; ++i) {
                screen.push_snapshot(uint64_t(i + 1), float(i) * 0.5f);
                screen.present_frame();
                // After f36 saves the 1-segment project, create Picture-only Clip B on disk by
                // stripping ETRK v2 from Clip A, rescan, and append Clip B as segment 1 before f50!
                if (!clipBCreated && g_host.hasLog("TEST project_save ok")) {
                    fs::path clipAPath;
                    for (const auto& entry : fs::directory_iterator(root / "clips")) {
                        if (entry.path().extension() == L".vclip") { clipAPath = entry.path(); break; }
                    }
                    assert(!clipAPath.empty());
                    format::Clip clipA;
                    std::string err;
                    assert(format::load(clipAPath, clipA, err));
                    assert(tracks::SceneTrack::has_scene_track(clipA));
                    clipADurMs = clipA.duration_ms;

                    format::Clip clipB;
                    clipB.duration_ms = clipA.duration_ms;
                    for (const auto& tr : clipA.tracks) {
                        if (tr.tag == tracks::scene_track_tag) continue;
                        if (tr.tag == format::fourcc('S','N','A','P')) continue;
                        clipB.tracks.push_back(tr);
                    }
                    clipBDurMs = clipB.duration_ms;
                    const fs::path clipBPath = root / "clips" / "ClipB-PictureOnly.vclip";
                    assert(format::save(clipBPath, clipB, err));
                    assert(!tracks::SceneTrack::has_scene_track(clipB));
                    clipBCreated = true;
                    // Force a gallery scan by submitting refreshMovies (which runs library.scan()).
                    ctrl->submit({replay_editor::ui::Action::refreshMovies});
                }
                if (clipBCreated && !clipBAppended && mods->lastSnap.activeProject) {
                    for (const auto& c : mods->lastSnap.clips) {
                        if (c.name == "ClipB-PictureOnly.vclip") {
                            replay_editor::ui::Command app{replay_editor::ui::Action::appendSegment};
                            app.project = mods->lastSnap.activeProject;
                            app.clip = c.id;
                            ctrl->submit(app);
                            clipBAppended = true;
                            break;
                        }
                    }
                }
                if (g_host.hasLog("TEST export_wait ")) break;
            }

            assert(clipBCreated && clipBAppended);
            assert(clipADurMs > 0 && clipBDurMs > 0);
            // Expected combined frame count at 10 fps:
            // seg 0 (3D at 50% speed): retimed = 2 * clipADurMs
            // seg 1 (Picture at 100%): clipBDurMs
            const auto calcFrames = [](uint64_t us, unsigned fps) {
                return std::max<uint64_t>(1, (us / 1000000ULL) * fps + ((us % 1000000ULL) * fps + 999999ULL) / 1000000ULL);
            };
            const uint64_t expectedSeg0Frames = calcFrames(clipADurMs * 1000ULL * 2ULL, 10);
            const uint64_t expectedSeg1Frames = calcFrames(clipBDurMs * 1000ULL, 10);
            // Cuts are rounded on the sum of the lengths, so that they stay with the music.
            const uint64_t sumMs = clipADurMs * 2 + clipBDurMs;
            const uint64_t expectedTotalFrames = (sumMs * 10 + 500) / 1000;
            assert(expectedTotalFrames <= expectedSeg0Frames + expectedSeg1Frames);

            // Segment 1 (Picture-only) must refuse 3D mode; Segment 0 (ETRK v2) must accept 3D mode!
            assert(g_host.hasLog("TEST segment_mode fail"));
            assert(g_host.hasLog("TEST segment_mode ok"));
            assert(g_host.hasLog("TEST project_reopen ok"));
            assert(mods->lastSnap.segments.size() == 2);
            assert(mods->lastSnap.segments[0].useSceneReplay);
            assert(!mods->lastSnap.segments[1].useSceneReplay);

            // One-pass mixed export must succeed with EXACT combined frame count!
            assert(g_host.hasLog("TEST export_project ok"));
            const auto exportDone = g_host.findLog("TEST export_done ok");
            assert(!exportDone.empty());
            assert(exportDone.find("exists=1") != std::string::npos);
            const auto fPos = exportDone.find("frames=");
            const auto tPos = exportDone.find("total=");
            assert(fPos != std::string::npos && tPos != std::string::npos);
            const uint64_t exportedFrames = std::stoull(exportDone.substr(fPos + 7));
            const uint64_t totalFrames = std::stoull(exportDone.substr(tPos + 6));
            assert(totalFrames == expectedTotalFrames);
            assert(exportedFrames == expectedTotalFrames);
            // 3D segment stepped puppets through v4 scene_apply_frame, and temporary lease was cleaned up!
            assert(g_host.applied.size() >= expectedSeg0Frames);
            assert(g_host.activeLease == 0);
            assert(g_host.livePuppets() == 0);
        }
    } else if (mode == "film") {
        // A project of four clips played as one film: two parts of one recording, a second
        // recording elsewhere, and a clip without any 3D recording. One lease for all of it, the
        // people of the second recording made ahead and unseen, the editor back at the end.
        const auto save_scene = [&](const char* name, uint64_t generation, uint64_t id, float x) {
            std::vector<tracks::TimedFrame> frames;
            for (int f = 0; f <= 60; ++f) {
                tracks::TimedFrame tf{};
                tf.time_us = uint64_t(f) * 50000ULL;
                tf.frame.generation = generation;
                tf.frame.tick_id = uint64_t(f + 1);
                tf.frame.has_v2_scene = true;
                tf.frame.camera = replay_editor::camera::Pose{{1,0,0}, {0,0,1}, {0,-1,0}, {x, -5.f, 2.f}, 50.f};
                auto& ped = tf.frame.characters.emplace().emplace_back();
                ped.handle = uint32_t(id); ped.stable_id = id; ped.model_hash = 0x101 + id;
                ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
                ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {x + float(f) * .1f, 0.f, 0.f}};
                tf.frame.vehicles.emplace();
                tf.frame.props.emplace();
                frames.push_back(std::move(tf));
            }
            format::Track etrk;
            std::vector<format::AssetEntry> assets;
            assert(tracks::build_scene_track(frames, etrk, assets));
            std::string err;
            assert(format::save(root / "clips" / name, format::Clip{3000, {etrk}, assets}, err));
        };
        save_scene("One.vclip", 100, 101, 0.f);
        save_scene("Two.vclip", 200, 501, 500.f);
        std::string err;
        assert(format::save(root / "clips" / "Flat.vclip", format::Clip{1000, {}}, err));
        format::Project film{"Film", {{"One.vclip", 3000, 0, 700, {}}, {"One.vclip", 3000, 2000, 2700, {}},
                                      {"Two.vclip", 3000, 500, 1300, {}}, {"Flat.vclip", 1000, 0, 400, {}}}};
        for (int i = 0; i < 3; ++i) assert(format::write_segment_scene_mode(film.clips[i], true, err));
        assert(format::save(root / "projects" / "Film.vproj", film, err));

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };
        using UiAction = replay_editor::ui::Action;
        g_host.resetState();
        g_host.defaultDelayPolls = 6; // people take a while to load
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", nullptr);
        {
            auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
            auto* mods = owned.get();
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            WarpScreen screen;
            const auto until = [&](const char* what, auto done, int most = 4000) {
                for (int i = 0; i < most; ++i) {
                    screen.present_frame();
                    if (done()) return;
                    Sleep(4);
                }
                std::fprintf(stderr, "film: waited in vain for: %s (status: %s)\n", what, mods->lastSnap.status.c_str());
                assert(false);
            };
            auto& s = mods->lastSnap;
            until("projects", [&] { return !s.projects.empty() && s.clips.size() == 3; });
            ctrl->submit({UiAction::toggleEditor});
            replay_editor::ui::Command open{UiAction::openProject};
            open.project = s.projects.front().id;
            ctrl->submit(open);
            until("lengths", [&] { return s.segments.size() == 4 && s.film.length > 0; });
            assert(std::abs(s.film.length - 2.6) < .002 && std::abs(s.segments[2].filmStart - 1.4) < .002);

            // Every edit of the page once, and back again.
            const auto edit = [&](UiAction action, size_t segment, double value, int choice, auto done) {
                replay_editor::ui::Command c{action};
                c.project = s.activeProject;
                c.segment = segment < s.segments.size() ? s.segments[segment].id : 0;
                c.value = value;
                c.choice = choice;
                ctrl->submit(c);
                until("edit", done);
            };
            edit(UiAction::setJoin, 1, 1., int(replay_editor::ui::FilmJoin::black), [&] { return s.segments[1].joinNext == 1; });
            edit(UiAction::setFilmLength, 1, .5, 0, [&] { return std::abs(s.segments[1].filmLength - .5) < .002; });
            assert(s.segments[1].joinNext == 1); // the fade went along
            edit(UiAction::placeSegment, 0, 0, 2, [&] { return s.segments[2].name == "One.vclip" && s.segments[1].name == "Two.vclip"; });
            edit(UiAction::splitFilm, 99, .2, 0, [&] { return s.segments.size() == 5; });
            edit(UiAction::addMark, 99, 1.25, 0, [&] { return s.film.marks.size() == 1; });
            for (int i = 0; i < 5; ++i) edit(UiAction::undoFilm, 99, 0, 0, [&, had = s.film.canRedo ? 1 : 0] { (void)had; return s.film.canRedo; });
            until("all undone", [&] { return s.segments.size() == 4 && !s.film.canUndo; });
            assert(s.film.marks.empty() && s.segments[1].joinNext == 0 && std::abs(s.film.length - 2.6) < .002);
            assert(s.segments[0].name == "One.vclip" && s.segments[2].name == "Two.vclip");

            const unsigned entered = g_host.enterCalls;
            replay_editor::ui::Command play{UiAction::playFilm};
            play.project = s.activeProject;
            ctrl->submit(play);
            bool sawUnseen = false, sawSecond = false, sawFlat = false, hidden = false;
            uint64_t aheadId = 0;
            double last = -1;
            until("the end of the film", [&] {
                if (s.film.playing) {
                    assert(s.film.seconds >= last - 1e-6); // time never runs back
                    last = s.film.seconds;
                    hidden = true;
                    if (s.activeSegment == s.segments[3].id) sawFlat = true;
                }
                if (!g_host.applied.empty()) for (const auto& pose : g_host.applied.back().poses) {
                    if (!pose.visible) {
                        sawUnseen = true;
                        aheadId = pose.puppet_id;
                        assert(pose.transform.pos[2] < -30.f && pose.transform.pos[0] > 490.f);
                    } else if (pose.puppet_id == aheadId) {
                        sawSecond = true;
                        assert(pose.transform.pos[2] > -1.f);
                    }
                }
                return s.film.played == 1 && !s.film.playing && !g_host.activeLease;
            });
            assert(hidden && sawUnseen && sawSecond && sawFlat);
            assert(g_host.enterCalls == entered + 1); // the scene was never left in between
            assert(g_host.livePuppets() == 0);
            const auto line = g_host.findLog("ReplayEditor film: stopped");
            std::puts(line.c_str());
            assert(line.find("clips made ahead 1") != std::string::npos && line.find("waited 0 times") != std::string::npos);

            // Stopped in the middle: the scene closes, too.
            ctrl->submit(play);
            until("second start", [&] { return s.film.playing && s.film.seconds > .3 && g_host.activeLease; });
            ctrl->submit({UiAction::stopFilm});
            until("second end", [&] { return !s.film.playing && !g_host.activeLease; });
            assert(s.film.played == 1);

            // Played from inside a clip: the player stands in it again afterwards, and as they did
            // not fly before, the camera follows the clip and not a flight they never began.
            replay_editor::ui::Command into{UiAction::openSegment};
            into.project = s.activeProject;
            into.segment = s.segments[0].id;
            ctrl->submit(into);
            until("the first clip", [&] { return s.activeSegment == s.segments[0].id && s.clipHasSceneTrack; });
            ctrl->submit({UiAction::enterSceneReplay});
            until("the clip in 3D", [&] { return s.sceneReplayActive; });
            ctrl->submit(play);
            until("third start", [&] { return s.film.playing && s.film.seconds > .3 && s.sceneFreecamActive; });
            ctrl->submit({UiAction::stopFilm});
            until("third end", [&] { return !s.film.playing; });
            for (int i = 0; i < 5; ++i) screen.present_frame();
            assert(s.sceneReplayActive && g_host.activeLease && !s.sceneFreecamActive);
        }
    } else if (mode == "no-host" || mode == "puppet-fail") {
        // 7. Clear states & messages when host lacks scene support OR puppets fail.
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 6; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            auto& ped = tf.frame.characters.emplace().emplace_back();
            ped.handle = 1; ped.stable_id = 101; ped.model_hash = 0x101;
            ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
            ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{300, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "Scene-failtest.vclip", clip, err));

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };

        g_host.resetState();
        if (mode == "no-host") g_host.disableScenePlayback = true;
        else g_host.forcePuppetFail = true;
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", "f2 editor on; f4 clip open_latest; f6 scene enter");
        {
            auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
            auto* mods = owned.get();
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            WarpScreen screen;
            for (int i = 0; i < 10; ++i) screen.present_frame();
            assert(g_host.hasLog("TEST scene_enter fail"));
            assert(g_host.activeLease == 0);
            assert(g_host.livePuppets() == 0);
            if (mode == "no-host") {
                assert(!mods->lastSnap.hostHasSceneReplay);
                assert(mods->lastSnap.sceneNotice.find("Host lacks 3D scene playback") != std::string::npos);
            } else {
                assert(mods->lastSnap.hostHasSceneReplay);
                assert(mods->lastSnap.clipHasSceneTrack);
                assert(!mods->lastSnap.sceneReplayActive);
                assert(mods->lastSnap.sceneNotice.find("puppets failed") != std::string::npos);
            }
        }
    } else if (mode == "resilient-budget") {
        // Reproduces the 15 Dec 08:59 in-game clip (65+ entities, real host 64-cap/async/fail rules):
        // - Verifies world_not_ready (-1) refusal leaves lease=0 cleanly and retry succeeds.
        // - Verifies puppet budget (player + player vehicle + 8 nearest peds + 8 nearest vehicles = 18),
        //   staggered creation (<=4/frame), lease kept when 1 ped fails puppet_create and 1 veh fails
        //   async puppet_status, missing count surfaced in UI snapshot, seek waits for puppets_ready
        //   and reuses puppets across seeks, play waits for puppets_ready, absent entities destroyed
        //   when moving to a later timestamp, freecam publishes 100% of frames without drops, and
        //   scene_exit cleans everything up cleanly.
        constexpr uint64_t kFailCreateHash = 0xBAD1001ULL;
        constexpr uint64_t kFailStatusHash = 0xBAD2002ULL;

        std::vector<tracks::TimedFrame> frames;
        for (int f = 0; f <= 20; ++f) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(f) * 50000ULL; // 0.00..1.00 s
            tf.frame.generation = 100;
            tf.frame.tick_id = uint64_t(f + 1);
            tf.frame.has_v2_scene = true;
            tf.frame.camera = replay_editor::camera::Pose{
                {1,0,0}, {0,0,1}, {0,-1,0}, {0.f, 0.f, 2.f}, 50.f};
            auto& chars = tf.frame.characters.emplace();
            auto& vehs = tf.frame.vehicles.emplace();
            auto& props = tf.frame.props.emplace();

            tracks::Character player{};
            player.handle = 1;
            player.stable_id = 1;
            player.model_hash = 0x1001;
            player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
            player.parent_id = 2;
            player.seat_or_slot = -1;
            player.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {40.f + float(f) * 0.2f, 0.f, 0.f}};
            chars.push_back(player);

            tracks::Vehicle pveh{};
            pveh.handle = 2;
            pveh.stable_id = 2;
            pveh.model_hash = 0x2002;
            pveh.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {40.f + float(f) * 0.2f, 0.f, 0.f}};
            vehs.push_back(pveh);

            // 25 nearby peds + 25 nearby vehicles + 13 props = 65 entities total in first half;
            // in the second half (t >= 0.70 s, f >= 14), all 25 peds and 25 vehicles disappear!
            if (f < 14) {
                for (int i = 1; i <= 25; ++i) {
                    tracks::Character c{};
                    c.handle = uint32_t(100 + i);
                    c.stable_id = uint64_t(100 + i);
                    c.model_hash = (i == 2) ? kFailCreateHash : uint64_t(0x10000 + i);
                    c.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
                    chars.push_back(c);
                }
                for (int i = 1; i <= 25; ++i) {
                    tracks::Vehicle v{};
                    v.handle = uint32_t(200 + i);
                    v.stable_id = uint64_t(200 + i);
                    v.model_hash = (i == 2) ? kFailStatusHash : uint64_t(0x20000 + i);
                    v.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {0.f, float(i), 0.f}};
                    vehs.push_back(v);
                }
            }
            for (int i = 1; i <= 13; ++i) {
                tracks::Prop p{};
                p.handle = uint32_t(300 + i);
                p.stable_id = uint64_t(300 + i);
                p.model_hash = uint64_t(0x30000 + i);
                p.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 1.f, 0.f}};
                props.push_back(p);
            }
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{1000, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "Crowded-65.vclip", clip, err));

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };

        g_host.resetState();
        g_host.enforceRealHostRules = true;
        g_host.defaultDelayPolls = 2; // async host: pending on create, ready on next tick
        g_host.failCreateModelHash = kFailCreateHash;
        g_host.failStatusModelHash = kFailStatusHash;

        // Script: enter -> seek 0.25 (waits for staggered/async puppets to be ready) ->
        // seek 0.40 (reuses existing puppets!) -> freecam on/move/off -> play -> pause ->
        // seek 0.85 (absent entities destroyed) -> exit.
        const std::string script =
            "f2 editor on; "
            "f4 clip open_latest; "
            "f6 scene enter; "
            "f7 scene seek 0.25; "
            "f10 scene seek 0.40; "
            "f12 freecam on; "
            "f14 move 2 -1 0.5 15; "
            "f18 freecam off; "
            "f20 scene play; "
            "f23 scene pause; "
            "f25 scene seek 0.85; "
            "f28 scene exit";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        {
            controller::Controller ctrl(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl.attach(g_host.api1));

            WarpScreen screen;
            unsigned createsAtEnter = 0;
            unsigned createsBeforeSecondSeek = 0;
            unsigned createsAfterSecondSeek = 0;
            unsigned freecamDeclined = 0;
            bool sawMissingInUi = false;
            bool inFreecam = false;
            for (int i = 0; i < 120; ++i) {
                const unsigned prevDeclined = g_host.preViewDeclinedCount;
                screen.present_frame();
                if (inFreecam && !g_host.hasLog("TEST freecam_off ")) {
                    freecamDeclined += (g_host.preViewDeclinedCount - prevDeclined);
                }
                if (!createsAtEnter && g_host.hasLog("TEST scene_enter ")) {
                    createsAtEnter = g_host.createCalls;
                }
                if (!createsBeforeSecondSeek && g_host.hasLog("TEST scene_seek ok f=7 ")) {
                    createsBeforeSecondSeek = g_host.createCalls;
                }
                if (!createsAfterSecondSeek && g_host.hasLog("TEST scene_seek ok f=10 ")) {
                    createsAfterSecondSeek = g_host.createCalls;
                }
                if (g_host.hasLog("TEST freecam_on ") && !g_host.hasLog("TEST freecam_off ")) {
                    inFreecam = true;
                }
                if (mods->lastSnap.sceneReplayActive && mods->lastSnap.scenePuppetsFailed == 2) {
                    sawMissingInUi = true;
                }
                if (g_host.hasLog("TEST scene_exit ")) break;
            }

            // 1. Enter succeeded with active lease, budget=18, stagger<=4 on first frame!
            const auto enterLine = g_host.findLog("TEST scene_enter ok");
            assert(!enterLine.empty());
            assert(enterLine.find("lease=0 ") == std::string::npos);
            assert(enterLine.find("active=1") != std::string::npos);
            assert(enterLine.find("puppets_total=18") != std::string::npos);
            assert(createsAtEnter > 0 && createsAtEnter <= 4);

            // 2. First seek waited for puppets_ready, kept lease despite 2 failed puppets!
            const auto seek1Line = g_host.findLog("TEST scene_seek ok f=7 ");
            assert(!seek1Line.empty());
            assert(seek1Line.find("waited_frames=0 ") == std::string::npos); // actually waited!
            assert(seek1Line.find("timed_out=0") != std::string::npos);
            assert(seek1Line.find("puppets_total=18") != std::string::npos);
            assert(seek1Line.find("puppets_ready=16") != std::string::npos);
            assert(seek1Line.find("puppets_pending=0") != std::string::npos);
            assert(seek1Line.find("puppets_failed=2") != std::string::npos);
            assert(seek1Line.find("active=1") != std::string::npos);
            assert(sawMissingInUi);

            // 3. Second seek (t=0.40, same entities) reused all puppets without re-creating!
            const auto seek2Line = g_host.findLog("TEST scene_seek ok f=10 ");
            assert(!seek2Line.empty());
            assert(seek2Line.find("waited_frames=0") != std::string::npos);
            assert(createsAfterSecondSeek == createsBeforeSecondSeek);
            assert(g_host.createCalls == 18); // Exact budget total across entire clip!

            // 4. Freecam in 3D Replay published on 100% of frames (0 drops) and did not pause clock!
            assert(g_host.hasLog("TEST freecam_on ok"));
            assert(g_host.hasLog("TEST move ok"));
            assert(g_host.hasLog("TEST freecam_off ok"));
            assert(freecamDeclined == 0);
            assert(g_host.clockCalls == 0);

            // 5. scene play & pause succeeded with puppets ready and lease active!
            const auto playLine = g_host.findLog("TEST scene_play ok");
            assert(!playLine.empty());
            assert(playLine.find("playing=1") != std::string::npos);
            assert(playLine.find("puppets_ready=16") != std::string::npos);
            assert(playLine.find("puppets_pending=0") != std::string::npos);
            assert(g_host.hasLog("TEST scene_pause ok"));

            // 6. Seek to t=0.85 where 50 entities are absent: only player + player vehicle remain!
            const auto seek3Line = g_host.findLog("TEST scene_seek ok f=25 ");
            assert(!seek3Line.empty());
            assert(seek3Line.find("puppets_total=2") != std::string::npos);
            assert(seek3Line.find("puppets_ready=2") != std::string::npos);
            assert(seek3Line.find("puppets_failed=0") != std::string::npos);

            // 7. Clean exit: lease exited exactly once, 0 live puppets, cleaned=1!
            const auto exitLine = g_host.findLog("TEST scene_exit ok");
            assert(!exitLine.empty());
            assert(exitLine.find("cleaned=1") != std::string::npos);
            assert(exitLine.find("puppets_total=0") != std::string::npos);
            assert(g_host.exitCalls == 1);
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "ready-timeout") {
        // Verify scene_seek and scene_play wait for puppets_ready and fail cleanly with
        // timed_out=1 and a clear status message when host puppets stay stuck pending,
        // while keeping the lease active for clean exit.
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 10; ++i) {
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 50000ULL;
            tf.frame.generation = 100;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            auto& ped = tf.frame.characters.emplace().emplace_back();
            ped.handle = 1; ped.stable_id = 101; ped.model_hash = 0x101;
            ped.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
            ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}}, {float(i), 0.f, 0.f}};
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{500, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "Stuck-pending.vclip", clip, err));

        g_host.resetState();
        g_host.enforceRealHostRules = true;
        g_host.puppetsNeverReady = true;
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f2 editor on; f4 clip open_latest; f6 scene enter; f8 scene seek 0.2; f10 scene play; f12 scene exit");
        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        {
            controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            ctrl.set_scene_ready_timeout_ms(60); // 60 ms timeout for fast deterministic test
            assert(ctrl.attach(g_host.api1));

            WarpScreen screen;
            for (int i = 0; i < 120; ++i) {
                screen.present_frame();
                Sleep(6);
                if (g_host.hasLog("TEST scene_exit ")) break;
            }

            assert(g_host.hasLog("TEST scene_enter ok"));
            const auto seekFail = g_host.findLog("TEST scene_seek fail");
            assert(!seekFail.empty());
            assert(seekFail.find("timed_out=1") != std::string::npos);
            assert(seekFail.find("Timed out waiting for 3D Replay puppets") != std::string::npos);
            assert(seekFail.find("lease=0 ") == std::string::npos); // lease still kept!

            const auto playFail = g_host.findLog("TEST scene_play fail");
            assert(!playFail.empty());
            assert(playFail.find("timed_out=1") != std::string::npos);
            assert(playFail.find("playing=0") != std::string::npos);
            assert(playFail.find("Timed out waiting for 3D Replay puppets") != std::string::npos);

            const auto exitOk = g_host.findLog("TEST scene_exit ok");
            assert(!exitOk.empty());
            assert(exitOk.find("cleaned=1") != std::string::npos);
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "appearance-pinned") {
        // End-to-end integration test combining all Wave 3 features:
        // - ABI v4 (216 B, 128 B snapshot) with dual-bank bones + entity appearances + theatre isolation
        // - Record & save ETRK v3 -> reopen -> actor list -> actor pick -> marker3d add with bone=head
        //   and marker3d add targeting a distant vehicle beyond the nearest-8 budget -> scene enter ->
        //   scene seek -> verifies puppet_set_appearance called ONLY after ready, distant marker-targeted
        //   vehicle pinned inside budget, bone=head camera follows head height, and clean scene exit.
        g_host.resetState();
        g_host.enforceRealHostRules = true;
        g_host.defaultDelayPolls = 2;
        g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                         XIAOHU_SCENE_POSE_CAPTURE |
                                         XIAOHU_SCENE_PUPPET_PLAYBACK |
                                         XIAOHU_SCENE_POSE_OVERRIDE |
                                         XIAOHU_SCENE_WORLD_THEATRE |
                                         XIAOHU_SCENE_APPEARANCE |
                                         XIAOHU_SCENE_THEATRE_ISOLATION;
        const std::string script =
            "f2 record start; "
            "f14 record stop; "
            "f16 editor on; "
            "f18 clip open_latest; "
            "f20 actor list; "
            "f22 marker3d add 0.00 attach player bone=head pos=0,-1.2,0.15 blend=cut; "
            "f24 marker3d add 0.30 target 9012 pos=0,-4,2 blend=linear; "
            "f26 scene enter; "
            "f28 scene seek 0.05; "
            "f34 scene seek 0.35; "
            "f38 scene exit";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        {
            controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl.attach(g_host.api1));

            WarpScreen screen;
            constexpr uint32_t kM = 8;
            constexpr uint32_t kTotalBones = 2 * kM + 1;
            constexpr uint64_t kLayoutId = 0xB04E1A4000000008ULL;
            auto push_rich_scene = [&](uint64_t tick) {
                std::vector<XiaohuBoneQts> bones(kTotalBones);
                for (uint32_t i = 0; i < kTotalBones; ++i) {
                    bones[i].quat[3] = 1.0f;
                    bones[i].scale[0] = bones[i].scale[1] = bones[i].scale[2] = 1.0f;
                }
                bones[kM + 1 + 0].trans[2] = 0.92f;
                bones[kM + 1 + 1].trans[2] = 1.25f;
                bones[kM + 1 + 2].trans[2] = 1.75f; // Head
                bones[kM + 1 + 3].trans[0] = -0.40f; bones[kM + 1 + 3].trans[2] = 1.00f;
                bones[kM + 1 + 4].trans[0] = +0.40f; bones[kM + 1 + 4].trans[2] = 1.00f;

                std::vector<XiaohuEntitySample> ents;
                std::vector<uint64_t> layouts;
                std::vector<XiaohuEntityAppearance> apps;

                // Player at origin with bones + ped outfit
                XiaohuEntitySample player{};
                player.stable_id = 701; player.model_hash = 0x701ULL; player.kind = XIAOHU_ACTOR_PED;
                player.seat_or_slot = -3; player.bone_count = kTotalBones; player.bone_offset = 0;
                player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER | XIAOHU_ENTITY_HAS_OUTFIT;
                player.outfit_or_flags = 42;
                player.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {0.f, 0.f, 0.5f}};
                ents.push_back(player);
                layouts.push_back(kLayoutId);
                XiaohuEntityAppearance pApp{};
                pApp.appear_flags = XIAOHU_APPEAR_HAS_PED_OUTFIT;
                pApp.ped_outfit_id = 42;
                apps.push_back(pApp);

                // 12 vehicles at 5..60 m; vehicle #12 (stable_id=9012, model=0x9012, 60 m away)
                // is BEYOND nearest-8 budget, and carries custom paint + dirt + open door + tyre burst!
                for (int v = 1; v <= 12; ++v) {
                    XiaohuEntitySample veh{};
                    veh.stable_id = uint64_t(9000 + v);
                    veh.model_hash = uint64_t(0x9000 + v);
                    veh.kind = XIAOHU_ACTOR_VEHICLE;
                    veh.seat_or_slot = -3;
                    veh.transform = {{{1,0,0},{0,1,0},{0,0,1}}, {float(v * 5), 0.f, 0.f}};
                    ents.push_back(veh);
                    layouts.push_back(0);
                    XiaohuEntityAppearance vApp{};
                    if (v == 12) {
                        vApp.appear_flags = XIAOHU_APPEAR_HAS_PAINT | XIAOHU_APPEAR_HAS_DIRT |
                                            XIAOHU_APPEAR_HAS_DOORS | XIAOHU_APPEAR_HAS_LIGHTS |
                                            XIAOHU_APPEAR_HAS_TYRES;
                        vApp.primary_color = 27;
                        vApp.secondary_color = 54;
                        vApp.lights_byte = 0x03;
                        vApp.door_present_mask = 0x01;
                        vApp.custom_color_rgba = 0xFFAABBCCu;
                        vApp.dirt_level = 0.55f;
                        vApp.door_open_ratios[0] = 0.75f;
                        vApp.tyre_burst_flags = 0x02;
                    }
                    apps.push_back(vApp);
                }

                XiaohuSceneSnapshot snap{};
                snap.size = sizeof(XiaohuSceneSnapshot);
                snap.flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                             XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS | XIAOHU_SNAPSHOT_HAS_APPEARANCE;
                snap.session_epoch = g_host.epoch.load();
                snap.tick_id = tick;
                snap.timestamp_ns = (screen.frameIndex + 1) * screen.stepNs;
                snap.entity_count = static_cast<uint32_t>(ents.size());
                snap.entities = ents.data();
                snap.bone_count = kTotalBones;
                snap.bones = bones.data();
                snap.entity_bone_layouts = layouts.data();
                snap.appearance_count = static_cast<uint32_t>(apps.size());
                snap.appearances = apps.data();
                g_host.sceneCaptureCb(&snap);
            };

            float headCamZ = 0.f;
            for (int f = 0; f < 100; ++f) {
                push_rich_scene(uint64_t(f + 1));
                screen.present_frame();
                if (headCamZ == 0.f && g_host.hasLog("TEST scene_seek ok f=28 ")) {
                    headCamZ = g_host.lastPublishedView.position[2];
                }
                if (g_host.hasLog("TEST scene_exit ")) break;
            }

            assert(g_host.hasLog("TEST scene_enter ok"));
            assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_SUPPRESS_SPAWNS) != 0);
            assert((g_host.lastTheatreFlags & XIAOHU_THEATRE_FREEZE_AMBIENT) != 0);
            assert(g_host.hasLog("TEST scene_seek ok f=28 "));
            assert(g_host.hasLog("TEST scene_seek ok f=34 "));
            // Camera attached to player's Head bone (~0.5 root + 1.75 head + 0.15 offset = ~2.4 m)!
            assert(headCamZ > 2.15f && headCamZ < 2.65f);

            // Verify distant marker-targeted vehicle 9012 (model 0x900c) was pinned inside the budget
            // AND had its appearance applied ONLY AFTER ready!
            bool sawPlayerOutfit = false;
            bool sawDistantVehApp = false;
            for (const auto& ac : g_host.appearanceCalls) {
                assert(ac.statusAtCall == 1);
                const auto pit = g_host.puppets.find(ac.puppet);
                assert(pit != g_host.puppets.end());
                if (pit->second.desc.model_hash == 0x701ULL && ac.app.ped_outfit_id == 42)
                    sawPlayerOutfit = true;
                if (pit->second.desc.model_hash == 0x900cULL &&
                    ac.app.primary_color == 27 &&
                    ac.app.custom_color_rgba == 0xFFAABBCCu &&
                    ac.app.tyre_burst_flags == 0x02)
                    sawDistantVehApp = true;
            }
            assert(sawPlayerOutfit);
            assert(sawDistantVehApp);
            assert(g_host.hasLog("TEST scene_exit ok"));
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "large-coords-camera") {
        // Regression test for Faults 1 & 4:
        // Recorded scene at large world coordinates (~(-2395, -5664, 4.7)) with attach(bone=head),
        // orbit, and target(pos=0,-4,2) markers plus a despawning actor gap and 3D Replay freecam.
        // Asserts:
        //   1. Camera NEVER approaches within 100 m of world origin (0,0,0) across any seek/play/freecam.
        //   2. Missing/despawned target holds last valid pose (never origin) and logs a warning.
        //   3. First applied transform per ready puppet is logged in exact world coordinates.
        g_host.resetState();
        g_host.enforceRealHostRules = true;
        g_host.defaultDelayPolls = 1;
        g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                         XIAOHU_SCENE_POSE_CAPTURE |
                                         XIAOHU_SCENE_PUPPET_PLAYBACK |
                                         XIAOHU_SCENE_POSE_OVERRIDE |
                                         XIAOHU_SCENE_WORLD_THEATRE |
                                         XIAOHU_SCENE_APPEARANCE |
                                         XIAOHU_SCENE_THEATRE_ISOLATION;

        const std::string script =
            "f2 editor on; "
            "f4 clip open_latest; "
            "f6 actor list; "
            "f8 actor pick player; "
            "f10 marker3d add 0.00 attach player bone=head pos=0,-1.2,0.15 blend=linear speed=100; "
            "f12 marker3d add 0.30 orbit player yaw=35 dist=4.5 blend=ease speed=100; "
            "f14 marker3d add 0.60 target picked pos=0,-4,2 blend=dolly speed=100; "
            "f16 marker3d add 0.90 orbit 8802 yaw=20 dist=4.0 blend=linear speed=100; "
            "f18 scene enter; "
            "f20 scene seek 0.15; "
            "f24 scene seek 0.45; "
            "f28 scene seek 0.60; "
            "f32 scene seek 0.90; "
            "f36 freecam on; "
            "f38 move 1.5 -1.0 0.5 10; "
            "f42 freecam off; "
            "f44 scene exit";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        // Build ETRK v3 clip at large world coordinates (-2395.5, -5664.25, 4.7).
        constexpr uint32_t kM = 8;
        constexpr uint32_t kTotalBones = 2 * kM + 1;
        constexpr uint64_t kLayoutId = 0xB04E1A4000000008ULL;
        std::vector<tracks::TimedFrame> frames;
        for (int i = 0; i < 30; ++i) {
            const float t = float(i) * 0.04f; // 0.00 .. 1.16 s
            tracks::TimedFrame tf{};
            tf.time_us = uint64_t(i) * 40000ULL;
            tf.frame.generation = 777;
            tf.frame.tick_id = uint64_t(i + 1);
            tf.frame.has_v2_scene = true;
            tf.frame.scene_flags = XIAOHU_SNAPSHOT_HAS_BONES_LOCAL | XIAOHU_SNAPSHOT_HAS_BONES_ACCUM |
                                   XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
            tf.frame.camera = replay_editor::camera::Pose{
                {1.f, 0.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, -1.f, 0.f},
                {-2395.5f + t, -5668.25f, 6.2f}, 60.f};

            auto& chars = tf.frame.characters.emplace();
            tracks::Character player{};
            player.handle = 1;
            player.stable_id = 8801;
            player.model_hash = 0x8801ULL;
            player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
            player.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}},
                                                 {-2395.5f + t, -5664.25f, 4.7f}};
            player.bone_layout_id = kLayoutId;
            player.qts_bones.resize(kTotalBones);
            for (auto& b : player.qts_bones) { b.quat[3] = 1.f; b.scale = {1.f, 1.f, 1.f}; }
            player.qts_bones[kM + 1 + 0].trans[2] = 0.92f;
            player.qts_bones[kM + 1 + 1].trans[2] = 1.25f;
            player.qts_bones[kM + 1 + 2].trans[2] = 1.75f; // Head
            chars.push_back(std::move(player));

            // Second actor 8802 only alive for t <= 0.48 s (despawns before 0.90 s marker!).
            if (i <= 12) {
                tracks::Character ped{};
                ped.handle = 2;
                ped.stable_id = 8802;
                ped.model_hash = 0x8802ULL;
                ped.transform = tracks::Transform{{{{1,0,0},{0,1,0},{0,0,1}}},
                                                  {-2390.0f, -5660.0f, 4.7f}};
                chars.push_back(std::move(ped));
            }
            tf.frame.vehicles.emplace();
            tf.frame.props.emplace();
            frames.push_back(std::move(tf));
        }
        format::Track etrk;
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track(frames, etrk, assets));
        format::Clip clip{1160, {etrk}, assets};
        std::string err;
        assert(format::save(root / "clips" / "LargeCoords.vclip", clip, err));

        auto mods = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        {
            controller::Controller ctrl(std::move(mods), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl.attach(g_host.api1));

            WarpScreen screen;
            double minDistFromOrigin = 1e9;
            unsigned publishedCount = 0;
            for (int i = 0; i < 120; ++i) {
                screen.present_frame();
                if (g_host.hasLog("TEST scene_enter ok") && !g_host.hasLog("TEST scene_exit ")) {
                    const auto& v = g_host.lastPublishedView;
                    const double dOrigin = std::sqrt(
                        double(v.position[0]) * v.position[0] +
                        double(v.position[1]) * v.position[1] +
                        double(v.position[2]) * v.position[2]);
                    if (g_host.preViewAppliedCount > 0 && dOrigin > 0.001) {
                        minDistFromOrigin = std::min(minDistFromOrigin, dOrigin);
                        ++publishedCount;
                    }
                    // Every published 3D Replay camera view must stay far from origin (> 100 m)!
                    assert(dOrigin > 100.0);
                    // And must stay within 50 m of the recorded parking lot scene (-2395.5, -5664.25, 4.7)!
                    const double dScene = std::sqrt(
                        double(v.position[0] + 2395.5f) * (v.position[0] + 2395.5f) +
                        double(v.position[1] + 5664.25f) * (v.position[1] + 5664.25f) +
                        double(v.position[2] - 4.7f) * (v.position[2] - 4.7f));
                    assert(dScene < 50.0);
                }
                if (g_host.hasLog("TEST scene_exit ")) break;
            }
            assert(publishedCount >= 20);
            assert(minDistFromOrigin > 6000.0);
            assert(g_host.hasLog("TEST scene_seek ok f=20 "));
            assert(g_host.hasLog("TEST scene_seek ok f=24 "));
            assert(g_host.hasLog("TEST scene_seek ok f=28 "));
            assert(g_host.hasLog("TEST scene_seek ok f=32 "));
            assert(g_host.hasLog("TEST freecam_on ok"));
            assert(g_host.hasLog("TEST freecam_off ok"));
            assert(g_host.hasLog("TEST scene_exit ok"));
            // Missing target (actor 8802 absent at 0.90 s) logged a warning instead of jumping to origin!
            assert(g_host.hasLog("ReplayEditor camera warning:"));
            // First applied puppet transform logged in exact world-space coordinates!
            const auto applyLog = g_host.findLog("ReplayEditor scene puppet first_apply");
            assert(!applyLog.empty());
            assert(applyLog.find("pos=-2395.") != std::string::npos);
            assert(applyLog.find(",-5664.") != std::string::npos);
        }
    } else if (mode == "default-codec-exports") {
        // Regression test for Fault 3:
        // Verify BOTH 3D scene export AND mixed 3D + picture project export succeed and produce
        // non-empty .mkv files when exportDefaults.codec is left at its production default
        // (Codec::H264Nvenc / .mp4, WITHOUT overriding exportDefaults.codec = Codec::Ffv1).
        g_host.resetState();
        const std::string script =
            "f2 record start; "
            "f12 record stop; "
            "f20 editor on; "
            "f22 clip open_latest; "
            "f24 scene enter; "
            "f26 scene seek 0.05; "
            "f28 scene export; "
            "f30 export wait; "
            "f32 scene exit; "
            "f34 project new; "
            "f36 project append_latest; "
            "f38 segment mode 0 3d; "
            "f40 project save; "
            "f56 export project; "
            "f58 export wait";
        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", script.c_str());

        struct ObservingModules : controller::RecordingModules {
            using RecordingModules::RecordingModules;
            replay_editor::ui::Snapshot lastSnap;
            void snapshot(replay_editor::ui::Snapshot& s) override {
                RecordingModules::snapshot(s);
                lastSnap = s;
            }
        };
        auto owned = std::make_unique<ObservingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        auto* mods = owned.get();
        mods->exportDefaults.ffmpeg = ffmpegPath;
        mods->exportDefaults.fpsNumerator = 10;
        mods->exportDefaults.fpsDenominator = 1;
        // Intentionally leave codec at production default (H264Nvenc, matching loadSettings() codec=0)!
        assert(mods->exportDefaults.codec == exporting::Codec::H264Nvenc);

        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));

            WarpScreen screen;
            bool clipBCreated = false;
            bool clipBAppended = false;
            for (int i = 0; i < 240; ++i) {
                screen.push_snapshot(uint64_t(i + 1), float(i) * 0.4f);
                screen.present_frame();
                if (!clipBCreated && g_host.hasLog("TEST project_save ok")) {
                    fs::path clipAPath;
                    for (const auto& entry : fs::directory_iterator(root / "clips")) {
                        if (entry.path().extension() == L".vclip") { clipAPath = entry.path(); break; }
                    }
                    assert(!clipAPath.empty());
                    format::Clip clipA;
                    std::string err;
                    assert(format::load(clipAPath, clipA, err));
                    format::Clip clipB;
                    clipB.duration_ms = clipA.duration_ms;
                    for (const auto& tr : clipA.tracks) {
                        if (tr.tag == tracks::scene_track_tag || tr.tag == format::fourcc('S','N','A','P')) continue;
                        clipB.tracks.push_back(tr);
                    }
                    assert(format::save(root / "clips" / "PictureOnly-DefaultCodec.vclip", clipB, err));
                    clipBCreated = true;
                    ctrl->submit({replay_editor::ui::Action::refreshMovies});
                }
                if (clipBCreated && !clipBAppended && mods->lastSnap.activeProject) {
                    for (const auto& c : mods->lastSnap.clips) {
                        if (c.name == "PictureOnly-DefaultCodec.vclip") {
                            replay_editor::ui::Command app{replay_editor::ui::Action::appendSegment};
                            app.project = mods->lastSnap.activeProject;
                            app.clip = c.id;
                            ctrl->submit(app);
                            clipBAppended = true;
                            break;
                        }
                    }
                }
                if (g_host.hasLog("TEST export_wait ok f=58 ") || g_host.hasLog("TEST export_wait fail")) break;
            }

            assert(clipBCreated && clipBAppended);
            assert(!g_host.hasLog("Check audio, output extension"));
            assert(g_host.hasLog("TEST scene_export ok"));
            const auto sceneDone = g_host.findLog("TEST export_wait ok f=30 ");
            assert(!sceneDone.empty());
            assert(sceneDone.find("exists=1") != std::string::npos);
            assert(sceneDone.find("bytes=0 ") == std::string::npos);
            assert(sceneDone.find(".mp4") != std::string::npos);

            assert(g_host.hasLog("TEST export_project ok"));
            const auto mixedDone = g_host.findLog("TEST export_wait ok f=58 ");
            assert(!mixedDone.empty());
            assert(mixedDone.find("exists=1") != std::string::npos);
            assert(mixedDone.find("bytes=0 ") == std::string::npos);
            assert(mixedDone.find(".mp4") != std::string::npos);
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "codecs-filters-still") {
        const fs::path ffprobePath = argc >= 4 ? fs::u8path(argv[3])
            : (ffmpegPath.parent_path() / L"ffprobe.exe");
        run_codecs_filters_still(root, ffmpegPath, ffprobePath);
    } else if (mode == "live-settings-editing") {
        const fs::path langSrc = argc >= 4 ? fs::u8path(argv[3]) : fs::path();
        run_live_settings_editing(root, langSrc);
    } else if (mode == "first-use") {
        run_first_use(root, ffmpegPath);
    } else if (mode == "scene-lost") {
        run_scene_lost(root);
    } else if (mode == "anything") {
        const int failed = run_anything(root, ffmpegPath, argc >= 4 ? unsigned(std::atoi(argv[3])) : 1u, argc >= 5 ? std::atoi(argv[4]) : 12);
        if (failed) return failed;
    } else if (mode == "ultrawide-export") {
        const fs::path ffprobePath = argc >= 4 ? fs::u8path(argv[3])
            : (ffmpegPath.parent_path() / L"ffprobe.exe");
        run_ultrawide_export_regression(root, ffmpegPath, ffprobePath);
    } else if (mode == "paint-crowd-props") {
        // Wave 4 end-to-end: 152 B snapshot with VehiclePaintExt + VehicleWheelState + vehicle bones
        // + parked vehicles + props -> ETK4 clip -> scene enter/seek applies puppet_set_vehicle_paint
        // after ready, poses vehicle bones, spawns parked cars while keeping ACTOR_PROP out of puppet_create
        // (realistic host rules: ACTOR_PROP refused by puppet_create, props captured in ETK4/actor list),
        // and verifies settings_set up to host cap 128!
        g_host.resetState();
        g_host.enforceRealHostRules = true;
        g_host.api4.scene_capabilities = XIAOHU_SCENE_ENTITY_CAPTURE |
                                         XIAOHU_SCENE_POSE_CAPTURE |
                                         XIAOHU_SCENE_PUPPET_PLAYBACK |
                                         XIAOHU_SCENE_POSE_OVERRIDE |
                                         XIAOHU_SCENE_WORLD_THEATRE |
                                         XIAOHU_SCENE_APPEARANCE |
                                         XIAOHU_SCENE_THEATRE_ISOLATION |
                                         XIAOHU_SCENE_VEHICLE_PAINT_EXT |
                                         XIAOHU_SCENE_CROWDS_AND_PROPS;
        g_host.defaultDelayPolls = 1;

        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f4 record start; f12 record stop; f15 editor on; f17 clip open_latest; f18 actor list; "
            "f19 settings set scene_max_peds 48; f20 settings set scene_max_props 16; f21 settings readback; "
            "f23 scene enter; f28 scene seek 0.20; f32 scene exit; f34 editor off");
        auto owned = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        owned->exportDefaults.ffmpeg = ffmpegPath;
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            ctrl->loadSettings(root / "ReplayEditor.dll");
            assert(ctrl->attach(g_host.api1));
            assert(g_host.captureMaxPose == 48);

            WarpScreen screen;
            for (int i = 0; i < 65; ++i) {
                if (g_host.sceneCaptureCb) {
                    std::vector<XiaohuEntitySample> ents(5);
                    std::vector<XiaohuEntityAppearance> apps(5);
                    std::vector<XiaohuVehiclePaintExt> paints(5);
                    std::vector<XiaohuVehicleWheelState> wheels(5);
                    std::vector<XiaohuBoneQts> bones(3);
                    for (auto& b : bones) { b.quat[3] = 1.0f; b.scale[0] = b.scale[1] = b.scale[2] = 1.0f; }

                    // 0: player seated in pickup 8001
                    ents[0].stable_id = 7001; ents[0].model_hash = 0x1001; ents[0].kind = XIAOHU_ACTOR_PED;
                    ents[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER; ents[0].parent_id = 8001; ents[0].seat_or_slot = -1;
                    ents[0].transform.axes[0][0] = ents[0].transform.axes[1][1] = ents[0].transform.axes[2][2] = 1.0f;
                    ents[0].transform.pos[0] = float(i) * 0.25f;
                    // 1: player pickup with lossless navy paint ext + wheel steer/spin + 3 vehicle bones
                    ents[1].stable_id = 8001; ents[1].model_hash = 0x2001; ents[1].kind = XIAOHU_ACTOR_VEHICLE;
                    ents[1].bone_offset = 0; ents[1].bone_count = 3;
                    ents[1].transform.axes[0][0] = ents[1].transform.axes[1][1] = ents[1].transform.axes[2][2] = 1.0f;
                    ents[1].transform.pos[0] = float(i) * 0.25f;
                    apps[1].appear_flags = XIAOHU_APPEAR_HAS_DIRT; apps[1].dirt_level = 0.15f;
                    paints[1].paint_flags = XIAOHU_PAINT_EXT_HAS_PALETTE | XIAOHU_PAINT_EXT_HAS_SEED | XIAOHU_PAINT_EXT_HAS_MODS;
                    paints[1].color_combo_idx = 3; paints[1].paint_byte0 = 9; paints[1].entity_seed = 0x1337;
                    paints[1].palette_row_idx = 14; paints[1].mod_count = 1; paints[1].mod_hashes[0] = 0xCAFEBABEu;
                    wheels[1].wheel_count = 4; wheels[1].wheel_flags = XIAOHU_WHEEL_HAS_STEER | XIAOHU_WHEEL_HAS_SPIN;
                    wheels[1].steer_rad[0] = 0.18f; wheels[1].spin_rad[0] = float(i) * 0.2f; wheels[1].angular_vel = 4.0f;
                    // 2: parked unoccupied vehicle
                    ents[2].stable_id = 8002; ents[2].model_hash = 0x2002; ents[2].kind = XIAOHU_ACTOR_VEHICLE;
                    ents[2].transform.axes[0][0] = ents[2].transform.axes[1][1] = ents[2].transform.axes[2][2] = 1.0f;
                    ents[2].transform.pos[0] = 5.0f;
                    paints[2].paint_flags = XIAOHU_PAINT_EXT_HAS_PALETTE; paints[2].color_combo_idx = 8;
                    // 3: nearby prop
                    ents[3].stable_id = 9001; ents[3].model_hash = 0x3001; ents[3].kind = XIAOHU_ACTOR_PROP;
                    ents[3].transform.axes[0][0] = ents[3].transform.axes[1][1] = ents[3].transform.axes[2][2] = 1.0f;
                    ents[3].transform.pos[0] = 3.0f;
                    // 4: nearby ped
                    ents[4].stable_id = 7002; ents[4].model_hash = 0x1002; ents[4].kind = XIAOHU_ACTOR_PED;
                    ents[4].transform.axes[0][0] = ents[4].transform.axes[1][1] = ents[4].transform.axes[2][2] = 1.0f;
                    ents[4].transform.pos[0] = 4.0f;

                    XiaohuSceneSnapshot snap{};
                    snap.size = sizeof(XiaohuSceneSnapshot);
                    snap.flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_APPEARANCE |
                                 XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT | XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS;
                    snap.session_epoch = g_host.epoch.load();
                    snap.tick_id = uint64_t(i + 1);
                    snap.timestamp_ns = (screen.frameIndex + 1) * screen.stepNs;
                    snap.entity_count = static_cast<uint32_t>(ents.size());
                    snap.entities = ents.data();
                    snap.bone_count = static_cast<uint32_t>(bones.size());
                    snap.bones = bones.data();
                    snap.appearance_count = static_cast<uint32_t>(apps.size());
                    snap.appearances = apps.data();
                    snap.vehicle_paints = paints.data();
                    snap.vehicle_wheels = wheels.data();
                    snap.capture_cost_us = 280;
                    snap.prop_count = 1;
                    snap.parked_vehicle_count = 1;
                    g_host.sceneCaptureCb(&snap);
                }
                screen.present_frame();
                if (g_host.hasLog("TEST editor_off ok")) break;
            }
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(g_host.hasLog("TEST scene_seek ok"));
            assert(g_host.hasLog("TEST scene_exit ok"));
            const auto rb = g_host.findLog("TEST settings_readback ok");
            assert(rb.find("scene_max_peds=48") != std::string::npos);
            assert(rb.find("scene_max_props=16") != std::string::npos);
            // Verify puppet_set_vehicle_paint was called ONLY after status==1 with exact pickup paint ext!
            assert(g_host.paintExtCalls.size() >= 2);
            bool sawPickup = false;
            for (const auto& pc : g_host.paintExtCalls) {
                assert(pc.statusAtCall == 1);
                if (pc.paint.color_combo_idx == 3 && pc.paint.palette_row_idx == 14 &&
                    pc.paint.mod_count == 1 && pc.paint.mod_hashes[0] == 0xCAFEBABEu)
                    sawPickup = true;
            }
            assert(sawPickup);
            // Verify parked vehicle (0x2002) was created, prop (9001) was captured in ETK4/actor list,
            // and ZERO ACTOR_PROP puppet_create calls or failures occurred!
            const auto actorLog = g_host.findLog("TEST actor_list ok");
            assert(actorLog.find("prop:9001:0x3001") != std::string::npos);
            const auto seekLog = g_host.findLog("TEST scene_seek ok");
            assert(seekLog.find("puppets_failed=0") != std::string::npos);
            assert(g_host.propCreateAttempts == 0);
            bool sawParked = false, sawProp = false;
            for (const auto& kv : g_host.puppets) {
                if (kv.second.desc.kind == XIAOHU_ACTOR_VEHICLE && kv.second.desc.model_hash == 0x2002) sawParked = true;
                if (kv.second.desc.kind == XIAOHU_ACTOR_PROP && kv.second.desc.model_hash == 0x3001) sawProp = true;
            }
            assert(sawParked && !sawProp);
            // Verify vehicle bones posed via scene_apply_frame!
            bool sawVehBones = false;
            for (const auto& af : g_host.applied) {
                for (size_t k = 0; k < af.poses.size(); ++k) {
                    if (af.poses[k].bone_count == 3) sawVehBones = true;
                }
            }
            assert(sawVehBones);
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else if (mode == "compat-v2-v3") {
        // Verify Controller cleanly opens and replays legacy ETK2 (v2) and ETK3 (v3) clips on a Wave 4 host!
        g_host.resetState();
        fs::create_directories(root / "clips");
        tracks::Frame f{};
        f.generation = 77; f.tick_id = 1; f.has_v2_scene = true;
        tracks::Character player{};
        player.handle = 1; player.stable_id = 5001; player.model_hash = 0x1001;
        player.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        player.transform.axes = {{{1,0,0},{0,1,0},{0,0,1}}};
        player.transform.position = {10.f, 20.f, 1.f};
        f.characters.emplace().push_back(player);
        std::vector<tracks::TimedFrame> seq{{0, f}, {500000, f}};
        format::Track trk3{};
        std::vector<format::AssetEntry> assets;
        assert(tracks::build_scene_track_v3(seq, trk3, assets));
        format::Clip clip{};
        clip.duration_ms = 500;
        clip.tracks.push_back(trk3);
        clip.assets = assets;
        std::string err;
        assert(format::save(root / "clips" / "LegacyV3.vclip", clip, err));

        SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",
            "f3 editor on; f5 clip open_latest; f7 scene enter; f10 scene seek 0.25; f13 scene exit; f15 editor off");
        auto owned = std::make_unique<controller::RecordingModules>(root / "clips", xiaohu_local_recording_epoch_v1);
        owned->exportDefaults.ffmpeg = ffmpegPath;
        {
            auto ctrl = std::make_unique<controller::Controller>(std::move(owned), xiaohu_local_recording_epoch_v1, root);
            assert(ctrl->attach(g_host.api1));
            WarpScreen screen;
            for (int i = 0; i < 35; ++i) {
                screen.present_frame();
                if (g_host.hasLog("TEST editor_off ok")) break;
            }
            assert(g_host.hasLog("TEST clip_open_latest ok"));
            assert(g_host.hasLog("TEST scene_enter ok"));
            assert(g_host.hasLog("TEST scene_seek ok"));
            assert(g_host.hasLog("TEST scene_exit ok"));
            assert(g_host.activeLease == 0 && g_host.livePuppets() == 0);
        }
    } else {
        assert(false && "unknown mode");
    }

    SetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", nullptr);
    fs::remove_all(root);
    std::cout << "v4 scene controller test (" << mode << ") passed\n";
    return 0;
}
