// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
#include "xiaohu_mod_api.h"
#include <windows.h>
#include <atomic>
#include <cassert>

namespace {
std::atomic<XiaohuPresentCallback> present{};
std::atomic<XiaohuInputCallback> input{};
std::atomic<XiaohuAudioCallback> pcm{};
HANDLE registered;
std::atomic<int> inject{};
DWORD main_thread;
XiaohuModApi host{};
}

extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t v) {
    return v == 1 ? &host : nullptr;
}
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() noexcept(false) {
    if (inject.load() == 1) throw 17;
    if (inject.load() == 2 && GetCurrentThreadId() != main_thread)
        RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    return inject.load() >= 2 ? 1 : 0;
}

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2 || argc == 3);
    main_thread = GetCurrentThreadId();
    registered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(registered);
    host.version = 1;
    host.size = offsetof(XiaohuModApi, on_submitted);
    host.on_present = [](XiaohuPresentCallback cb) { present.store(cb); return 1; };
    host.on_input = [](XiaohuInputCallback cb) { input.store(cb); return 1; };
    host.on_audio = [](XiaohuAudioCallback cb) { pcm.store(cb); SetEvent(registered); return 1; };
    HMODULE mod = LoadLibraryW(argv[1]);
    assert(mod && WaitForSingleObject(registered, 10000) == WAIT_OBJECT_0);
    assert(input.load() && present.load() && pcm.load());
    assert(FreeLibrary(mod)); // Subscribers remain callable after the loader releases its handle.
    XiaohuInput f2{1, WM_KEYDOWN, 0, VK_F2};
    assert(input.load()(&f2));
    XiaohuPresent frame{};
    XiaohuInput pad{2};
    for (int i = 0; i < 8; ++i) {
        present.load()(&frame);
        assert(!input.load()(&pad));
    }
    pcm.load()(nullptr);
    if (argc == 3) {
        if (wcscmp(argv[2], L"present-cpp") == 0) {
            inject.store(1);
            present.load()(&frame);
        } else if (wcscmp(argv[2], L"worker-seh") == 0) {
            inject.store(2);
            present.load()(&frame);
        } else if (wcscmp(argv[2], L"audio-seh") == 0) {
            inject.store(3);
            present.load()(&frame);
            const auto deadline = GetTickCount64() + 3000;
            XiaohuAudio bad_pcm{reinterpret_cast<const void*>(1), 128, 48000, 2, 4, 16, 1, 0};
            while (input.load()(&pad) && GetTickCount64() < deadline) {
                pcm.load()(&bad_pcm);
                Sleep(1);
            }
        } else {
            // Feed an inaccessible event through the registered ABI callback.
            assert(input.load()(reinterpret_cast<const XiaohuInput*>(1)) == 0);
        }
        const auto deadline = GetTickCount64() + 3000;
        while (input.load()(&pad) && GetTickCount64() < deadline) Sleep(1);
        assert(input.load()(&pad) == 0);
        present.load()(reinterpret_cast<const XiaohuPresent*>(1));
        pcm.load()(reinterpret_cast<const XiaohuAudio*>(1));
    }
    CloseHandle(registered);
}
