#pragma once

#include <windows.h>
#include "xiaohu_mod_api.h"

// Called by editor startup before registering any callbacks.
inline const XiaohuModApi* ReplayEditorHostApi() noexcept {
    auto get = reinterpret_cast<XiaohuGetModApi>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api"));
    if (!get) return nullptr;
    const auto* api = get(XIAOHU_MOD_API_VERSION);
    if (!api || api->version != XIAOHU_MOD_API_VERSION ||
        api->size < offsetof(XiaohuModApi, on_submitted)) return nullptr;
    return api;
}
