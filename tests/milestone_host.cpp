// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi *xiaohu_get_mod_api(uint32_t);
#include "xiaohu_mod_api.h"
#include <windows.h>
#include <cassert>

namespace {
XiaohuModApi host{};
XiaohuPresentCallback present;
XiaohuInputCallback input;
XiaohuAudioCallback audio;
using Submitted = void (*)(uint64_t, void *);
Submitted submitted;
HANDLE registered;
} // namespace

extern "C" __declspec(dllexport) const XiaohuModApi *xiaohu_get_mod_api(uint32_t v) {
    return v == XIAOHU_MOD_API_VERSION ? &host : nullptr;
}
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() { return 1; }

int wmain(int argc, wchar_t **argv) {
    assert(argc == 3);
    registered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(registered);
    host.version = XIAOHU_MOD_API_VERSION;
    host.size = sizeof(host);
    host.on_present = [](XiaohuPresentCallback cb) {
        present = cb;
        return 1;
    };
    host.on_input = [](XiaohuInputCallback cb) {
        input = cb;
        return 1;
    };
    host.on_submitted = [](Submitted cb) {
        submitted = cb;
        return 1;
    };
    host.on_audio = [](XiaohuAudioCallback cb) {
        audio = cb;
        SetEvent(registered);
        return 1;
    };
    auto mod = LoadLibraryW(argv[1]);
    assert(mod && WaitForSingleObject(registered, 10000) == WAIT_OBJECT_0);
    CloseHandle(registered);
    using Drive = int (*)(XiaohuPresentCallback, XiaohuInputCallback, XiaohuAudioCallback, Submitted,
                          const wchar_t *);
    auto drive = reinterpret_cast<Drive>(GetProcAddress(mod, "drive_milestone"));
    assert(drive && present && input && audio && submitted);
    return drive(present, input, audio, submitted, argv[2]);
}
