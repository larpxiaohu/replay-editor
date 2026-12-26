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
    uint32_t reserved;
    /* Present when size >= 120. The depth picture of the frame shown, or NULL: none was asked
       for (xiaohu_picture_pass_v1), or the title ran no upscaler this frame. An ID3D12Resource in
       NON_PIXEL_SHADER_RESOURCE; leave it so. Use it in this callback's command list only. */
    void*    depth;
    uint32_t depth_width, depth_height;   /* the part in use, from the upper left corner */
    float    depth_near, depth_far;       /* metres */
    uint32_t depth_flags;                 /* 1: inverted, 1.0 at the near plane */
    float    vertical_fov;                /* radians */
    uint32_t picture_width, picture_height; /* the title's own picture; its shape inside the buffer */
} XiaohuPresentV2;

/* Optional executable export xiaohu_picture_pass_v1. Holds for the next few presents, so a
   module that needs it calls it in every Present callback. Returns the flags understood. */
enum XiaohuPicturePass {
    XIAOHU_PICTURE_CHANGED = 1u << 0, /* the module changes the whole picture: no generated frames, which would lack it */
    XIAOHU_PICTURE_DEPTH   = 1u << 1, /* the module needs XiaohuPresentV2::depth */
    XIAOHU_PICTURE_FILMED  = 1u << 2  /* the module films the picture: no frame counter or notice of the host in it */
};
typedef uint32_t (*XiaohuPicturePassV1)(uint32_t flags);
typedef void (*XiaohuPresentCallbackV2)(const XiaohuPresentV2*);
typedef int32_t (*XiaohuOnPresentV2)(XiaohuPresentCallbackV2);
