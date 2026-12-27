// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"
#include "replay_editor_host_check.h"

namespace {
DWORD WINAPI start(void* module) {
    bool keep_reference = false;
    replay::safety::guard([&] {
        if (auto* api = ReplayEditorHostApi()) {
            const auto epoch = replay::resolve_local_recording_epoch();
            auto controller = std::make_unique<replay::controller::Controller>(
                replay::controller::make_modules(), epoch, replay::controller::default_edit_root());
            std::wstring dll(32768,L'\0');
            DWORD count=GetModuleFileNameW(static_cast<HMODULE>(module),dll.data(),static_cast<DWORD>(dll.size()));
            if (count && count<dll.size()) {
                dll.resize(count);
                controller->loadSettings(dll);
            }
            // v1 has no unsubscribe. Retain object and DLL before registration
            // because even a partially successful attach can publish callbacks.
            auto* lifetime = controller.release();
            keep_reference = true;
            if (!lifetime->attach(*api)) {
                replay::safety::disable("the host refused the callbacks");
                if (!api->log) return;
                constexpr char error[] = "Replay Editor callback registration failed";
                api->log(error, sizeof(error)-1);
            } else if (api->log) {
                // For a report from a player: which of the two halves is at work.
                auto get = reinterpret_cast<XiaohuGetModApi>(
                    GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api"));
                constexpr char whole[] = "Replay Editor ready";
                constexpr char part[] = "Replay Editor ready, without scenes: this host gives no API version 4 "
                                        "(XIAOHU_CAMERA_SUITE=1 switches it on)";
                if (get && get(4)) api->log(whole, sizeof(whole)-1);
                else api->log(part, sizeof(part)-1);
            }
        }
    });
    if (!keep_reference) FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
    return 0;
}
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH ||
        !GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api")) return TRUE;
    HMODULE reference = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(instance), &reference)) return FALSE;
    // Windows starts this thread after DLL initialization. Never wait here.
    HANDLE worker = CreateThread(nullptr, 0, start, reference, 0, nullptr);
    if (!worker) return FALSE;
    CloseHandle(worker);
    return TRUE;
}
