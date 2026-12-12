// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "xiaohu_mod_api.h"

// Optional executable export xiaohu_on_present_v2. A successful registration
// replaces the subscriber's v1 registration. The host owns the payload and
// publishes its active swapchain colour space, or DXGI_COLOR_SPACE_CUSTOM.
typedef struct XiaohuPresentV2 {
    uint32_t size;
    XiaohuPresent frame;
    uint32_t color_space;
} XiaohuPresentV2;
typedef void (*XiaohuPresentCallbackV2)(const XiaohuPresentV2*);
typedef int32_t (*XiaohuOnPresentV2)(XiaohuPresentCallbackV2);
