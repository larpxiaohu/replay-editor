// SPDX-License-Identifier: GPL-3.0-only
// Pass an absolute ffmpeg.exe path. An explicit output path keeps the result.
#include "../include/replay/export.hpp"
#include "../include/replay/fault_guard.hpp"
#include "../src/controller/export_worker.hpp"
#include "../src/overlay/composition.h"
#include "../src/overlay/pipelines.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <chrono>
#include <iostream>
#include <thread>
using Microsoft::WRL::ComPtr;
using namespace replay::exporting;
static void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
int wmain(int argc, wchar_t** argv) try {
    if (argc > 1 && std::wstring(argv[1]) == L"-nostdin") {
        // Confirm bytes reached the child, then keep stdin open without draining it.
        char first{};
        DWORD count{};
        check(ReadFile(GetStdHandle(STD_INPUT_HANDLE), &first, 1, &count, nullptr) && count == 1,
              "Missing input");
        std::filesystem::create_directory(L"reader-stalled");
        Sleep(60000);
        return 2;
    }
    check(argc >= 2 && argc <= 8, "Expected ffmpeg and optional output, codec, WAV surface mode, music and duck flag");
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI");
    check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "WARP");
    check(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "Device");
    D3D12_COMMAND_QUEUE_DESC qdesc{};
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(SUCCEEDED(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&q))), "Queue");
    check(SUCCEEDED(device->CreateCommandAllocator(qdesc.Type,IID_PPV_ARGS(&alloc))), "Allocator");
    check(SUCCEEDED(device->CreateCommandList(0,qdesc.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&list))), "List");
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    heap.VisibleNodeMask=heap.CreationNodeMask=1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    std::wstring surfaceMode = argc >= 6 ? argv[5] : L"sdr8";
    DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (surfaceMode == L"hdr10" || surfaceMode == L"sdr10") desc.Format=DXGI_FORMAT_R10G10B10A2_UNORM;
    if (surfaceMode == L"hdr10") space=DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    if (surfaceMode == L"scrgb") {
        desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        space=DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    }
    desc.Width=66; // padded readback rows
    desc.Height=258;
    desc.MipLevels=desc.DepthOrArraySize=1;
    desc.SampleDesc.Count=1;
    desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> surface;
    check(SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
        D3D12_RESOURCE_STATE_PRESENT,nullptr,IID_PPV_ARGS(&surface))), "Surface");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors=1;
    ComPtr<ID3D12DescriptorHeap> rtv;
    check(SUCCEEDED(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&rtv))), "RTV");
    auto handle=rtv->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(surface.Get(),nullptr,handle);
    Settings settings;
    const bool slowCard = std::wstring(argv[1]) == L"--slow-card-stall";
    const bool cancelStall = slowCard || std::wstring(argv[1]) == L"--cancel-stall";
    const bool timeoutStall = std::wstring(argv[1]) == L"--timeout-stall";
    const bool stall = cancelStall || timeoutStall;
    settings.ffmpeg = stall ? std::filesystem::absolute(argv[0]) : std::filesystem::path(argv[1]);
    if (timeoutStall) settings.encoderWriteTimeoutMs = 250;
    settings.output = argc >= 3 ? std::filesystem::path(argv[2]) :
        std::filesystem::current_path() / (L"export-test-" + std::to_wstring(GetCurrentProcessId()) + L".mkv");
    settings.frames=2; settings.codec=Codec::Ffv1;
    replay::overlay::Overlay renderer;
    replay::overlay::Composition edits;
    bool composeFrames = false, deferred = false;
    unsigned draws = 0;
    if (argc >= 4) {
        std::wstring name = argv[3];
        if (name == L"png") settings.codec = Codec::Png;
        else if (name == L"h264") settings.codec = Codec::H264Cpu;
        else if (name == L"hevc-hdr") settings.codec = Codec::HevcHdr10Cpu;
        else if (name == L"av1-hdr") settings.codec = Codec::Av1Hdr10Cpu;
        else if (name == L"composed") composeFrames = true;
        else if (name == L"ffv1") settings.codec = Codec::Ffv1;
        else {
            size_t index = 1;
            while (index < presets.size() && std::filesystem::path(presets[index].suffix) != name) ++index;
            check(index < presets.size(), "Unknown test preset");
            // Four source frames at 60 Hz become two output frames at 30 Hz.
            if (presets[index].fps == 30) settings.frames = 4;
            applyPreset(settings, static_cast<Preset>(index));
            check(settings.frames == 2, "Preset changed timeline duration");
        }
    }
    if (argc >= 5) settings.audioWav = argv[4];
    if (composeFrames) {
        using replay::overlay::TransitionKind;
        check(SUCCEEDED(replay::overlay::kit_now(device.Get(), desc.Format, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)->result), "Overlay pipelines");
        edits.transitions = {{TransitionKind::ToWhite, 0, 16667},
                             {TransitionKind::FromWhite, 16667, 50001}};
        settings.compose = [&](uint64_t index, ID3D12GraphicsCommandList* commands, ID3D12Resource* target) -> HRESULT {
            if (!deferred) { deferred = true; return E_PENDING; }
            ++draws;
            replay::overlay::Frame frame{device.Get(), q.Get(), commands, target, desc.Format,
                DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, D3D12_RESOURCE_STATE_PRESENT};
            return replay::overlay::compose(renderer, frame, edits, (index + 1) * 16667);
        };
    }
    if (argc >= 7 && std::wstring(argv[6]) != L"noir") {
        settings.audio.music.push_back({std::filesystem::path(argv[6]).u8string(), 3, 5, 26, 4, 4, 50});
        settings.audio.game_gain = {{0,0},{10,100}};
        settings.audio.duck_music = argc == 8;
    }
    if (argc == 7 && std::wstring(argv[6]) == L"noir") {
        check(std::wstring(argv[6]) == L"noir","Unknown test look");
        settings.grade = {replay::fx::Look::noir,1};
    }
    unsigned releases=0, steps=0;
    Clock clock{[]{return true;},[&](unsigned n,unsigned d){
        ++steps; return n==1 && d==settings.fpsNumerator;
    },[&]{++releases;}};
    if (cancelStall) {
        replay::controller::ExportWorker worker;
        check(worker.start({settings,clock}), "Worker rejected export");
        auto waitUntil = [](auto ready) {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!ready()) {
                if (std::chrono::steady_clock::now() >= deadline) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return true;
        };
        Progress progress{};
        check(waitUntil([&]{return worker.progress(progress);}) && progress.phase == Phase::Capturing,
              "Worker did not start capture");
        XiaohuPresent present{};
        present.queue = q.Get();
        present.command_list = list.Get();
        present.back_buffer = surface.Get();
        worker.record(present,0);
        check(SUCCEEDED(list->Close()),"Close worker list");
        ID3D12CommandList* commands[]{list.Get()};
        q->ExecuteCommandLists(1,commands);
        // A card that takes seven seconds for one picture costs the film seven seconds, not the editor.
        ComPtr<ID3D12Fence> blocker;
        std::thread late;
        if (slowCard) {
            check(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&blocker))) &&
                  SUCCEEDED(q->Wait(blocker.Get(),1)), "Queue wait");
            late = std::thread([&] { std::this_thread::sleep_for(std::chrono::seconds(7)); blocker->Signal(1); });
        }
        worker.submitted(present.frame,q.Get());
        if (slowCard) {
            late.join();
            check(!replay::safety::disabled.load(), "A slow card must not stop the editor");
        }
        const auto work = L".replay-export-" + std::to_wstring(GetCurrentProcessId()) + L"-0";
        const auto staging = settings.output.parent_path() / work;
        check(waitUntil([&]{return std::filesystem::exists(staging / L"reader-stalled");}),
              "Worker did not reach blocked encoder");
        worker.cancel();
        check(waitUntil([&]{return worker.progress(progress) && progress.phase == Phase::Cancelled;}),
              "Stop did not interrupt blocked encoder");
        check(releases == 1 && steps == 0 && progress.frames == 0, "Cancelled clock or frame advanced");
        check(!std::filesystem::exists(staging) && !std::filesystem::exists(settings.output),
              "Cancelled worker left partial files");
        return 0;
    }
    Session session(settings,clock);
    for (unsigned frame=0; frame<2; ++frame) {
        if (frame) {
            check(SUCCEEDED(alloc->Reset()),"Reset allocator");
            check(SUCCEEDED(list->Reset(alloc.Get(),nullptr)),"Reset list");
            check(!session.record(0,list.Get(),surface.Get()),"Duplicate frame");
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition={surface.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&barrier);
        float color[]={float(1-frame),float(frame),0,1};
        // First frame is SDR red at 203 nits, second is sRGB code 0.5 grey.
        if (surfaceMode == L"hdr10") {
            color[0]=frame ? .427019f : .532546f;
            color[1]=frame ? .427019f : .327023f;
            color[2]=frame ? .427019f : .220068f;
        } else if (surfaceMode == L"scrgb") {
            color[0]=frame ? .54313f : 2.5375f;
            color[1]=color[2]=frame ? .54313f : 0.f;
        } else if (surfaceMode == L"sdr10" && frame) {
            color[0]=color[1]=color[2]=.5f;
        }
        if (frame && (settings.codec == Codec::HevcHdr10Cpu || settings.codec == Codec::Av1Hdr10Cpu))
            color[0]=color[1]=color[2]= surfaceMode == L"scrgb" ? 12.5f : .751827f; // 1000 nits
        list->ClearRenderTargetView(handle,color,0,nullptr);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
        list->ResourceBarrier(1,&barrier);
        if (composeFrames && !frame) {
            check(!session.record(frame,list.Get(),surface.Get()),"Busy compositor must retry");
            check(steps == 0 && session.progress().frames == 0, "Deferred frame advanced clock");
        }
        bool recorded = surfaceMode == L"sdr8" ? session.record(frame,list.Get(),surface.Get()) :
            session.record(frame,list.Get(),surface.Get(),space);
        check(recorded,session.progress().detail.c_str());
        check(SUCCEEDED(list->Close()),"Close list");
        ID3D12CommandList* commands[]={list.Get()};
        q->ExecuteCommandLists(1,commands);
        session.drain(q.Get());
        if (timeoutStall) {
            const auto progress = session.progress();
            check(progress.phase == Phase::Failed, "Stall phase");
            check(progress.detail == "FFmpeg input write timed out", "Timeout reason");
            session.cancel();
            check(releases == 1 && steps == 0 && progress.frames == 0, "Stalled clock or frame advanced");
            check(!std::filesystem::exists(settings.output), "Partial output published");
            auto prefix = L".replay-export-" + std::to_wstring(GetCurrentProcessId()) + L"-";
            for (const auto& entry : std::filesystem::directory_iterator(settings.output.parent_path()))
                check(entry.path().filename().wstring().find(prefix) != 0, "Staging directory leaked");
            return 0;
        }
        if (!frame) {
            check(session.progress().phase == Phase::Capturing,"First frame failed");
            const auto prefix = L".replay-export-" + std::to_wstring(GetCurrentProcessId()) + L"-";
            for (const auto& entry : std::filesystem::directory_iterator(settings.output.parent_path()))
                if (entry.path().filename().wstring().find(prefix) == 0)
                    check(!std::filesystem::exists(entry.path() / L"frames.raw"),"Raw spool created");
        }
    }
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while (session.progress().phase==Phase::Encoding && std::chrono::steady_clock::now()<deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10)); session.poll();
    }
    auto result=session.progress();
    check(result.phase==Phase::Complete,result.detail.c_str());
    check(releases==1 && steps==1 && result.frames==2,"Clock or progress mismatch");
    if (composeFrames) check(draws == 2, "Composed duplicate frame");
    if (argc == 2) check(std::filesystem::remove(settings.output), "Missing encoded movie");
    return 0;
} catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
