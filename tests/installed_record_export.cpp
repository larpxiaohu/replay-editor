// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
#include "xiaohu_mod_api.h"
#include "xiaohu_present_v2.h"
extern "C" __declspec(dllexport) int32_t xiaohu_on_present_v2(XiaohuPresentCallbackV2);
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();
#include "xiaohu_mod_api_v3.h"
#include "xiaohu_main_view.h"
#include "replay/marker_format.hpp"
#include <chrono>
#include <algorithm>
#include "replay_editor/camera.hpp"
#include <cstring>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cassert>
#include <atomic>
#include <filesystem>
#include <iostream>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace {
XiaohuModApi api{};
XiaohuPresentCallbackV2 present;
XiaohuInputCallback input;
XiaohuModApiV2 apiV2{};
XiaohuRetiredCallback retired;
XiaohuModApiV3 apiV3{};
std::atomic<XiaohuPreViewCallback> freezeView{};
std::atomic<bool> paused{};
unsigned pauses{}, releases{};
bool frozenMovie{};
XiaohuViewPose nativeView() { return {{1,0,0},{0,0,1},{0,-1,0},{0,0,0},60}; }
HANDLE ready;
std::atomic<XiaohuMainViewCallback> view_cb{};
void* view_user;
uint64_t serial{};
struct Screen {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    Screen() {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
        assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
        assert(SUCCEEDED(D3D12CreateDevice(warp.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device))));
        D3D12_COMMAND_QUEUE_DESC q{};
        assert(SUCCEEDED(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue))));
        assert(SUCCEEDED(device->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&alloc))));
        assert(SUCCEEDED(device->CreateCommandList(0,q.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&list))));
        D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Width=640; desc.Height=480;
        desc.MipLevels=desc.DepthOrArraySize=desc.SampleDesc.Count=1;
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        assert(SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_PRESENT,nullptr,IID_PPV_ARGS(&target))));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors=1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&rtv))));
        device->CreateRenderTargetView(target.Get(),nullptr,rtv->GetCPUDescriptorHandleForHeapStart());
        assert(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence))));
    }
    void frame(bool liveBlue=false) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={target.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&b);
        auto pose=nativeView();
        const auto camera=freezeView.load();
        const bool applied=camera && camera(serial+1,&pose);
        const float green=applied && frozenMovie ? std::clamp(pose.position[0],0.f,1.f) : 0;
        const float color[]{liveBlue?0.f:1.f,green,liveBlue?1.f:0.f,1};
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(),color,0,nullptr);
        std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
        list->ResourceBarrier(1,&b);
        ++serial;
        XiaohuPresent p{device.Get(),queue.Get(),target.Get(),list.Get(),640,480,
            DXGI_FORMAT_R8G8B8A8_UNORM,0,serial,serial*125000000};
        XiaohuPresentV2 frame{sizeof(XiaohuPresentV2),p,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
        // A pipelined renderer can prepare another view before presenting this one.
        if (frozenMovie && paused && camera) {
            auto ahead=nativeView();
            camera(serial+1,&ahead);
        }
        present(&frame);
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1,lists);
        assert(SUCCEEDED(queue->Signal(fence.Get(),serial)));
        assert(SUCCEEDED(fence->SetEventOnCompletion(serial,nullptr)));
        retired(serial,1);
        assert(SUCCEEDED(alloc->Reset()));
        assert(SUCCEEDED(list->Reset(alloc.Get(),nullptr)));
        Sleep(8);
    }
    void pad(unsigned buttons) {
        XiaohuPad pad{}; pad.buttons=buttons;
        XiaohuInput e{2,0,0,0,0,&pad};
        assert(input(&e));
        frame(true); frame(true);
    }
    void tap(unsigned buttons) { pad(buttons); pad(0); }
};
int key(unsigned vk,bool down) {
    XiaohuInput e{1,UINT(down?WM_KEYDOWN:WM_KEYUP),0,vk};
    return input(&e);
}
fs::path find(const fs::path& dir,const wchar_t* extension) {
    if (fs::exists(dir)) for (const auto& f : fs::directory_iterator(dir))
        if (f.path().extension()==extension) return f.path();
    return {};
}
}
extern "C" __declspec(dllexport) int32_t xiaohu_on_main_view_v1(XiaohuMainViewCallback cb,void* user) {
    view_user=user; view_cb.store(cb);
    return 1;
}
extern "C" __declspec(dllexport) int32_t xiaohu_on_present_v2(XiaohuPresentCallbackV2 cb) {
    present=cb;
    return 1;
}
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t v) {
    return v==1 ? &api : v==2 ? &apiV2.prefix : v==3 ? &apiV3.prefix.prefix : nullptr;
}
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() { return 1; }

int wmain(int argc,wchar_t** argv) {
    assert(argc==3 || argc==4);
    frozenMovie=argc==4;
    fs::path root=fs::absolute(argv[2]);
    assert(SetEnvironmentVariableW(L"LOCALAPPDATA",root.c_str()));
    fs::create_directories(root);
    ready=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    api.size=sizeof(api); api.version=1;
    api.on_present=[](XiaohuPresentCallback){return 0;};
    api.on_input=[](XiaohuInputCallback cb){input=cb;return 1;};
    apiV2.prefix.size=sizeof(apiV2); apiV2.prefix.version=2;
    apiV2.on_retired=[](XiaohuRetiredCallback cb){retired=cb;return 1;};
    api.set_clock=[](uint32_t mode,float) {
        if (mode==1) { assert(!paused.exchange(true)); ++pauses; return 1; }
        assert(mode==0 && paused.exchange(false)); ++releases; return 1;
    };
    apiV3.prefix.prefix={};
    apiV3.prefix.prefix.size=sizeof(apiV3);
    apiV3.prefix.prefix.version=3;
    if (frozenMovie) apiV3.on_pre_view=[](XiaohuPreViewCallback cb){freezeView=cb; return 1;};
    api.on_audio=[](XiaohuAudioCallback){SetEvent(ready);return 1;};
    assert(LoadLibraryW(argv[1]) && WaitForSingleObject(ready,10000)==WAIT_OBJECT_0);
    Screen screen;
    for (int i=0;i<24;++i) screen.frame();
    auto renderPose=[](XiaohuViewPose& sample){
        if (auto camera=freezeView.load()) return camera(serial+1,&sample);
        XiaohuMainView view{sizeof(XiaohuMainView),{},{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{0,0,0,1}},
            {1000,.1f,60,1.77f},.016f};
        std::memcpy(view.title_sha256,replay_editor::camera::title_hash.data(),64);
        assert(view_cb.load());
        const int applied=view_cb.load()(&view,view_user);
        if (applied) std::copy_n(view.matrix[3],3,sample.position);
        return applied;
    };
    auto view=nativeView();
    assert(!renderPose(view));
    key(VK_F11,true); key(VK_F11,false); screen.frame();
    if (frozenMovie) {
        assert(paused && pauses==1 && key('W',true));
        screen.frame(); screen.frame();
        auto live=nativeView();
        assert(renderPose(live) && live.position[1]>0);
        key(VK_F11,true); key(VK_F11,false); screen.frame();
        auto restored=nativeView();
        auto expected=restored;
        assert(!paused && releases==1 && !renderPose(restored));
        assert(!memcmp(&restored,&expected,sizeof(restored)));
        assert(key('W',false)); // Matched release of captured key.
    } else {
        assert(!paused && !pauses && !renderPose(view));
    }
    assert(!key('X',true) && !key('X',false));
    key(VK_SHIFT,true); key(VK_F4,true); key(VK_F4,false); key(VK_SHIFT,false);
    auto file=root/L"ReplayEditor"/L"clips";
    const auto deadline=GetTickCount64()+10000;
    while (find(file,L".vclip").empty() && GetTickCount64()<deadline) screen.frame();
    assert(!find(file,L".vclip").empty());
    // A linear camera path makes the installed editor's playhead observable
    // through the host's main-view callback (one metre per clip second).
    namespace fmt = replay::format;
    namespace ui = replay_editor::ui;
    const auto clipFile = find(file,L".vclip");
    fmt::Clip clip;
    std::string error;
    assert(fmt::load(clipFile,clip,error));
    ui::Marker start, end;
    start.id=1; end.id=2;
    start.camera=end.camera=ui::Camera::free;
    start.blend=frozenMovie ? ui::Blend::dolly : ui::Blend::linear;
    end.seconds=clip.duration_ms*.001;
    end.position[0]=float(end.seconds);
    fmt::ProjectClip adapter;
    adapter.edits.swap(clip.tracks);
    assert(fmt::write_marker_path(adapter,{{},{start,end}},error));
    clip.tracks.swap(adapter.edits);
    assert(fmt::save(clipFile,clip,error));
    // Wait for the gallery worker's regular directory refresh.
    Sleep(2200);
    key(VK_F2,true); key(VK_F2,false);
    screen.frame(true); screen.frame(true);
    screen.pad(0);
    XiaohuPresentV2 unusable{};
    unusable.size=offsetof(XiaohuPresentV2,frame);
    present(&unusable);
    XiaohuPad neutral{};
    XiaohuInput reading{2,0,0,0,0,&neutral};
    assert(!input(&reading));
    screen.frame(true);
    screen.pad(0);
    screen.tap(0x80); screen.tap(0x80); screen.tap(4);
    // In the gallery, Favourite sits one row below the clip selector.
    screen.tap(0x80); screen.tap(0x80); screen.tap(0x80); screen.tap(0x80); screen.tap(4);
    const auto editDeadline=GetTickCount64()+3000;
    while (find(file,L".favourite").empty() && GetTickCount64()<editDeadline) screen.frame(true);
    assert(!find(file,L".favourite").empty());
    screen.tap(0x40); screen.tap(4);
    for (int i=0;i<5;++i) screen.frame(true);
    auto tapKey = [&](unsigned vk) { key(vk,true); key(vk,false); screen.frame(true); };
    auto position = [&] {
        auto sample = view;
        const auto deadline=GetTickCount64()+1000;
        while (!renderPose(sample)) {
            assert(GetTickCount64()<deadline);
            screen.frame(true);
            sample=view;
        }
        return sample.position[0];
    };
    using Clock = std::chrono::steady_clock;
    auto rate = [&] {
        screen.frame(true);
        auto begin = Clock::now();
        auto x = position();
        do { screen.frame(true); } while (Clock::now()-begin < std::chrono::milliseconds(300));
        auto elapsed = std::chrono::duration<double>(Clock::now()-begin).count();
        return (position()-x)/elapsed;
    };
    if (!frozenMovie) {
        tapKey('K');
        const auto normal = rate();
        assert(normal > .75 && normal < 1.25);
        tapKey('K');
        screen.frame(true);
        assert(rate() == 0);
        for (int i=0;i<20;++i) tapKey(VK_OEM_6);
        tapKey('K');
        const auto fast = rate();
        assert(fast > 1.6 && fast < 2.4);
        tapKey('K');
    }
    if (frozenMovie) {
        tapKey(VK_F11);
        assert(paused);
        screen.frame(true);
    }
    key(VK_CONTROL,true); key('E',true); key('E',false); key(VK_CONTROL,false);
    const auto exportDir=root/L"ReplayEditor"/L"exports";
    const auto timeout=GetTickCount64()+15000;
    while (find(exportDir,L".mkv").empty() && GetTickCount64()<timeout) screen.frame(true);
    assert(!find(exportDir,L".mkv").empty());
    if (frozenMovie) {
        assert(paused);
        tapKey(VK_F11);
        assert(!paused && releases==2);
    }
}
