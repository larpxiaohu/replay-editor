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
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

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
std::atomic<XiaohuAudioCallback> audioCb{};
std::atomic<bool> paused{};
unsigned pauses{}, releases{};
bool frozenMovie{}, scriptMovie{}, script1440p{}, script3440{}, scriptParity{}, scriptStills{}, scriptAudioLanes{};
thread_local bool cleanRequested{};
bool lastApplied{};
XiaohuViewPose lastPose{};
std::mutex logMutex;
std::vector<std::string> logLines;
XiaohuViewPose nativeView() { return {{1,0,0},{0,0,1},{0,-1,0},{0,0,0},60}; }
HANDLE ready;
std::atomic<XiaohuMainViewCallback> view_cb{};
void* view_user;
uint64_t serial{};
struct Screen {
    unsigned width, height;
    uint64_t stepNs;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    explicit Screen(unsigned w=640,unsigned h=480,uint64_t frameStepNs=125000000)
        : width(w),height(h),stepNs(frameStepNs) {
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
        desc.Width=width; desc.Height=height;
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
    std::chrono::steady_clock::time_point shownAt{};
    XiaohuPad held{};
    bool padSeen{};
    void frame(bool liveBlue=false) {
        // As the game does: the pad is read for every picture. What was last read half a second ago counts as gone.
        if (padSeen) { XiaohuInput e{2,0,0,0,0,&held}; input(&e); }
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={target.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&b);
        auto pose=nativeView();
        const auto camera=freezeView.load();
        cleanRequested=false;
        const bool applied=camera && camera(serial+1,&pose);
        assert(cleanRequested==applied);
        lastApplied=applied;
        lastPose=pose;
        const float green=applied && frozenMovie ? std::clamp(pose.position[0],0.f,1.f) : 0;
        const float color[]{liveBlue?0.f:1.f,green,liveBlue?1.f:0.f,1};
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(),color,0,nullptr);
        std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
        list->ResourceBarrier(1,&b);
        ++serial;
        XiaohuPresent p{device.Get(),queue.Get(),target.Get(),list.Get(),width,height,
            DXGI_FORMAT_R8G8B8A8_UNORM,0,serial,serial*stepNs};
        XiaohuPresentV2 frame{sizeof(XiaohuPresentV2),p,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
        // A pipelined renderer can prepare another view before presenting this one.
        if (frozenMovie && paused && camera) {
            auto ahead=nativeView();
            camera(serial+1,&ahead);
        }
        shownAt = std::chrono::steady_clock::now();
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
        held={}; held.buttons=buttons; padSeen=true;
        XiaohuInput e{2,0,0,0,0,&held};
        assert(input(&e));
        frame(true);
        // Down for one picture only: when each takes 0.2 s, two of them are long enough to walk twice.
        if (!buttons) { frame(true); frame(true); }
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
void write_test_wav(const fs::path& path, unsigned seconds, double freqHz) {
    const uint32_t sampleRate = 48000;
    const uint32_t frames = sampleRate * seconds;
    const uint32_t dataBytes = frames * 4;
    const uint32_t riffSize = 36 + dataBytes;
    std::ofstream out(path, std::ios::binary);
    assert(out.good());
    auto put32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto put16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4); put32(riffSize); out.write("WAVE", 4);
    out.write("fmt ", 4); put32(16); put16(1); put16(2);
    put32(sampleRate); put32(sampleRate * 4); put16(4); put16(16);
    out.write("data", 4); put32(dataBytes);
    std::vector<int16_t> samples(frames * 2);
    constexpr double twoPi = 6.283185307179586;
    for (uint32_t i = 0; i < frames; ++i) {
        const auto s = static_cast<int16_t>(14000.0 * std::sin(twoPi * freqHz * double(i) / sampleRate));
        samples[i * 2] = s;
        samples[i * 2 + 1] = s;
    }
    out.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(dataBytes));
    assert(out.good());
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
    frozenMovie=argc==4 && std::wstring_view(argv[3])==L"frozen";
    scriptMovie=argc==4 && std::wstring_view(argv[3])==L"script";
    script1440p=argc==4 && std::wstring_view(argv[3])==L"script-1440p";
    script3440=argc==4 && std::wstring_view(argv[3])==L"script-3440x1440";
    scriptParity=argc==4 && std::wstring_view(argv[3])==L"script-parity";
    scriptStills=argc==4 && std::wstring_view(argv[3])==L"script-stills";
    scriptAudioLanes=argc==4 && std::wstring_view(argv[3])==L"script-audio-lanes";
    assert(argc==3 || frozenMovie || scriptMovie || script1440p || script3440 || scriptParity || scriptStills || scriptAudioLanes);
    fs::path root=fs::absolute(argv[2]);
    assert(SetEnvironmentVariableW(L"LOCALAPPDATA",root.c_str()));
    fs::create_directories(root);
    const fs::path musicWav = root / L"test-music.wav";
    if (scriptMovie) {
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT",
            L"f5 record start; f20 record stop; f24 editor on; f26 clip open_latest; "
            L"f28 play; f42 pause; f44 editor off; f46 freecam on; f48 move 3 -2 1 12; "
            L"f50 freecam off; f52 editor on; f54 export; f56 record save"));
    } else if (script1440p) {
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT",
            L"f2 record start; f5 record stop; f6 record save; f8 editor on; "
            L"f9 clip open_latest; f10 play; f14 pause; f16 export"));
    } else if (script3440) {
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT",
            L"f18 record save; f22 editor on; f24 clip open_latest; "
            L"f26 project new; f27 project append_latest; f28 project append_latest; "
            L"f29 segment trim 0 0.0 0.8; f30 segment trim 1 0.5 1.5; "
            L"f31 segment open 0; f32 marker add 0.3 200; f33 seek 0.3; f34 play; f42 pause; "
            L"f44 segment open 0; f45 seek 0.25; f46 export still; f47 export wait; "
            L"f48 export project; f49 export wait"));
    } else if (scriptParity) {
        write_test_wav(musicWav, 3, 440.0);
        const std::wstring script =
            L"f2 record start; f22 record stop; f24 editor on; f26 clip open_latest; "
            L"f27 play; f32 pause; f33 step fwd; f34 step back; f35 seek 0.75; f36 scrub 0.25; "
            L"f37 clip reopen; f38 project new; f39 project append_latest; f40 project append_latest; "
            L"f41 segment trim 0 0.0 0.8; f42 segment trim 1 0.5 1.4; "
            L"f43 segment split 1 0.9; f44 segment duplicate 0; f45 segment move 2 -1; "
            L"f46 segment open 0; f47 marker add 0.1 5; f48 marker add 0.3 200; "
            L"f49 seek 0.1; f50 play; f56 pause; f57 seek 0.3; f58 play; f62 pause; "
            L"f64 segment open 0; f65 cue title 100 500 Parity Check Title; f66 cue fade from_black 0 200; f67 cue dissolve 600 800; "
            L"f68 seek 0.15; f69 seek 0.25; "
            L"f70 music add 80 100 150 2000 " + musicWav.wstring() + L"; f71 music duck on; "
            L"f72 project save; f73 project reopen; f74 segment open 0; "
            L"f75 seek 0.25; f76 export still; f77 export wait; "
            L"f78 export project; f79 export cancel; f80 export wait; "
            L"f81 export project; f82 export wait; "
            L"f83 settings set language de; f84 settings set buffer_seconds 45; "
            L"f85 settings set capture_percent 85; f86 settings set preview_percent 75; "
            L"f87 settings set fps 30; f88 settings readback; "
            L"f89 settings set language en; f90 settings set fps 60; f91 settings readback; "
            L"f92 editor off; f93 freecam on; f94 move 2 -1 0.5 15; f95 freecam off";
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT", script.c_str()));
    } else if (scriptStills) {
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT",
            L"f2 record start; f6 record stop; f8 editor on; f9 clip open_latest; "
            L"f10 still save; f11 export; f120 movies list"));
    } else if (scriptAudioLanes) {
        auto writeToneWav = [](const fs::path& path, int16_t level, uint32_t frames) {
            std::ofstream out(path, std::ios::binary);
            assert(out);
            const uint32_t dataBytes = frames * 4;
            auto put = [&](uint32_t v, unsigned n) {
                while (n--) { out.put(static_cast<char>(v & 255)); v >>= 8; }
            };
            out.write("RIFF", 4); put(dataBytes + 36, 4); out.write("WAVEfmt ", 8); put(16, 4);
            put(1, 2); put(2, 2); put(48000, 4); put(48000 * 4, 4); put(4, 2); put(16, 2);
            out.write("data", 4); put(dataBytes, 4);
            std::vector<int16_t> samples(frames * 2, level);
            out.write(reinterpret_cast<const char*>(samples.data()), dataBytes);
            assert(out);
        };
        const auto scoreWav = root / L"score.wav";
        const auto ambWav = root / L"ambience.wav";
        const auto fxWav = root / L"effects.wav";
        writeToneWav(scoreWav, 4000, 48000);
        writeToneWav(ambWav, 2000, 12000);
        writeToneWav(fxWav, 3000, 12000);
        const std::wstring script =
            L"f2 record start; f8 record stop; f10 editor on; f11 clip open_latest; "
            L"f12 audio_lanes \"" + scoreWav.native() + L"\" \"" + ambWav.native() + L"\" \"" + fxWav.native() +
            L"\"; f13 play; f16 pause; f18 export";
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT", script.c_str()));
    } else {
        SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT", nullptr);
    }
    ready=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    api.size=sizeof(api); api.version=1;
    api.on_present=[](XiaohuPresentCallback){return 0;};
    api.on_input=[](XiaohuInputCallback cb){input=cb;return 1;};
    api.log=[](const char* text, size_t size) {
        std::lock_guard lock(logMutex);
        logLines.emplace_back(text, size);
    };
    apiV2.prefix.size=sizeof(apiV2); apiV2.prefix.version=2;
    apiV2.on_retired=[](XiaohuRetiredCallback cb){retired=cb;return 1;};
    api.set_clock=[](uint32_t mode,float) {
        if (mode==1) { assert(!paused.exchange(true)); ++pauses; return 1; }
        assert(mode==0 && paused.exchange(false)); ++releases; return 1;
    };
    apiV3.prefix.prefix={};
    apiV3.prefix.prefix.size=sizeof(apiV3);
    apiV3.prefix.prefix.version=3;
    apiV3.view_capabilities=XIAOHU_VIEW_WITHOUT_TITLE_UI;
    apiV3.present_without_title_ui=[] { cleanRequested=true; };
    if (frozenMovie || scriptMovie || scriptParity) apiV3.on_pre_view=[](XiaohuPreViewCallback cb){freezeView=cb; return 1;};
    api.on_audio=[](XiaohuAudioCallback cb){audioCb.store(cb); SetEvent(ready); return 1;};
    assert(LoadLibraryW(argv[1]) && WaitForSingleObject(ready,10000)==WAIT_OBJECT_0);
    if (scriptMovie || scriptParity) {
        const auto attachDeadline = GetTickCount64() + 5000;
        while (!freezeView.load() && GetTickCount64() < attachDeadline) Sleep(1);
        assert(freezeView.load());
        Sleep(20);
    }
    Screen screen(script3440 ? 3440 : (script1440p ? 2560 : 640),
                  (script3440 || script1440p) ? 1440 : 480,
                  script1440p ? 250000000 : 125000000);
    if (script3440) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        const auto deadline = GetTickCount64() + 60000;
        uint64_t frameCount = 0;
        while (!hasLog("TEST export_wait ok f=49 ") && GetTickCount64() < deadline) {
            ++frameCount;
            screen.frame(frameCount > 20);
            // Allow hardware H.264 encoder initialization + frame encode before rolling save.
            if (frameCount <= 18) Sleep(45);
            // Let 200% playback cross the 0.8s boundary of segment 0 (0.3 -> 0.8 takes 0.25s) into segment 1.
            if (frameCount >= 34 && frameCount < 42) Sleep(50);
        }
        {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) {
                if (line.rfind("TEST ", 0) == 0 && line.find(" fail ") != std::string::npos) {
                    std::cerr << "Unexpected 3440x1440 script failure: " << line << "\n";
                    assert(false);
                }
            }
        }
        auto findLine = [](std::string_view needle) -> std::string {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) return line;
            return {};
        };
        auto fieldU64 = [](const std::string& line, std::string_view key) -> uint64_t {
            auto pos = line.find(key);
            assert(pos != std::string::npos);
            return std::stoull(line.substr(pos + key.size()));
        };
        assert(hasLog("TEST record_save ok f=18 "));
        assert(hasLog("TEST save_done ok "));
        assert(hasLog("TEST clip_open_latest ok f=24 ") &&
               hasLog("has_thumb=1 thumb_w=36 thumb_h=20") &&
               hasLog("has_picture=1 picture_pct=100.0"));
        const auto playLine = findLine("TEST play ok f=34 ");
        const auto pauseLine = findLine("TEST pause ok f=42 ");
        assert(!playLine.empty() && !pauseLine.empty() && pauseLine.find("playing=0") != std::string::npos);
        assert(fieldU64(playLine, "segment=") != fieldU64(pauseLine, "segment="));
        assert(hasLog("TEST export_still ok f=46 "));
        assert(hasLog("TEST export_wait ok f=47 ") && hasLog("phase=complete frames=1 total=1 exists=1"));
        assert(hasLog("TEST export_project ok f=48 "));
        assert(hasLog("TEST export_wait ok f=49 ") && hasLog("phase=complete") && hasLog("exists=1"));
        const auto clipsDir = root / L"ReplayEditor" / L"clips";
        size_t clipCount = 0;
        for (const auto& f : fs::directory_iterator(clipsDir)) {
            if (f.path().extension() != L".vclip") continue;
            auto thumb = f.path();
            thumb.replace_extension(L".bmp");
            assert(fs::is_regular_file(thumb) && fs::file_size(thumb) > 54);
            replay::format::Clip clip;
            std::string error;
            assert(replay::format::load(f.path(), clip, error));
            const auto pictTag = replay::format::fourcc('P', 'I', 'C', 'T');
            auto it = std::find_if(clip.tracks.begin(), clip.tracks.end(),
                [&](const replay::format::Track& t) { return t.tag == pictTag; });
            assert(it != clip.tracks.end() && it->payload.size() >= 20);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, it->payload.data(), 4);
            std::memcpy(&h, it->payload.data() + 4, 4);
            assert(w == 3440 && h == 1440);
            std::cout << "3440x1440 PICT version=" << it->version << " bytes=" << it->payload.size() << "\n";
            ++clipCount;
        }
        assert(clipCount == 1);
        return 0;
    }
    if (scriptParity) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto findLine = [](std::string_view needle) -> std::string {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) return line;
            return {};
        };
        auto fieldDouble = [](const std::string& line, std::string_view key) {
            auto pos = line.find(key);
            assert(pos != std::string::npos);
            return std::stod(line.substr(pos + key.size()));
        };
        std::vector<int16_t> gamePcm(6000 * 2, 1200);
        const auto deadline = GetTickCount64() + 60000;
        uint64_t frameCount = 0;
        while (!hasLog("TEST freecam_off ok") && GetTickCount64() < deadline) {
            ++frameCount;
            if (frameCount <= 22) {
                if (auto cb = audioCb.load()) {
                    XiaohuAudio pkt{gamePcm.data(), 6000, 48000, 2, 4, 16, 1, frameCount * screen.stepNs};
                    cb(&pkt);
                }
            }
            screen.frame(frameCount > 24);
            // Give real-time playback windows enough wall time to observe 5% vs 200% marker speeds.
            if ((frameCount >= 27 && frameCount < 32) ||
                (frameCount >= 50 && frameCount < 56) ||
                (frameCount >= 58 && frameCount < 62)) {
                Sleep(25);
            }
        }
        {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) {
                if (line.rfind("TEST ", 0) == 0 && line.find(" fail ") != std::string::npos) {
                    std::cerr << "Unexpected script failure: " << line << "\n";
                    assert(false);
                }
            }
        }
        assert(hasLog("TEST record_start ok f=2 "));
        assert(hasLog("TEST record_stop ok f=22 "));
        assert(hasLog("TEST save_done ok "));
        assert(hasLog("TEST editor_on ok f=24 "));
        assert(hasLog("TEST clip_open_latest ok f=26 ") && hasLog("duration_s=2.375") &&
               hasLog("has_thumb=1 thumb_w=36 thumb_h=20") && hasLog("has_picture=1 picture_pct=100.0"));
        assert(hasLog("TEST step ok f=33 ") && hasLog("delta=1"));
        assert(hasLog("TEST step ok f=34 ") && hasLog("delta=-1"));
        assert(hasLog("TEST seek ok f=35 ") && hasLog("after=0.750"));
        assert(hasLog("TEST scrub ok f=36 ") && hasLog("after=0.250"));
        assert(hasLog("TEST clip_reopen ok f=37 ") &&
               hasLog("same_id=1 same_name=1 same_duration=1 same_thumb=1"));
        assert(hasLog("TEST project_new ok f=38 "));
        assert(hasLog("TEST project_append_latest ok f=39 ") && hasLog("segments=1"));
        assert(hasLog("TEST project_append_latest ok f=40 ") && hasLog("segments=2"));
        assert(hasLog("TEST segment_trim ok f=41 ") && hasLog("in_s=0.000 out_s=0.800"));
        assert(hasLog("TEST segment_trim ok f=42 ") && hasLog("in_s=0.500 out_s=1.400"));
        assert(hasLog("TEST segment_split ok f=43 ") && hasLog("segments=3"));
        assert(hasLog("TEST segment_duplicate ok f=44 ") && hasLog("segments=4"));
        assert(hasLog("TEST segment_move ok f=45 ") && hasLog("from=2 to=1 segments=4"));
        assert(hasLog("TEST segment_open ok f=46 ") && hasLog("seg_index=0"));
        assert(hasLog("TEST marker_add ok f=47 ") && hasLog("seconds=0.100 speed=5.0 markers=1"));
        assert(hasLog("TEST marker_add ok f=48 ") && hasLog("seconds=0.300 speed=200.0 markers=2"));
        const auto play58Line = findLine("TEST play ok f=58 ");
        const auto pause62Line = findLine("TEST pause ok f=62 ");
        const double slowEnd = fieldDouble(findLine("TEST pause ok f=56 "), "playhead=");
        const double fastEnd = fieldDouble(pause62Line, "playhead=");
        const double slowDelta = slowEnd - 0.1;
        const bool fastCrossed = !play58Line.empty() &&
            std::stoull(play58Line.substr(play58Line.find("segment=") + 8)) !=
            std::stoull(pause62Line.substr(pause62Line.find("segment=") + 8));
        const double fastDelta = fastCrossed ? 0.5 : (fastEnd - 0.3);
        assert(slowDelta >= 0.0 && slowDelta < 0.08);
        assert(fastDelta > slowDelta * 5.0 && fastDelta > 0.10);
        assert(hasLog("TEST cue_title ok f=65 ") && hasLog("text=Parity Check Title"));
        assert(hasLog("TEST cue_fade ok f=66 ") && hasLog("kind=from_black begin_ms=0 end_ms=200"));
        assert(hasLog("TEST cue_dissolve ok f=67 ") && hasLog("kind=dissolve begin_ms=600 end_ms=800"));
        assert(hasLog("TEST music_add ok f=70 ") && hasLog("gain=80 fade_in_ms=100 fade_out_ms=150 duration_ms=2000 tracks=1 exists=1"));
        assert(hasLog("TEST music_duck ok f=71 ") && hasLog("duck=1"));
        assert(hasLog("TEST project_save ok f=72 ") && hasLog("segments=4 total_s=2.500"));
        assert(hasLog("TEST project_reopen ok f=73 ") &&
               hasLog("segments=4 total_s=2.500 music_tracks=1 duck=1 trims=0.000-0.800,0.500-0.900,0.000-0.800,0.900-1.400"));
        assert(hasLog("TEST segment_open ok f=74 ") && hasLog("markers=2 speeds=5.0,200.0 cues=3"));
        assert(hasLog("TEST export_still ok f=76 "));
        assert(hasLog("TEST export_wait ok f=77 ") && hasLog("phase=complete frames=1 total=1 exists=1"));
        assert(hasLog("TEST export_project ok f=78 "));
        assert(hasLog("TEST export_cancel ok f=79 ") && hasLog("active=1"));
        assert(hasLog("TEST export_wait ok f=80 ") && hasLog("phase=cancelled") && hasLog("exists=0 bytes=0"));
        assert(hasLog("TEST export_project ok f=81 "));
        std::cout << findLine("TEST export_wait ok f=82 ") << std::endl;
        assert(hasLog("TEST export_wait ok f=82 ") && // 2.5 s of clips; the camera keys of the first show 0.2 s of it at 5 % and 0.5 s at 200 %.
               hasLog("phase=complete frames=363 total=363 exists=1"));
        assert(hasLog("TEST settings_readback ok f=88 ") &&
               hasLog("language=de fps=30") &&
               hasLog("buffer_seconds=45 capture_percent=85 preview_percent=75 matches_draft=1"));
        assert(hasLog("TEST settings_readback ok f=91 ") &&
               hasLog("language=en fps=60") && hasLog("matches_draft=1"));
        assert(hasLog("TEST freecam_on ok f=93 "));
        assert(hasLog("TEST move ok f=94 "));
        assert(hasLog("TEST freecam_off ok f=95 "));
        assert(pauses == 1 && releases == 1 && !paused);

        // Verify disk outputs: 1 exported .mp4 (cancelled left none), 1 still PNG in stills/ with PNG signature.
        const auto exportDir = root / L"ReplayEditor" / L"exports";
        const auto stillsDir = root / L"ReplayEditor" / L"stills";
        size_t movieCount = 0;
        size_t extraEntries = 0;
        for (const auto& entry : fs::directory_iterator(exportDir)) {
            if (entry.is_regular_file() && entry.path().extension() == L".mp4") {
                assert(entry.file_size() > 0);
                ++movieCount;
            } else {
                ++extraEntries;
            }
        }
        assert(movieCount == 1 && extraEntries == 0);
        const fs::path stillPng = find(stillsDir, L".png");
        assert(!stillPng.empty() && fs::file_size(stillPng) > 100);
        std::ifstream pngIn(stillPng, std::ios::binary);
        unsigned char sig[8]{};
        assert(pngIn.read(reinterpret_cast<char*>(sig), 8));
        const unsigned char expectedSig[8]{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        assert(std::memcmp(sig, expectedSig, 8) == 0);
        return 0;
    }
    if (scriptStills) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto countLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            size_t count = 0;
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) ++count;
            return count;
        };
        const auto exportDir = root/L"ReplayEditor"/L"exports";
        const auto stillsDir = root/L"ReplayEditor"/L"stills";
        for (int i = 1; i <= 11; ++i) {
            screen.frame(i > 7);
            if (i <= 7) Sleep(40);
        }
        // Pump Present frames while export finishes, then advance to f120 for movies list.
        const auto exportTimeout = GetTickCount64() + 30000;
        while (!hasLog("Export complete. output=") && !hasLog("Export failed:") &&
               GetTickCount64() < exportTimeout) {
            screen.frame(true);
            Sleep(20);
        }
        if (!hasLog("Export complete. output=")) {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) std::cerr << "[stills] " << line << "\n";
        }
        assert(!hasLog("Export failed:"));
        assert(hasLog("Export complete. output="));
        while (!hasLog("movies list") && GetTickCount64() < exportTimeout) {
            screen.frame(true);
        }
        assert(countLog("still save") == 1);
        assert(hasLog("f10 at Present 10 still save accepted path=") && hasLog(" size=640x480"));
        assert(countLog("movies list") == 1);
        assert(hasLog("f120 at Present ") && hasLog(" movies list accepted count=1 names="));
        assert(!find(stillsDir, L".png").empty());
        assert(!find(exportDir, L".mp4").empty());
        return 0;
    }
    if (scriptAudioLanes) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto countLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            size_t count = 0;
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) ++count;
            return count;
        };
        for (int i = 1; i <= 18; ++i) {
            screen.frame(i > 9);
            if (i <= 8) Sleep(40);
            if (i >= 13 && i < 16) Sleep(25);
        }
        const auto exportDir = root / L"ReplayEditor" / L"exports";
        const auto projDir = root / L"ReplayEditor" / L"projects";
        const auto timeout = GetTickCount64() + 30000;
        while (!hasLog("Export complete. output=") && !hasLog("Export failed:") &&
               GetTickCount64() < timeout) {
            screen.frame(true);
        }
        if (!hasLog("Export complete. output=")) {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) std::cerr << "[audio_lanes] " << line << "\n";
        }
        assert(!hasLog("Export failed:"));
        assert(hasLog("Export complete. output="));
        assert(countLog("audio_lanes accepted") == 1);
        assert(hasLog("score=1 ambience=1 effects=1"));
        const auto projPath = find(projDir, L".vproj");
        assert(!projPath.empty());
        replay::format::Project savedProj;
        std::string err;
        assert(replay::format::load(projPath, savedProj, err));
        assert(savedProj.audio.music.size() == 1 && savedProj.audio.ambience.size() == 1 &&
               savedProj.audio.effects.size() == 1);
        assert(!find(exportDir, L".mp4").empty());
        return 0;
    }
    if (script1440p) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto countLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            size_t count = 0;
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) ++count;
            return count;
        };
        for (int i = 1; i <= 16; ++i) {
            screen.frame(i > 7);
            if (i <= 7) Sleep(80);
            if (i >= 10 && i < 14) Sleep(30);
        }
        const auto exportDir = root/L"ReplayEditor"/L"exports";
        const auto clipsDir = root/L"ReplayEditor"/L"clips";
        const auto timeout = GetTickCount64() + 30000;
        while ((!hasLog("Export complete. output=") || countLog("Clip saved. path=") < 2) &&
               !hasLog("Export failed:") && GetTickCount64() < timeout) {
            screen.frame(true);
        }
        if (!hasLog("Export complete. output=")) {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) std::cerr << "[stills] " << line << "\n";
        }
        assert(!hasLog("Export failed:"));
        assert(hasLog("Export complete. output="));
        assert(countLog("Clip saved. path=") >= 2);
        size_t clipCount = 0;
        for (const auto& f : fs::directory_iterator(clipsDir)) {
            if (f.path().extension() != L".vclip") continue;
            replay::format::Clip clip;
            std::string error;
            assert(replay::format::load(f.path(), clip, error));
            const auto pictTag = replay::format::fourcc('P', 'I', 'C', 'T');
            auto it = std::find_if(clip.tracks.begin(), clip.tracks.end(),
                [&](const replay::format::Track& t) { return t.tag == pictTag; });
            assert(it != clip.tracks.end() && it->payload.size() >= 20);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, it->payload.data(), 4);
            std::memcpy(&h, it->payload.data() + 4, 4);
            assert(w == 2560 && h == 1440);
            ++clipCount;
        }
        assert(clipCount == 2);
        assert(!find(exportDir, L".mp4").empty());
        return 0;
    }
    if (scriptMovie) {
        auto hasLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            return std::any_of(logLines.begin(), logLines.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto countLog = [](std::string_view needle) {
            std::lock_guard lock(logMutex);
            size_t count = 0;
            for (const auto& line : logLines)
                if (line.find(needle) != std::string::npos) ++count;
            return count;
        };
        for (int i = 1; i <= 56; ++i) {
            screen.frame(i > 25);
            if (i <= 8) Sleep(45);
            if (i >= 28 && i < 42) Sleep(25);
            if (i == 47) assert(paused && lastApplied);
            if (i == 49) {
                assert(paused && lastApplied);
                assert(std::abs(lastPose.position[0] - 3.f) < 0.01f);
                assert(std::abs(lastPose.position[1] + 2.f) < 0.01f);
                assert(std::abs(lastPose.position[2] - 1.f) < 0.01f);
            }
            if (i == 51) assert(!paused && !lastApplied);
        }
        const auto exportDir = root/L"ReplayEditor"/L"exports";
        const auto clipsDir = root/L"ReplayEditor"/L"clips";
        const auto timeout = GetTickCount64() + 60000;
        while ((!hasLog("Export complete. output=") || countLog("Clip saved. path=") < 2) &&
               GetTickCount64() < timeout) {
            screen.frame(true);
        }
        assert(pauses == 1 && releases == 1 && !paused);
        assert(hasLog("f5 at Present 5 record start accepted"));
        assert(hasLog("f20 at Present 20 record stop accepted"));
        assert(hasLog("f24 at Present 24 editor on accepted"));
        assert(hasLog("f26 at Present 26 clip open_latest accepted clip="));
        assert(hasLog("f28 at Present 28 play accepted clip=") && hasLog("playhead=0.000"));
        assert(hasLog("f42 at Present 42 pause accepted clip="));
        assert(hasLog("f44 at Present 44 editor off accepted"));
        assert(hasLog("f46 at Present 46 on accepted"));
        assert(hasLog("f48 at Present 48 move accepted"));
        assert(hasLog("f50 at Present 50 off accepted"));
        assert(hasLog("f52 at Present 52 editor on accepted"));
        assert(hasLog("f54 at Present 54 export accepted clip=") && hasLog(" output="));
        assert(hasLog("f56 at Present 56 record save accepted"));
        assert(hasLog("Export complete. output="));
        assert(countLog("Clip saved. path=") >= 2);
        // Confirm playhead advanced strictly past 0.05s between play (f28) and pause (f42).
        double pausePlayhead = 0.0;
        {
            std::lock_guard lock(logMutex);
            for (const auto& line : logLines) {
                if (line.find("f42 at Present 42 pause accepted") == std::string::npos) continue;
                auto pos = line.find("playhead=");
                assert(pos != std::string::npos);
                pausePlayhead = std::stod(line.substr(pos + 9));
            }
        }
        assert(pausePlayhead > 0.05);
        size_t clipCount = 0;
        for (const auto& f : fs::directory_iterator(clipsDir))
            if (f.path().extension() == L".vclip" && f.file_size() > 0) ++clipCount;
        assert(clipCount == 2);
        assert(!find(exportDir, L".mp4").empty());
        return 0;
    }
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
    key(VK_CONTROL,true); key(VK_F2,true); key(VK_F2,false); key(VK_CONTROL,false); screen.frame();
    if (frozenMovie) {
        assert(paused && pauses==1 && key('W',true));
        screen.frame(); screen.frame();
        auto live=nativeView();
        assert(renderPose(live) && live.position[1]>0);
        // Pressing P in Frozen Shot mode saves a live still PNG into stills/ via RecordingModules.
        const auto stillsDir = root / L"ReplayEditor" / L"stills";
        assert(key('P',true) && key('P',false));
        const auto stillDeadline = GetTickCount64() + 10000;
        // It is there before it is written to its end.
        const auto written = [&] { const auto f = find(stillsDir, L".png"); return !f.empty() && fs::file_size(f) > 100; };
        while (!written() && GetTickCount64() < stillDeadline) screen.frame();
        const auto frozenStill = find(stillsDir, L".png");
        assert(!frozenStill.empty() && fs::file_size(frozenStill) > 100);
        std::ifstream pngIn(frozenStill, std::ios::binary);
        unsigned char sig[8]{};
        assert(pngIn.read(reinterpret_cast<char*>(sig), 8));
        const unsigned char expectedSig[8]{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        assert(std::memcmp(sig, expectedSig, 8) == 0);
        key(VK_CONTROL,true); key(VK_F2,true); key(VK_F2,false); key(VK_CONTROL,false); screen.frame();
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
    if (find(file,L".vclip").empty()) for (const auto& line : logLines) std::cerr << line << std::endl;
    assert(!find(file,L".vclip").empty());
    // A linear camera path makes the installed editor's playhead observable
    // through the host's main-view callback (one metre per clip second).
    namespace fmt = replay::format;
    namespace ui = replay_editor::ui;
    const auto clipFile = find(file,L".vclip");
    fmt::Clip clip;
    std::string error;
    if (!fmt::load(clipFile,clip,error)) { std::fprintf(stderr,"load: %s\n",error.c_str()); assert(false); }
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
    // The window comes when its drawing is ready, on a busy PC a second later. Until then it takes no keys.
    const auto drawnBy=GetTickCount64()+15000;
    while (!key('X',true)) { key('X',false); assert(GetTickCount64()<drawnBy); screen.frame(true); }
    key('X',false);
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
    // In the gallery, Favourite is the star at the right end of the clip's own row.
    screen.tap(0x80); screen.tap(0x80); screen.tap(0x80); screen.tap(0x200); screen.tap(4);
    const auto editDeadline=GetTickCount64()+15000;
    while (find(file,L".favourite").empty() && GetTickCount64()<editDeadline) screen.frame(true);
    assert(!find(file,L".favourite").empty());
    screen.tap(0x100); screen.tap(4); // back to the row itself
    // The clip is opened by a worker. Keys pressed before that find no clip. Its camera path tells.
    const auto openBy=GetTickCount64()+10000;
    for (auto shown=view; !renderPose(shown); shown=view) {
        assert(GetTickCount64()<openBy);
        screen.frame(true);
    }
    auto tapKey = [&](unsigned vk) { key(vk,true); key(vk,false); screen.frame(true); };
    auto position = [&] {
        auto sample = view;
        const auto deadline=GetTickCount64()+10000;
        while (!renderPose(sample)) {
            assert(GetTickCount64()<deadline);
            screen.frame(true);
            sample=view;
        }
        return sample.position[0];
    };
    using Clock = std::chrono::steady_clock;
    // The editor's own thread takes the key and moves the playhead, on a busy PC some time later.
    // So the clock runs from one step of the playhead to another, read when the picture is asked
    // for: to draw it takes a tenth of a second and more when the processor is full.
    // A clip that comes to its end while it is timed says nothing of its speed.
    auto rate = [&](float from) {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        auto end = position();
        while (end == from && Clock::now() < deadline) { screen.frame(true); end = position(); }
        assert(end > from);
        const auto step = [&] {
            for (const auto before = end; end == before && Clock::now() < deadline; end = position()) screen.frame(true);
            return screen.shownAt;
        };
        const auto begin = step();
        const auto x = end;
        auto last = begin;
        while (last-begin < std::chrono::milliseconds(500) && Clock::now() < deadline) last = step();
        std::fprintf(stderr, "timed %.3f to %.3f of %.3f in %.3f s\n", x, end, clip.duration_ms*.001,
                     std::chrono::duration<double>(last-begin).count());
        assert(end < clip.duration_ms*.001f);
        return (end-x)/std::chrono::duration<double>(last-begin).count();
    };
    if (!frozenMovie) {
        auto from = position();
        tapKey('K');
        const auto normal = rate(from);
        std::fprintf(stderr, "K: %.3f clip seconds a second\n", normal);
        assert(normal > .75 && normal < 1.25);
        tapKey('K');
        // It stands still soon, and then stays.
        auto still = position();
        const auto standsBy = Clock::now() + std::chrono::seconds(10);
        for (auto since = Clock::now(); Clock::now()-since < std::chrono::milliseconds(300);) {
            screen.frame(true);
            if (position() != still) { still = position(); since = Clock::now(); }
            assert(Clock::now() < standsBy);
        }
        assert(still < clip.duration_ms*.001f - .1f); // stopped by the key, not by the clip's end
        for (int i=0;i<20;++i) tapKey(VK_OEM_6);
        from = position();
        assert(from == still);
        tapKey('K');
        const auto fast = rate(from);
        std::fprintf(stderr, "K, 20 times faster: %.3f clip seconds a second\n", fast);
        assert(fast > 1.6 && fast < 2.4);
        tapKey('K');
    }
    if (frozenMovie) {
        key(VK_CONTROL,true); tapKey(VK_F2); key(VK_CONTROL,false);
        assert(paused);
        screen.frame(true);
    }
    key(VK_CONTROL,true); key(VK_SHIFT,true); key('E',true); key('E',false); key(VK_SHIFT,false); key(VK_CONTROL,false);
    const auto exportDir=root/L"ReplayEditor"/L"exports";
    const auto timeout=GetTickCount64()+60000; // two encoders are started, and beside other tests that takes its time
    while (find(exportDir,L".mp4").empty() && GetTickCount64()<timeout) screen.frame(true);
    if (find(exportDir,L".mp4").empty()) for (const auto& line : logLines) std::cerr << line << std::endl;
    assert(!find(exportDir,L".mp4").empty());
    if (frozenMovie) {
        assert(paused);
        key(VK_CONTROL,true); tapKey(VK_F2); key(VK_CONTROL,false);
        assert(!paused && releases==2);
    }
}
