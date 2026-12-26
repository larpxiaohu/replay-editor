// SPDX-License-Identifier: GPL-3.0-only
#include "controller/controller.hpp"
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
struct Playback : controller::Modules {
    controller::ExportPlan plan;
    unsigned sampled{};
    bool camera_ready{};
    bool movie{}, hdr{}, cancelTest{}, done{}, failed{};
    std::atomic<uint64_t> frame{0};
    uint64_t rendered{}, durationUs = 33333, transitionFrame{};
    void snapshot(ui::Snapshot& s) override {
        s.activeClip = 3;
        s.markers.resize(1);
        s.playheadSeconds = double(rendered)/60.;
        s.markers.front().camera = ui::Camera::attached;
        s.markers.front().attach = {7,0};
        s.markers.front().position[0] = 27;
        if (movie) { s.activeProject = 3; s.projectAudio.game_gain = {{0,0}}; }
        done = s.status == (cancelTest ? "Export cancelled." : "Export complete.");
        failed = !s.status.empty() && s.status != "Starting export." && !done;
    }
    std::optional<controller::ExportPlan> export_plan(const ui::Command& cmd, ui::Snapshot& snapshot) override {
        if (movie) {
            check(cmd.project == 3 && cmd.action == ui::Action::exportProject, "Project selection");
            auto result = Modules::export_plan(cmd, snapshot);
            if (result && hdr) exporting::applyPreset(result->settings, exporting::Preset::hevcHdr10);
            return result;
        }
        check(cmd.clip == 3 && cmd.action == ui::Action::exportClip, "Clip selection");
        return plan;
    }
    replay_editor::markers::Scene marker_scene() override {
        return {{},[](void*,ui::TargetBinding binding,double seconds) -> std::optional<replay_editor::markers::Transform> {
            if (binding.entity!=7) return {};
            return replay_editor::markers::Transform{{float(seconds*60),0,0},{}};
        }};
    }
    void playback_sample(const std::optional<replay_editor::markers::Sample>& s) override {
        if (s && rendered<2 && s->camera.position[0]==27+rendered) sampled |= 1u<<rendered;
    }
    std::optional<controller::PlaybackExport> playback_export(const ui::Command&, const ui::Snapshot&, unsigned outputFps) override {
        controller::PlaybackExport source;
        source.duration_us = durationUs;
        source.incoming = [this, outputFps](uint64_t frame) {
            if (frame == outputFps) transitionFrame = frame;
            return overlay::IncomingPicture{};
        };
        source.outputDirectory = plan.settings.output.parent_path();
        source.ffmpeg = plan.settings.ffmpeg;
        source.gameAudioWav = plan.settings.audioWav;
        source.clock = plan.clock;
        source.composition = plan.composition;
        return source;
    }
    DXGI_COLOR_SPACE_TYPE color_space(const XiaohuPresent& p) override {
        return hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : Modules::color_space(p);
    }
    bool needs_submission() const override { return true; }
    std::optional<uint64_t> rendered_index(const XiaohuPresent&) override { return camera_ready ? std::optional<uint64_t>{rendered} : std::nullopt; }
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
int wmain(int argc, wchar_t** argv) try {
    if (argc > 1 && std::wstring_view(argv[1]) == L"-nostdin") {
        char byte{};
        DWORD count{};
        check(ReadFile(GetStdHandle(STD_INPUT_HANDLE), &byte, 1, &count, nullptr) && count == 1, "Pipe input");
        std::filesystem::create_directory(L"reader-stalled");
        Sleep(60000);
        return 1;
    }
    const bool cancelTest = argc == 2 && std::wstring_view(argv[1]) == L"--cancel";
    const bool hdr = argc == 5 && std::wstring_view(argv[4]) == L"--hdr";
    check(argc == 2 || argc == 4 || hdr, "Pass FFmpeg and optionally an output movie and test WAV");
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
    desc.Format=hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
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
    {
        Playback probe;
        probe.plan.settings.output = output;
        probe.durationUs = 1000001;
        ui::Snapshot selected;
        selected.exportPreset = exporting::Preset::uhd30;
        const auto resolved = probe.controller::Modules::export_plan({}, selected);
        check(resolved && resolved->settings.frames == 31 && resolved->settings.fpsNumerator == 30,
              "4K30 must cover the final partial frame");
        resolved->incoming(29);
        check(!probe.transitionFrame, "Transition started before one second");
        resolved->incoming(30);
        check(probe.transitionFrame == 30, "Provider timed transition using source FPS");
    }
    plan.settings.ffmpeg = argv[1];
    plan.settings.output = output;
    plan.settings.frames = 1;
    plan.settings.codec = exporting::Codec::Png;
    std::atomic<unsigned> releases{0};
    plan.clock = {[]{ return true; }, [](unsigned, unsigned){ return false; }, [&]{ ++releases; }};
    const auto work = output.parent_path() / (L".replay-export-" + std::to_wstring(GetCurrentProcessId()) + L"-0");
    model->cancelTest = cancelTest;
    if (cancelTest) {
        plan.settings.ffmpeg = std::filesystem::absolute(argv[0]);
        plan.settings.output = output.wstring() + L".mkv";
        plan.settings.codec = exporting::Codec::Ffv1;
    }
    if (argc == 4 || hdr) {
        model->hdr = hdr;
        model->movie = true;
        if (!hdr) model->exportDefaults.codec = exporting::Codec::Ffv1;
        plan.settings.output = argv[2];
        plan.settings.audioWav = argv[3];
        plan.settings.frames = 2;
        plan.settings.codec = exporting::Codec::Ffv1;
        plan.composition.transitions = {{overlay::TransitionKind::FromWhite, 0, 10000}};
        plan.clock.stepSeconds = [&](unsigned n, unsigned d){
            if (n != 1 || d != 60) return false;
            ++model->frame;
            return true;
        };
    }
    controller::Controller controller(std::move(playback), []() -> uint64_t { return 1; });
    XiaohuModApi host{};
    host.version = 1;
    host.size = sizeof(host);
    host.on_present = [](XiaohuPresentCallback cb){ present = cb; return 1; };
    host.on_input = [](XiaohuInputCallback cb){ input_event = cb; return 1; };
    host.on_submitted = [](void (*cb)(uint64_t, void*)){ submitted = cb; return 1; };
    check(controller.attach(host), "Register");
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
    auto limit = GetTickCount64() + 20000;
    bool stopSent = false, opened = false;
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
        if (cancelTest && !stopSent && std::filesystem::exists(work / L"reader-stalled")) {
            key(VK_F7,true); key(VK_F7,false);
            stopSent = true;
            limit = GetTickCount64() + 5000;
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition = {surface.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&barrier);
        float red[]{1,0,0,1};
        model->rendered = model->frame.load();
        freecam::camera::Viewport view{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{0,0,0,1}}, {1000,.1f,60,1.77f}};
        const bool applied = controller.prepare_view(view,freecam::camera::title_hash,{},{},.016f);
        // This synthetic renderer acknowledges a step only after its expected
        // target-relative view reached pre-cull. The blue channel encodes the
        // resulting camera motion and is verified after decoding the movie.
        model->camera_ready = applied && view.matrix[3][0] == 27+model->rendered;
        if (applied) red[2] = view.matrix[3][0]-27;
        list->ClearRenderTargetView(handle,red,0,nullptr);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
        list->ResourceBarrier(1,&barrier);
        XiaohuPresent p{device.Get(),q.Get(),surface.Get(),list.Get(),640,480,static_cast<uint32_t>(desc.Format),0,n,n*16666667};
        present(&p);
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
        submitted(n,q.Get());
        check(SUCCEEDED(q->Signal(fence.Get(),n)) && SUCCEEDED(fence->SetEventOnCompletion(n,nullptr)), "Submit");
        Sleep(1);
    }
    check(model->sampled == (model->movie ? 3u : 1u), "Expected target-relative export camera samples");
    check(model->done && releases.load() == 1, "Export did not complete");
    if (cancelTest) {
        check(stopSent && !std::filesystem::exists(work) && !std::filesystem::exists(plan.settings.output),
              "Cancelled job left partial output");
        return 0;
    }
    BYTE* pixels{};
    check(SUCCEEDED(after->Map(0,nullptr,reinterpret_cast<void**>(&pixels))), "Map painted frame");
    bool painted = false;
    for (unsigned y = 0; y < desc.Height; ++y)
        for (unsigned x = 0; x < desc.Width; ++x)
            if (pixels[y*footprint.Footprint.RowPitch + x*4] != 255) painted = true;
    after->Unmap(0,nullptr);
    check(painted, "Expected painted editor after capture");
    if (model->movie) return 0;
    check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)), "COM initialization");
    auto image = output / L"000001.png";
    check_png(image,640,480);
    CoUninitialize();
    check(std::filesystem::remove(image) && std::filesystem::remove(output), "Remove test output");
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
