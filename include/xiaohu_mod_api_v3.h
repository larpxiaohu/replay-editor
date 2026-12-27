#pragma once
#include "xiaohu_mod_api_v2.h"
#ifdef __cplusplus
extern "C" {
#endif
#define XIAOHU_MOD_API_VERSION_3 3u
enum XiaohuUpdatePhase { XIAOHU_UPDATE_BEGIN=1, XIAOHU_UPDATE_END=2 };
enum XiaohuCallbackKindV3 { XIAOHU_GAME_UPDATE=7, XIAOHU_PRE_VIEW=8 };
typedef void (*XiaohuGameUpdateCallback)(uint64_t update_id, uint32_t phase, uint64_t timestamp_ns);
/* Frame-local main-view pose. Basis vectors are world-space unit vectors.
   Return 1 to apply the edited pose for this view. */
typedef struct XiaohuViewPose {
    float right[3], up[3], back[3], position[3], vertical_fov_degrees;
} XiaohuViewPose;
typedef int32_t (*XiaohuPreViewCallback)(uint64_t frame, XiaohuViewPose *pose);
enum XiaohuViewCapabilities {
    XIAOHU_VIEW_PRE_CULL = 1u,
    /* Culling still uses the game camera, so large moves can show missing objects. */
    XIAOHU_VIEW_DRAW_CONSTANTS = 2u,
    XIAOHU_VIEW_WITHOUT_TITLE_UI = 4u,
    /* The same on_pre_view callback runs at main viewport publication. */
    XIAOHU_VIEW_TITLE_PUBLISHER = 8u
};
typedef struct XiaohuModApiV3 {
    XiaohuModApiV2 prefix;
    /* Update-thread observation in an eligible local epoch. Registration
       requires an attached title with a verified tick hook. Subscription and
       epoch boundaries can truncate pairs. IDs are independent of Present. */
    int32_t (*on_game_update)(XiaohuGameUpdateCallback);
    /* NULL when no main-view override is available.
       Check before taking clock or input ownership for free camera. */
    int32_t (*on_pre_view)(XiaohuPreViewCallback);
    /* Read only if prefix size covers this member. Zero means unavailable. */
    uint32_t view_capabilities;
    /* Call from on_pre_view before returning 1. Applies only to this edited frame. */
    void (*present_without_title_ui)(void);
} XiaohuModApiV3;
/* Optional executable export xiaohu_frozen_step_v1. Older hosts lack it: resolve by name.
   While this mod holds the world still (set_clock(1, ..)), its clock goes on by one step of
   `seconds` in the title's next tick, once, and stands again; people, cars, physics, hair and
   clothes with it. 1/3000 to 1/30 of a second: the title knows no shorter step. 0 asks whether
   the last one is through. Call it from a callback of the mod that holds the clock; asked from
   on_pre_view, a step that is through is in the picture being made.
   Returns 1 = noted, or none waits; 0 = one still waits, ask again; -1 = refused. The end of
   the freeze takes back a step that still waits. */
typedef int32_t (*XiaohuFrozenStep)(float seconds);
/* Optional executable export xiaohu_frozen_hold_v1. Older hosts lack it: resolve by name.
   While this mod makes a film of the world it holds still, step by step: hold = 1, said anew
   for each view of the film, gives the title what the player held when the world was stopped
   (aim, fire, walking, throttle, brake, steering) in place of a pad at rest. 0, or about half
   a second without a word, lets it go. The mod's own on_input sees the pad as it is all along.
   Gone for good, until the next freeze, when the window loses the focus, a pad goes, the
   host's menu opens, or the player dies, changes seats or is no longer in play.
   Same callbacks as xiaohu_frozen_step_v1. Returns 1 = handed out; 0 = nothing is, or nothing
   was held; -1 = refused. */
typedef int32_t (*XiaohuFrozenHold)(uint32_t hold);
#ifdef __cplusplus
}
#endif
