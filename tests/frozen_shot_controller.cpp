// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
#include "controller/controller.hpp"
#include "xiaohu_mod_api_v3.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace replay;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace ui = replay_editor::ui;

namespace {
XiaohuPresentCallback presentCb{};
XiaohuInputCallback inputCb{};
void (*submittedCb)(uint64_t, void*){};
XiaohuModApiV3 v3{};
XiaohuPreViewCallback viewCb{};
std::atomic<uint64_t> epoch{1};
bool paused{};
// The world of a host that can take single steps while it stands still.
float stepWanted{};
double worldGone{};
unsigned stepsTaken{}, stepsAsked{};
bool stepsRefused{};
bool playerHolds{};
unsigned holdsSaid{}, letGo{};
unsigned cleanFrames{};
std::mutex logMutex;
std::vector<std::string> logLines;

uint64_t queryEpoch() { return epoch.load(); }

bool hasLog(std::string_view needle) {
    std::lock_guard lock(logMutex);
    return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
        return line.find(needle) != std::string::npos;
    });
}

// Its next tick. Now and then the title is late with one.
void tickWorld(uint64_t frame) {
    if (!paused || stepWanted == 0 || frame % 7 == 3) return;
    worldGone += stepWanted;
    stepWanted = 0;
    ++stepsTaken;
}

struct SyntheticModules : controller::Modules {
    fs::path exportDir, ffmpegPath;
    ui::Snapshot lastSnapshot;
    bool needs_submission() const override { return true; }
    fs::path frozen_export_directory() const override { return exportDir; }
    fs::path frozen_export_ffmpeg() const override { return ffmpegPath; }
    void snapshot(ui::Snapshot& s) override { lastSnapshot = s; }
};

struct WarpHost {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    uint64_t frameNo{0};
    XiaohuViewPose lastPose{};
    bool lastApplied{};
    float greenScale{1.0f};
    double shownWorld{};

    WarpHost() {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
        assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
        assert(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
        D3D12_COMMAND_QUEUE_DESC q{};
        assert(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
        assert(SUCCEEDED(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc))));
        assert(SUCCEEDED(device->CreateCommandList(0, q.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 64;
        desc.Height = 64;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        assert(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&target))));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv))));
        device->CreateRenderTargetView(target.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
        assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
    }

    void step(DWORD sleepMs = 18) {
        if (sleepMs) Sleep(sleepMs);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        XiaohuViewPose pose{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {0, 0, 0}, 60.f};
        tickWorld(frameNo + 1);
        lastApplied = viewCb && viewCb(frameNo + 1, &pose);
        lastPose = pose;
        // What moves is drawn a picture later than the camera that saw it, as cars may be.
        const float red = std::clamp(float(shownWorld * 8), 0.f, 1.f);
        shownWorld = worldGone;
        // Map camera X to green channel so exported pixels prove dolly motion.
        const float green = lastApplied ? std::clamp(pose.position[0] * greenScale, 0.f, 1.f) : 0.f;
        const float color[]{red, green, 1.f, 1.f};
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(), color, 0, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        ++frameNo;
        XiaohuPresent p{device.Get(), queue.Get(), target.Get(), list.Get(), 64, 64,
            DXGI_FORMAT_R8G8B8A8_UNORM, 0, frameNo, frameNo * 16666667ull};
        presentCb(&p);
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        assert(SUCCEEDED(queue->Signal(fence.Get(), frameNo)));
        assert(SUCCEEDED(fence->SetEventOnCompletion(frameNo, nullptr)));
        if (submittedCb) submittedCb(frameNo, queue.Get());
        assert(SUCCEEDED(alloc->Reset()));
        assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
    }
};

// The first pixel of every picture of the film, three bytes each.
std::vector<uint8_t> filmPixels(const fs::path& ffmpeg, const fs::path& mkv, const fs::path& scratchDir) {
    const fs::path raw = scratchDir / L"dolly.rgb";
    const std::wstring cmd = L"\"" + ffmpeg.wstring() + L"\" -v error -y -i \"" +
        mkv.wstring() + L"\" -vf \"format=rgb24,crop=1:1:0:0\" -f rawvideo -pix_fmt rgb24 \"" + raw.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmd;
    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return {};
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCode != 0) return {};
    std::ifstream in(raw, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {});
}

bool verifyExportedDollyPixels(const fs::path& ffmpeg, const fs::path& mkv, const fs::path& scratchDir) {
    const auto bytes = filmPixels(ffmpeg, mkv, scratchDir);
    if (bytes.size() < 9 || bytes.size() % 3 != 0) return false;
    const uint8_t firstGreen = bytes[1];
    const uint8_t midGreen = bytes[(bytes.size() / 6) * 3 + 1];
    const uint8_t lastGreen = bytes[bytes.size() - 2];
    // Expect monotonically increasing green across the dolly (from near 0 toward 255).
    return firstGreen < 30 && midGreen > firstGreen + 30 && lastGreen > midGreen + 30;
}

fs::path findMkv(const fs::path& dir) {
    if (!fs::exists(dir)) return {};
    for (const auto& entry : fs::directory_iterator(dir))
        if ((entry.path().extension() == L".mp4" || entry.path().extension() == L".mkv") &&
            entry.file_size() > 0) return entry.path();
    return {};
}
} // namespace

extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t version) {
    return version == 3 && v3.on_pre_view ? &v3.prefix.prefix : nullptr;
}

extern "C" __declspec(dllexport) int32_t xiaohu_frozen_step_v1(float seconds) {
    if (!paused || stepsRefused) return -1;
    if (seconds == 0) return stepWanted == 0;
    assert(seconds >= 1.f / 3001 && seconds <= 1.f / 30);
    assert(playerHolds); // before the world goes on, not after
    if (stepWanted != 0) return 0;
    stepWanted = seconds;
    ++stepsAsked;
    return 1;
}

// What the player held at the freeze: handed to the title on the editor's word.
extern "C" __declspec(dllexport) int32_t xiaohu_frozen_hold_v1(uint32_t hold) {
    if (!paused) return -1;
    hold ? ++holdsSaid : ++letGo;
    playerHolds = hold != 0;
    return hold ? 1 : 0;
}

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2 || argc == 3);
    const fs::path ffmpeg = argv[1];
    const bool slowMode = argc == 3 && std::wstring_view(argv[2]) == L"--slow";
    const bool scriptMode = slowMode || (argc == 3 && std::wstring_view(argv[2]) == L"--script");

    const fs::path workDir = fs::current_path() /
        (std::wstring(scriptMode ? L"frozen-script-" : L"frozen-shot-") + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(workDir);
    fs::create_directories(workDir);

    if (scriptMode) {
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT",
            slowMode ? L"f2 freecam on; f4 dolly add; f6 move 1 0 0 0; f8 dolly add; f9 dolly world 25; f10 dolly length 0.5; f11 dolly export"
                     : L"f2 freecam on; f4 dolly add; f6 move 1 0 0 0; f7 look -20 10; f8 dolly add; f10 dolly export"));
    } else {
        SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT", nullptr);
    }

    auto owned = std::make_unique<SyntheticModules>();
    auto* modules = owned.get();
    modules->exportDir = workDir / L"exports";
    modules->ffmpegPath = ffmpeg;
    modules->exportDefaults.fpsNumerator = 24;
    modules->exportDefaults.fpsDenominator = 1;

    controller::Controller c(std::move(owned), queryEpoch);
    XiaohuModApi host{};
    host.size = sizeof(host);
    host.version = XIAOHU_MOD_API_VERSION;
    host.on_present = [](XiaohuPresentCallback cb) { presentCb = cb; return 1; };
    host.on_input = [](XiaohuInputCallback cb) { inputCb = cb; return 1; };
    host.on_submitted = [](void (*cb)(uint64_t, void*)) { submittedCb = cb; return 1; };
    host.set_clock = [](uint32_t mode, float) {
        if (mode == 1) { assert(!paused); paused = true; return 1; }
        assert(mode == 0 && paused); paused = false; return 1;
    };
    host.log = [](const char* text, size_t size) {
        std::lock_guard lock(logMutex);
        logLines.emplace_back(text, size);
    };

    v3 = {};
    v3.prefix.prefix.size = sizeof(v3);
    v3.prefix.prefix.version = 3;
    v3.on_pre_view = [](XiaohuPreViewCallback cb) { viewCb = cb; return 1; };
    v3.view_capabilities = XIAOHU_VIEW_WITHOUT_TITLE_UI |
        (scriptMode ? XIAOHU_VIEW_TITLE_PUBLISHER : XIAOHU_VIEW_DRAW_CONSTANTS);
    v3.present_without_title_ui = [] { ++cleanFrames; };

    assert(c.attach(host));
    WarpHost warp;
    warp.greenScale = scriptMode ? 1.0f : 0.35f;

    if (scriptMode) {
        // Shorten duration so the scripted dolly export runs quickly at 24 fps.
        c.submit({ui::Action::frozenSetDuration, 0, 0, 0.5});
        for (int i = 0; i < 12; ++i) warp.step(8);
        assert(paused && modules->lastSnapshot.frozen.active);
        assert(modules->lastSnapshot.frozen.hasTitlePublisher);
        assert(modules->lastSnapshot.frozen.markerCount == 2);
        const auto deadline = GetTickCount64() + 15000;
        while (!hasLog("Export complete. output=") && !hasLog("Export failed:") &&
               GetTickCount64() < deadline) {
            warp.step(5);
        }
        assert(!hasLog("Export failed:"));
        if (slowMode) {
            assert(hasLog("TEST dolly world percent=25.00 host=1"));
            const auto film = findMkv(modules->exportDir);
            const auto pixels = filmPixels(ffmpeg, film, workDir);
            // 12 pictures: 11 steps of a quarter of a picture's time each, all of one length,
            // though the title was late with some.
            assert(pixels.size() == 12 * 3);
            assert(stepsTaken == 11 && stepsAsked == 11);
            assert(std::fabs(worldGone - 11 * .25 / 24) < 1e-5);
            for (int i = 0; i < 12; ++i)
                assert(std::fabs(pixels[i * 3] - i * .25 / 24 * 8 * 255) < 5);
            // The player went on with what they held, said for each view, until the film was made.
            assert(holdsSaid >= 12 && hasLog("what the player held when the world stopped stays held"));
            for (int i = 0; i < 4; ++i) warp.step(5);
            assert(!playerHolds && letGo == 1);
            const unsigned said = holdsSaid;
            // Nothing goes on once the film is made, nor while the path is played.
            c.submit({ui::Action::frozenTogglePreview});
            for (int i = 0; i < 20; ++i) warp.step(5);
            assert(modules->lastSnapshot.frozen.previewing && stepsAsked == 11);
            assert(holdsSaid == said && letGo == 1);
            assert(modules->lastSnapshot.frozen.canSlow && modules->lastSnapshot.frozen.worldSpeed == .25f);
            c.submit({ui::Action::frozenTogglePreview});
            // 6 % of a 240th of a second is less than the title's shortest step: what is due
            // comes together, and nothing is lost.
            modules->exportDefaults.fpsNumerator = 240;
            c.submit({ui::Action::frozenSetWorldSpeed, 0, 0, .06});
            const double before = worldGone;
            const auto filmed = [&] {
                c.submit({ui::Action::frozenExportDolly});
                warp.step(5);
                warp.step(5);
                const auto end = GetTickCount64() + 60000;
                while (modules->lastSnapshot.status != "Export complete." && GetTickCount64() < end) warp.step(1);
                assert(modules->lastSnapshot.status == "Export complete.");
            };
            filmed();
            assert(stepsAsked == 11 + 59 && std::fabs(worldGone - before - 118 * .06 / 240) < 1e-4);
            // A host that refuses: the world stands, the film is made all the same.
            stepsRefused = true;
            modules->exportDefaults.fpsNumerator = 24;
            filmed();
            assert(stepsAsked == 70 && hasLog("the host refused a step of the frozen world"));
            for (int i = 0; i < 4; ++i) warp.step(5);
            assert(!playerHolds && letGo == 3);
            fs::remove_all(workDir);
            return 0;
        }
        assert(hasLog("TEST dolly add ok count=1"));
        assert(hasLog("TEST look ok dyaw=-20.00 dpitch=10.00"));
        assert(hasLog("TEST dolly add ok count=2"));
        assert(hasLog("TEST dolly export ok markers=2"));
        assert(hasLog("Export complete. output="));
        const auto mkv = findMkv(modules->exportDir);
        assert(!mkv.empty());
        assert(verifyExportedDollyPixels(ffmpeg, mkv, workDir));
        assert(!stepsAsked && !modules->lastSnapshot.frozen.worldSpeed); // untouched: the world stands
        assert(!holdsSaid && !letGo); // and the title's pad rests
        fs::remove_all(workDir);
        return 0;
    }

    // Prime verified view before toggling freeze.
    warp.step(10);
    assert(!paused && !modules->lastSnapshot.frozen.active);

    // Enter Frozen Shot mode via Ctrl+F2.
    const auto freecamKey = [&] {
        XiaohuInput ctrlDn{1, WM_KEYDOWN, 0, VK_LCONTROL, 0, nullptr}, ctrlUp{1, WM_KEYUP, 0, VK_LCONTROL, 0, nullptr};
        XiaohuInput down{1, WM_KEYDOWN, 0, VK_F2, 0, nullptr}, up{1, WM_KEYUP, 0, VK_F2, 0, nullptr};
        inputCb(&ctrlDn);
        const bool taken = inputCb(&down) && inputCb(&up);
        inputCb(&ctrlUp);
        return taken;
    };
    assert(freecamKey());
    warp.step(10);
    assert(paused);
    warp.step(10);
    assert(warp.lastApplied && cleanFrames > 0);
    assert(modules->lastSnapshot.frozen.active);
    assert(!modules->lastSnapshot.frozen.hasTitlePublisher); // Warning condition verified.
    assert(modules->lastSnapshot.frozen.hudHidden);
    assert(!modules->lastSnapshot.frozen.canSaveStill);

    // Place marker 1 at origin (x = 0).
    c.submit({ui::Action::frozenAddMarker});
    warp.step(10);
    warp.step(10);
    assert(modules->lastSnapshot.frozen.markerCount == 1);

    // Fly right (+X) via held 'D' key + mouse look delta + gamepad right trigger climb.
    XiaohuInput m0{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(500, 400), nullptr};
    XiaohuInput m1{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(530, 385), nullptr};
    assert(inputCb(&m0) && inputCb(&m1));
    XiaohuInput dDown{1, WM_KEYDOWN, 0, 'D', 0, nullptr};
    XiaohuInput dUp{1, WM_KEYUP, 0, 'D', 0, nullptr};
    assert(inputCb(&dDown));
    XiaohuPad pad{};
    pad.right_trigger = 0.8f;
    XiaohuInput padEv{2, 0, 0, 0, 0, &pad};
    assert(inputCb(&padEv));
    for (int i = 0; i < 20; ++i) {
        assert(inputCb(&padEv));
        warp.step(16);
    }
    assert(inputCb(&dUp));
    pad = {};
    assert(inputCb(&padEv));
    warp.step(16);
    assert(warp.lastPose.position[0] > 0.8f);
    assert(warp.lastPose.position[2] > 0.3f);

    // Adjust FOV via UI action and place marker 2.
    c.submit({ui::Action::frozenSetFov, 0, 0, 42.0});
    warp.step(16);
    warp.step(16);
    assert(std::fabs(warp.lastPose.vertical_fov_degrees - 42.f) < 0.2f);
    c.submit({ui::Action::frozenAddMarker});
    warp.step(10);
    warp.step(10);
    assert(modules->lastSnapshot.frozen.markerCount == 2);

    // Set duration to 0.5s and preview the dolly.
    c.submit({ui::Action::frozenSetDuration, 0, 0, 0.5});
    c.submit({ui::Action::frozenTogglePreview});
    warp.step(10);
    warp.step(10);
    assert(modules->lastSnapshot.frozen.previewing);
    c.submit({ui::Action::frozenScrubPreview, 0, 0, 0.25});
    warp.step(10);
    warp.step(10);
    // Midpoint X should lie strictly between 0 and marker 2's X.
    assert(warp.lastPose.position[0] > 0.2f && warp.lastPose.position[0] < modules->lastSnapshot.frozen.position[0] + 5.f);
    c.submit({ui::Action::frozenTogglePreview});
    warp.step(10);
    warp.step(10);
    assert(!modules->lastSnapshot.frozen.previewing);

    // Exercise still-capture hook (owned by re-stills).
    bool stillHookCalled = false;
    c.set_still_capture_hook([&](const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE, ui::Snapshot& s) {
        stillHookCalled = p.back_buffer != nullptr;
        s.status = "Still captured by hook.";
        return stillHookCalled;
    });
    warp.step(10);
    warp.step(10);
    assert(modules->lastSnapshot.frozen.canSaveStill);
    c.submit({ui::Action::captureStill});
    warp.step(10);
    assert(stillHookCalled);

    // H folds the controls away and brings them back.
    XiaohuInput hDown{1, WM_KEYDOWN, 0, 'H', 0, nullptr}, hUp{1, WM_KEYUP, 0, 'H', 0, nullptr};
    for (bool shown : {false, true}) {
        assert(inputCb(&hDown) && inputCb(&hUp));
        warp.step(10);
        warp.step(10);
        assert(modules->lastSnapshot.frozen.active && modules->lastSnapshot.frozen.bannerVisible == shown);
    }

    // Pressing P while frozen also routes through the still-capture hook.
    stillHookCalled = false;
    XiaohuInput pDown{1, WM_KEYDOWN, 0, 'P', 0, nullptr};
    XiaohuInput pUp{1, WM_KEYUP, 0, 'P', 0, nullptr};
    assert(inputCb(&pDown) && inputCb(&pUp));
    warp.step(10);
    assert(stillHookCalled);

    // Export bullet-time .mkv via Ctrl+Shift+E (no active clip/project!).
    XiaohuInput shiftDown{1, WM_KEYDOWN, 0, VK_LSHIFT, 0, nullptr}, shiftUp{1, WM_KEYUP, 0, VK_LSHIFT, 0, nullptr};
    XiaohuInput ctrlDown{1, WM_KEYDOWN, 0, VK_LCONTROL, 0, nullptr};
    XiaohuInput ctrlUp{1, WM_KEYUP, 0, VK_LCONTROL, 0, nullptr};
    XiaohuInput eDown{1, WM_KEYDOWN, 0, 'E', 0, nullptr};
    XiaohuInput eUp{1, WM_KEYUP, 0, 'E', 0, nullptr};
    // Ctrl + E alone is slowly upwards and starts nothing.
    assert(inputCb(&ctrlDown) && inputCb(&eDown) && inputCb(&eUp));
    warp.step(10);
    warp.step(10);
    assert(!modules->lastSnapshot.frozen.exporting);
    assert(inputCb(&shiftDown) && inputCb(&eDown) && inputCb(&eUp) && inputCb(&shiftUp) && inputCb(&ctrlUp));

    const auto timeout = GetTickCount64() + 15000;
    while (modules->lastSnapshot.status != "Export complete." && GetTickCount64() < timeout) {
        warp.step(5);
    }
    assert(modules->lastSnapshot.status == "Export complete.");
    const auto mkv = findMkv(modules->exportDir);
    assert(!mkv.empty());
    assert(verifyExportedDollyPixels(ffmpeg, mkv, workDir));

    // Exit freeze cleanly via Ctrl+F2.
    assert(freecamKey());
    warp.step(10);
    warp.step(10);
    assert(!paused && !modules->lastSnapshot.frozen.active);

    // The editor's key opens the window of the Frozen Shot, the clock goes on standing, and its
    // "Back to the game" leads into the game: no editor stays open behind it.
    const auto settle = [&] { for (int i = 0; i < 6; ++i) warp.step(10); };
    settle();
    assert(freecamKey());
    settle();
    assert(paused && modules->lastSnapshot.frozen.active);
    XiaohuInput f2Down{1, WM_KEYDOWN, 0, VK_F2, 0, nullptr}, f2Up{1, WM_KEYUP, 0, VK_F2, 0, nullptr};
    for (int i = 0; i < 3; ++i) { // open, closed again: the flight goes on; open
        assert(inputCb(&f2Down) && inputCb(&f2Up));
        settle();
        assert(paused && modules->lastSnapshot.frozen.active);
    }
    c.submit({ui::Action::toggleFreecam});
    settle();
    assert(!paused && !modules->lastSnapshot.frozen.active);
    XiaohuInput wDown{1, WM_KEYDOWN, 0, 'W', 0, nullptr}, wUp{1, WM_KEYUP, 0, 'W', 0, nullptr};
    assert(!inputCb(&wDown) && !inputCb(&wUp));

    fs::remove_all(workDir);
    return 0;
}
