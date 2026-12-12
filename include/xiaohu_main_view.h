// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

// Optional xiaohu_on_main_view_v1 export. The host calls subscribers on the
// camera thread with an owned main-view copy before deriving culling/projection.
// Return 1 to commit the edited matrix/FOV to this view. v1 has no unsubscribe.
typedef struct XiaohuMainView {
    uint32_t size;
    char title_sha256[64]; // original image digest, lowercase hex
    float matrix[4][4], planes_fov_aspect[4];
    float elapsed_seconds;
    float mouse_x, mouse_y, turn_x, turn_y, roll, forward, right, up, zoom;
    uint32_t controls; // 1 fast, 2 slow, 4 analog sticks
} XiaohuMainView;
typedef int32_t (*XiaohuMainViewCallback)(XiaohuMainView*, void* user);
typedef int32_t (*XiaohuOnMainView)(XiaohuMainViewCallback, void* user);
