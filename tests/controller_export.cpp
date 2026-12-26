// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
#include "controller/controller.hpp"
#include "xiaohu_mod_api_v2.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <filesystem>
#include <iostream>
using Microsoft::WRL::ComPtr;
using namespace replay;
namespace ui = replay_editor::ui;
namespace {
void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
XiaohuPresentCallback present;
XiaohuInputCallback input_event;
void (*submitted)(uint64_t, void*);
XiaohuModApiV2 hostV2{};
XiaohuRetiredCallback retired;
struct Playback : controller::Modules {
    controller::ExportPlan plan;
    bool done{}, failed{}, sampled{};
    void snapshot(ui::Snapshot& s) override {
        s.activeClip = 3;
        s.playheadSeconds = 1;
        s.markers.resize(2);
        auto& start = s.markers.front();
        start.camera = ui::Camera::attached;
        start.attach = {4,0};
        start.blend = ui::Blend::dolly;
        s.cameraTargets.resize(1);
        s.cameraTargets.front().entity.id = 4;
        s.cameraTargets.front().position = std::array<double,3>{18,0,0};
        s.markers.back().seconds = 2;
        s.markers.back().camera = ui::Camera::recorded;
        s.recordedCamera = freecam::TargetFrame{{36,0,0},{}};
        done = s.status == "Export complete.";
        failed = !s.status.empty() && s.status != "Starting export." && !done;
    }
    std::optional<controller::ExportPlan> export_plan(const ui::Command& cmd, ui::Snapshot&) override {
        check(cmd.clip == 3 && cmd.action == ui::Action::exportClip, "Export selection");
        return plan;
    }
    void playback_sample(const std::optional<replay_editor::markers::Sample>& s) override {
        if (s) sampled = s->camera.position[0] == 27;
    }
    bool needs_submission() const override { return true; }
    std::optional<uint64_t> rendered_index(const XiaohuPresent&) override { return 0; }
};
void key(unsigned vk, bool down) {
    XiaohuInput e{1, down ? WM_KEYDOWN : WM_KEYUP, 0, vk};
    check(input_event(&e) != 0, "Shortcut not consumed");
}
void check_png(const std::filesystem::path& file, UINT width, UINT height) {
    ComPtr<IWICImagingFactory> factory;
    check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory))), "WIC");
    ComPtr<IWICBitmapDecoder> decoder;
    check(SUCCEEDED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnDemand, &decoder)), "Open exported image");
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> rgb;
    check(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&rgb)), "PNG frame");
    check(SUCCEEDED(rgb->Initialize(frame.Get(), GUID_WICPixelFormat24bppRGB, WICBitmapDitherTypeNone,
        nullptr, 0, WICBitmapPaletteTypeCustom)), "Convert PNG");
    std::vector<BYTE> pixels(width * height * 3);
    check(SUCCEEDED(rgb->CopyPixels(nullptr, width * 3, UINT(pixels.size()), pixels.data())), "Read PNG");
    for (size_t i = 0; i < pixels.size(); i += 3)
        check(pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 0, "Editor pixels in export");
}
}
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t version) {
    return version == 2 && hostV2.prefix.version == 2 ? &hostV2.prefix : nullptr;
}
int wmain(int argc, wchar_t** argv) try {
    check(argc == 2 || argc == 3, "Pass FFmpeg");
    const bool fault_export = argc == 3 && wcscmp(argv[2], L"worker-fault") == 0;
    const bool testRetirement = argc == 3 && wcscmp(argv[2], L"retirement") == 0;
    bool rejected = false;
    const bool omit_submission = argc == 3 && !fault_export && !testRetirement;
    const bool stalled_queue = omit_submission && wcscmp(argv[2], L"stalled-queue") == 0;
    bool recorded = false;
    bool appliedExportCamera = false;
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
    desc.Width=640;
    desc.Height=480;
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
    auto playback = std::make_unique<Playback>();
    auto* model = playback.get();
    auto& plan = model->plan;
    const auto output = std::filesystem::current_path() / (L"controller-test-" + std::to_wstring(GetCurrentProcessId()));
    plan.settings.ffmpeg = argv[1];
    plan.settings.output = output;
    plan.settings.frames = fault_export ? 2 : 1;
    plan.settings.compose = [&](auto, auto*, auto*) { recorded = true; return S_OK; };
    plan.settings.codec = exporting::Codec::Png;
    std::atomic<unsigned> releases{0};
    plan.clock = {[]{ return true; }, [&](unsigned, unsigned){
        if (fault_export) throw 42;
        return false;
    }, [&]{ ++releases; }};
    auto controller = std::make_unique<controller::Controller>(std::move(playback), []() -> uint64_t { return 1; });
    XiaohuModApi host{};
    host.version = 1;
    host.size = sizeof(host);
    host.on_present = [](XiaohuPresentCallback cb){ present = cb; return 1; };
    host.on_input = [](XiaohuInputCallback cb){ input_event = cb; return 1; };
    host.on_submitted = [](void (*cb)(uint64_t, void*)){ submitted = cb; return 1; };
    if (testRetirement) {
        hostV2.prefix.version = 2;
        hostV2.prefix.size = sizeof(hostV2);
        hostV2.on_retired = [](XiaohuRetiredCallback cb){ retired = cb; return 1; };
    }
    check(controller->attach(host), "Register");
    ComPtr<ID3D12Fence> fence;
    check(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "Fence");
    // A second copy after the controller callback confirms the menu actually painted.
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes{};
    device->GetCopyableFootprints(&desc,0,1,0,&footprint,nullptr,nullptr,&bytes);
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = buffer.MipLevels = buffer.DepthOrArraySize = buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    ComPtr<ID3D12Resource> after;
    check(SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,IID_PPV_ARGS(&after))), "Readback");
    key(VK_F2,true); key(VK_F2,false);
    const auto limit = GetTickCount64() + 20000;
    bool opened = false;
    for (uint64_t n = 1; !model->done && !model->failed && GetTickCount64() < limit; ++n) {
        if (n > 1) {
            check(SUCCEEDED(alloc->Reset()) && SUCCEEDED(list->Reset(alloc.Get(),nullptr)), "Reset list");
        }
        // The editor takes keys from the frame on in which it is drawn; its
        // drawing is made ready on a worker, so that is not always the second.
        if (n >= 2 && !opened) {
            XiaohuInput down{1, WM_KEYDOWN, 0, 'X'}, up{1, WM_KEYUP, 0, 'X'};
            opened = input_event(&down) != 0;
            input_event(&up);
            if (opened) { key(VK_CONTROL,true); key(VK_SHIFT,true); key('E',true); key('E',false); key(VK_SHIFT,false); key(VK_CONTROL,false); }
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition = {surface.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&barrier);
        const bool blue = testRetirement && !rejected;
        float red[]{float(!blue),0,float(blue),1};
        list->ClearRenderTargetView(handle,red,0,nullptr);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
        list->ResourceBarrier(1,&barrier);
        XiaohuPresent p{device.Get(),q.Get(),surface.Get(),list.Get(),640,480,static_cast<uint32_t>(desc.Format),0,n,n*16666667};
        present(&p);
        if (model->sampled && !appliedExportCamera) {
            freecam::camera::Viewport view{{{1,0,0},{0,1,0},{0,0,1},{}},{1000,.1f,60,1.77f}};
            appliedExportCamera = controller->prepare_view(view, freecam::camera::title_hash, {}, {}, .016f);
            check(appliedExportCamera && view.matrix[3][0] == 27, "Expected resolved dolly on the export view");
        }
        barrier.Transition = {surface.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1,&barrier);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = surface.Get();
        dst.pResource = after.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
        list->ResourceBarrier(1,&barrier);
        check(SUCCEEDED(list->Close()), "Close list");
        ID3D12CommandList* commands[]{list.Get()};
        q->ExecuteCommandLists(1,commands);
        if (!testRetirement && !omit_submission) submitted(n,q.Get());
        check(SUCCEEDED(q->Signal(fence.Get(),n)) && SUCCEEDED(fence->SetEventOnCompletion(n,nullptr)), "Submit");
        if (testRetirement) {
            check(retired && !submitted, "Expected v2 retirement registration");
            const bool fail = recorded && !rejected;
            retired(n, !fail);
            rejected |= fail;
        }
        if (fault_export && releases.load()) {
            check(safety::disabled.load(), "Export worker fault must disable callbacks");
            controller.reset();
            check(releases.load() == 1, "Export worker fault must restore the clock once");
            return 0;
        }
        if (omit_submission && recorded) {
            ComPtr<ID3D12Fence> blocker;
            if (stalled_queue) {
                check(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&blocker))), "Blocker");
                check(SUCCEEDED(q->Wait(blocker.Get(),1)), "Queue wait");
            }
            controller.reset();
            if (blocker) {
                check(SUCCEEDED(blocker->Signal(1)), "Unblock queue");
                check(safety::disabled.load(), "A stalled queue must disable the editor");
            }
            check(releases.load() == 1, "Lost submission must release the clock at shutdown");
            return 0;
        }
        Sleep(1);
    }
    check(!testRetirement || rejected, "Failed retirement was not injected");
    check(appliedExportCamera, "Expected export camera view");
    check(model->done && releases.load() == 1, "Export did not complete");
    BYTE* pixels{};
    check(SUCCEEDED(after->Map(0,nullptr,reinterpret_cast<void**>(&pixels))), "Map painted frame");
    bool painted = false;
    for (unsigned y = 0; y < desc.Height; ++y)
        for (unsigned x = 0; x < desc.Width; ++x)
            if (pixels[y*footprint.Footprint.RowPitch + x*4] != 255) painted = true;
    after->Unmap(0,nullptr);
    check(painted, "Expected painted editor after capture");
    check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)), "COM initialization");
    auto image = output / L"000001.png";
    check_png(image,640,480);
    CoUninitialize();
    check(std::filesystem::remove(image) && std::filesystem::remove(output), "Remove test output");
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
