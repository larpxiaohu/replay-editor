/*
 * VIctory Mod Host ABI v4 — Merged Scene Capture, Pose, World Theatre,
 * Vehicle Paint/Crowds & Director Queries Header
 *
 * Wave 4 Integration Change List (re-host-int2, 2026-12-15):
 *   - Base: post/re-host-int (023d088ca = dae54cfb5 + re-cam-visual temporal camera fix).
 *   - Merged post/re-paint-crowd (7c3b91161):
 *       * XIAOHU_SCENE_VEHICLE_PAINT_EXT (1u << 7), XIAOHU_SCENE_CROWDS_AND_PROPS (1u << 8)
 *       * XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT (1u << 7), XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS (1u << 8)
 *       * enum XiaohuVehiclePaintExtFlags, enum XiaohuVehicleWheelFlags
 *       * struct XiaohuVehiclePaintExt (160 bytes, align 4) — lossless comp30 vehicle paint/livery/mods
 *       * struct XiaohuVehicleWheelState (72 bytes, align 4) — wheel steer/spin/angular_vel
 *       * XiaohuSceneSnapshot tail appended at offsets 128..152 (vehicle_paints @ +128,
 *         vehicle_wheels @ +136, capture_cost_us @ +144, prop_count @ +148,
 *         parked_vehicle_count @ +150; sizeof == 152, align 8)
 *       * XiaohuModApiV4::puppet_set_vehicle_paint at offset 216
 *       * Puppet budget raised 64 -> 128; pose capture/override raised 16 -> 32
 *   - Appended Director host additions (re-director.md, re-indexed after paint-crowd):
 *       * XIAOHU_SCENE_DIRECTOR_QUERIES (1u << 9)  — advertised (query_model_valid + list_weather_hashes)
 *       * XIAOHU_SCENE_PUPPET_ANIM      (1u << 10) — reserved (NOT advertised; slot +240 returns 0)
 *       * XIAOHU_SCENE_CALENDAR_RESTORE (1u << 11) — advertised (host saves/restores CALENDAR_RVA on teardown)
 *       * XiaohuModApiV4::query_model_valid    at offset 224 (CModelInfo::ByHash64 0x000BF810, [mi+0x99]&7)
 *       * XiaohuModApiV4::list_weather_hashes  at offset 232 (ptr [0x0AB45EB8] stride 0x38, count u32 [0x0AB45E80])
 *       * XiaohuModApiV4::puppet_play_anim     at offset 240 (reserved, returns 0 unsupported)
 *       * sizeof(XiaohuModApiV4) == 248 then (264 since the props, below)
 *
 * Props (26 Dec 2026): cap 1u << 12, XiaohuAttachSlot, PROP_ATTACH, HIDE_LIVE_TWIN,
 *   puppet_snap_to_ground @ +248, puppet_snap_result @ +256; sizeof(XiaohuModApiV4) == 264.
 *
 * Animations (26 Dec 2026): caps 1u << 10 and 1u << 13, XiaohuAnimRequest / XiaohuAnimStatus /
 *   XiaohuAnimClipInfo, puppet_play_clip @ +264 .. anim_list_clips @ +304;
 *   sizeof(XiaohuModApiV4) == 312. puppet_play_anim (+240) works now, too.
 *
 * Wave 3 Integration Change List (re-host-int, 2026-12-15):
 *   - Base: post/re-scene-host (ba0731d88): XiaohuSceneEnterResult (-1 NOT_READY,
 *     0 REFUSED, 1 OK), live atomic view_capabilities/scene_capabilities updates.
 *   - Kept post/re-pose-host (6cf6f9e4e) layout verbatim:
 *       * XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS = 1u << 5
 *       * enum XiaohuPuppetPoseFlags (AUTO / DUAL_BANK / ACCUM_ONLY)
 *       * XiaohuSceneSnapshot::entity_bone_layouts at offset 104
 *   - Appended post/re-theatre-host (9353fab80) additions after pose fields:
 *       * XIAOHU_SCENE_APPEARANCE (1u << 5), XIAOHU_SCENE_THEATRE_ISOLATION (1u << 6)
 *       * XIAOHU_SNAPSHOT_HAS_APPEARANCE (1u << 6)
 *       * XIAOHU_THEATRE_SUPPRESS_SPAWNS (1u << 4), FREEZE_AMBIENT (1u << 5), CLEAR_AMBIENT (1u << 6)
 *       * enum XiaohuAppearanceFlags & struct XiaohuEntityAppearance (48 bytes, align 4)
 *       * XiaohuSceneSnapshot::appearance_count @ +112, reserved_appearance @ +116, appearances @ +120
 *       * XiaohuModApiV4::puppet_set_appearance @ +208
 */
#pragma once
#include "xiaohu_mod_api_v3.h"
#ifdef __cplusplus
extern "C" {
#endif

#define XIAOHU_MOD_API_VERSION_4 4u

#define XIAOHU_VEHICLE_PAINT_MAX_MODS 24u
#define XIAOHU_VEHICLE_WHEEL_MAX       8u

enum XiaohuCallbackKindV4 {
    XIAOHU_SCENE_CAPTURE = 9
};

enum XiaohuSceneCaps {
    XIAOHU_SCENE_ENTITY_CAPTURE    = 1u << 0,  /* coherent per-tick entity/world snapshot */
    XIAOHU_SCENE_POSE_CAPTURE      = 1u << 1,  /* skeleton pose finalizer capture */
    XIAOHU_SCENE_PUPPET_PLAYBACK   = 1u << 2,  /* host-owned inert puppet spawn/pose/delete */
    XIAOHU_SCENE_POSE_OVERRIDE     = 1u << 3,  /* pre-skinning puppet bone QTS injection */
    XIAOHU_SCENE_WORLD_THEATRE     = 1u << 4,  /* save gate + density/script theatre controls */
    XIAOHU_SCENE_APPEARANCE        = 1u << 5,  /* vehicle paint/dirt/doors/lights/tyres + ped outfit */
    XIAOHU_SCENE_THEATRE_ISOLATION = 1u << 6,  /* script pause, spawn funnel gate, ambient freeze */
    XIAOHU_SCENE_VEHICLE_PAINT_EXT = 1u << 7,  /* lossless comp30 vehicle paint/livery/mods */
    XIAOHU_SCENE_CROWDS_AND_PROPS  = 1u << 8,  /* parked vehicles, nearby props, wheel state, 128 puppets */
    XIAOHU_SCENE_DIRECTOR_QUERIES  = 1u << 9,  /* query_model_valid + list_weather_hashes */
    XIAOHU_SCENE_PUPPET_ANIM       = 1u << 10, /* the title's own clips: puppet_play_clip, _stop_clip, _clip_status */
    XIAOHU_SCENE_CALENDAR_RESTORE  = 1u << 11, /* host-side calendar save/restore on exit/fault/epoch-loss */
    XIAOHU_SCENE_PROP_PUPPETS      = 1u << 12, /* ACTOR_PROP in puppet_create, attach slots, puppet_snap_* */
    XIAOHU_SCENE_ANIM_CATALOGUE    = 1u << 13  /* anim_dict_exists, anim_list_dicts, anim_list_clips */
};

enum XiaohuAnimFlags {
    XIAOHU_ANIM_LOOP            = 1u << 0,
    XIAOHU_ANIM_HOLD_LAST_FRAME = 1u << 1  /* without LOOP: stay in the last picture of the clip */
};

enum XiaohuAnimState {
    XIAOHU_ANIM_REFUSED  = -1, /* see XiaohuAnimStatus::refusal */
    XIAOHU_ANIM_NONE     = 0,
    XIAOHU_ANIM_LOADING  = 1,
    XIAOHU_ANIM_PLAYING  = 2,
    XIAOHU_ANIM_FINISHED = 3   /* played once to its end */
};

enum XiaohuAnimRefusal {
    XIAOHU_ANIM_NO_SUCH_DICT  = 1,
    XIAOHU_ANIM_NO_SUCH_CLIP  = 2,
    XIAOHU_ANIM_LOAD_TIMEOUT  = 3,
    XIAOHU_ANIM_NOT_A_PERSON  = 4,
    XIAOHU_ANIM_IN_VEHICLE    = 5,
    XIAOHU_ANIM_ACTOR_GONE    = 6,
    XIAOHU_ANIM_TITLE_SAID_NO = 7,
    XIAOHU_ANIM_BAD_REQUEST   = 8,
    XIAOHU_ANIM_TOO_MANY      = 9,  /* 32 people at a time */
    XIAOHU_ANIM_UNSUPPORTED   = 10
};

#define XIAOHU_ANIM_NAME_LEN 56u

enum XiaohuActorKind {
    XIAOHU_ACTOR_PED     = 1,
    XIAOHU_ACTOR_VEHICLE = 2,
    XIAOHU_ACTOR_PROP    = 3  /* creatable when XIAOHU_SCENE_PROP_PUPPETS is advertised, capture-only before */
};

enum XiaohuSnapshotFlags {
    XIAOHU_SNAPSHOT_HAS_CALENDAR          = 1u << 0,
    XIAOHU_SNAPSHOT_HAS_WEATHER           = 1u << 1,
    XIAOHU_SNAPSHOT_HAS_BONES_ACCUM       = 1u << 2, /* Bank 2 object-space QTS */
    XIAOHU_SNAPSHOT_HAS_BONES_LOCAL       = 1u << 3, /* Bank 1 local-space QTS */
    XIAOHU_SNAPSHOT_TRUNCATED             = 1u << 4, /* bounded host ring cap reached */
    XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS      = 1u << 5, /* entity_bone_layouts[entity_count] valid */
    XIAOHU_SNAPSHOT_HAS_APPEARANCE        = 1u << 6, /* parallel `appearances` array populated */
    XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT = 1u << 7, /* parallel `vehicle_paints[entity_count]` valid */
    XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS    = 1u << 8  /* parallel `vehicle_wheels[entity_count]` valid */
};

enum XiaohuPuppetPoseFlags {
    XIAOHU_PUPPET_POSE_AUTO             = 0u,      /* infer dual-bank (2*M+1) vs accum-only (M) */
    XIAOHU_PUPPET_POSE_BONES_DUAL_BANK  = 1u << 0, /* bones = [Bank1(M) | Root(1) | Bank2(M)] */
    XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY = 1u << 1, /* bones = Bank2(M) only */
    XIAOHU_PUPPET_POSE_PROP_ATTACH      = 1u << 2, /* PROP only: held by parent_puppet_id at seat_or_slot
                                                      (XiaohuAttachSlot); transform is relative to that bone */
    XIAOHU_PUPPET_POSE_WHEELS           = 1u << 3, /* VEHICLE only: parent_puppet_id holds how its wheels are.
                                                      Lowest 16 bits: steering of the front wheels, signed,
                                                      1/10000 rad, to the left. Then, with WHEEL_RATES, 12 bits
                                                      for each of the first four wheels: how fast it turns,
                                                      signed, 1/10 rad/s, forward positive. Older hosts do not
                                                      look at either. */
    XIAOHU_PUPPET_POSE_WHEEL_RATES      = 1u << 4
};

enum XiaohuAttachSlot {
    XIAOHU_ATTACH_RIGHT_HAND = 1,
    XIAOHU_ATTACH_LEFT_HAND  = 2,
    XIAOHU_ATTACH_HEAD       = 3,
    XIAOHU_ATTACH_CHEST      = 4,
    XIAOHU_ATTACH_BODY       = 5  /* the actor itself, no bone */
};

enum XiaohuEntityFlags {
    XIAOHU_ENTITY_IS_LOCAL_PLAYER = 1u << 0,
    XIAOHU_ENTITY_IS_PUPPET       = 1u << 1,
    XIAOHU_ENTITY_HAS_OUTFIT      = 1u << 2,
    XIAOHU_ENTITY_HAS_LIGHTS      = 1u << 3,
    XIAOHU_ENTITY_IS_ANIMAL       = 1u << 4  /* PED only: a bird, a fish, a dog */
};

enum XiaohuPuppetDescFlags {
    XIAOHU_PUPPET_DESC_CLONE_PLAYER = 1u << 0, /* PED only: CLONE_PED(PLAYER_PED_ID()) */
    XIAOHU_PUPPET_DESC_APPLY_OUTFIT = 1u << 1, /* PED only: apply outfit_or_flags once spawned */
    XIAOHU_PUPPET_DESC_HIDE_LIVE_TWIN = 1u << 2 /* PROP only: hide the live object of this model at `initial` for the lease */
};

enum XiaohuTheatreFlags {
    XIAOHU_THEATRE_DEFAULT         = 0u,      /* save gate closed + puppet runtime */
    XIAOHU_THEATRE_SAVE_GATE       = 1u << 0, /* explicit save-gate request (always enforced) */
    XIAOHU_THEATRE_PAUSE_SCRIPTS   = 1u << 1, /* pause game scripts except host puppet thread & promise drainer */
    XIAOHU_THEATRE_ZERO_DENSITY    = 1u << 2, /* zero ambient ped/vehicle density each tick */
    XIAOHU_THEATRE_HIDE_PLAYER     = 1u << 3, /* hide/freeze live local player during lease */
    XIAOHU_THEATRE_SUPPRESS_SPAWNS = 1u << 4, /* gate traffic/parked/ped population spawn funnels */
    XIAOHU_THEATRE_FREEZE_AMBIENT  = 1u << 5, /* hide/freeze nearby live ambient actors (restored on exit) */
    XIAOHU_THEATRE_CLEAR_AMBIENT   = 1u << 6  /* optional CLEAR_AREA sweep (destructive; off by default) */
};

enum XiaohuSceneEnterResult {
    XIAOHU_SCENE_ENTER_IN_MISSION = -2, /* a mission is on; no scene until it is over */
    XIAOHU_SCENE_ENTER_NOT_READY = -1, /* world still loading / not settled, or the title is saving; safe to retry */
    XIAOHU_SCENE_ENTER_REFUSED   =  0, /* invalid args, epoch mismatch, or busy */
    XIAOHU_SCENE_ENTER_OK        =  1  /* lease acquired (*out_lease_id != 0) */
};

enum XiaohuAppearanceFlags {
    XIAOHU_APPEAR_HAS_PAINT      = 1u << 0, /* primary/secondary/custom_color_rgba valid (comp30 bridge) */
    XIAOHU_APPEAR_HAS_DIRT       = 1u << 1, /* dirt_level valid */
    XIAOHU_APPEAR_HAS_DOORS      = 1u << 2, /* door_open_ratios[0..5] + door_present_mask valid */
    XIAOHU_APPEAR_HAS_LIGHTS     = 1u << 3, /* lights_byte valid */
    XIAOHU_APPEAR_HAS_TYRES      = 1u << 4, /* tyre_burst_flags valid */
    XIAOHU_APPEAR_HAS_PED_OUTFIT = 1u << 5  /* ped_outfit_id valid */
};

enum XiaohuVehiclePaintExtFlags {
    XIAOHU_PAINT_EXT_HAS_PALETTE   = 1u << 0, /* color_combo_idx, paint_byte0/2, palette_row_idx */
    XIAOHU_PAINT_EXT_HAS_TINT_VECS = 1u << 1, /* tint_scalar, tint_vec_a[3], tint_vec_b[3] */
    XIAOHU_PAINT_EXT_HAS_LIVERY    = 1u << 2, /* livery_index, livery_blend */
    XIAOHU_PAINT_EXT_HAS_PRESET    = 1u << 3, /* kit_hash, preset_hash */
    XIAOHU_PAINT_EXT_HAS_MODS      = 1u << 4, /* mod_hashes[0..mod_count] */
    XIAOHU_PAINT_EXT_HAS_SEED      = 1u << 5  /* entity_seed, variation_seed */
};

enum XiaohuVehicleWheelFlags {
    XIAOHU_WHEEL_HAS_STEER = 1u << 0,
    XIAOHU_WHEEL_HAS_SPIN  = 1u << 1, /* before 27 Dec 2026; says nothing, it was read at the wrong place */
    XIAOHU_WHEEL_SPIN_IS_RATE = 1u << 2 /* spin_rad = pi + rate * XIAOHU_WHEEL_RATE_SCALE (rad/s, forward
                                           positive): always inside one turn, so angles and rates blend alike */
};
#define XIAOHU_WHEEL_RATE_SCALE 0.0031415927f

/* 48 bytes, align 4 */
typedef struct XiaohuEntityAppearance {
    uint32_t appear_flags;        /* offset 0:  XiaohuAppearanceFlags bitmask */
    uint8_t  primary_color;       /* offset 4:  comp30 color_combo_idx bridge */
    uint8_t  secondary_color;     /* offset 5:  comp30 paint_byte0 bridge */
    uint8_t  lights_byte;         /* offset 6:  vehiclelights (0x9a9f9dd0) per-instance byte */
    uint8_t  door_present_mask;   /* offset 7:  bit i => door_open_ratios[i] valid (0..5) */
    uint32_t custom_color_rgba;   /* offset 8:  packed (paint_byte2, livery_index, entity_seed) bridge */
    float    dirt_level;          /* offset 12: vehicle dirt/wear scalar [0.0, 1.0] (col01+0x294) */
    float    door_open_ratios[6]; /* offset 16: doors 0..5 open ratios [0.0, 1.0] */
    uint32_t tyre_burst_flags;    /* offset 40: bit i => wheel i burst (0..7) */
    uint32_t ped_outfit_id;       /* offset 44: PedClothes effective ID */
} XiaohuEntityAppearance;

/* 160 bytes, align 4 */
typedef struct XiaohuVehiclePaintExt {
    uint32_t paint_flags;                          /* offset 0:  XiaohuVehiclePaintExtFlags */
    uint8_t  color_combo_idx;                      /* offset 4:  [comp30 + 0x61] primary body colour-combo index */
    uint8_t  paint_byte0;                          /* offset 5:  [comp30 + 0x60] paint/tint layer byte 0 */
    uint8_t  paint_byte2;                          /* offset 6:  [comp30 + 0x62] livery/tag colour byte 2 */
    int8_t   livery_index;                         /* offset 7:  [comp30 + 0x518] (-1 if none) */
    uint16_t entity_seed;                          /* offset 8:  [veh + 0xf8] entity variation seed */
    uint8_t  mod_count;                            /* offset 10: <= XIAOHU_VEHICLE_PAINT_MAX_MODS (24) */
    uint8_t  color_combo_count;                    /* offset 11: valid colour-combo count (clamped to 255) */
    uint32_t variation_seed;                       /* offset 12: [comp30 + 0x2c] */
    uint32_t palette_row_idx;                      /* offset 16: [comp30 + 0x64] per-entity GPU palette pool slot handle (never copied across vehicles) */
    uint32_t kit_hash;                             /* offset 20: [comp30 + 0x2e0] */
    uint32_t preset_hash;                          /* offset 24: [comp30 + 0x2e4] (fallback [comp13 + 0x140]) */
    float    tint_scalar;                          /* offset 28: [comp30 + 0x34] */
    float    tint_vec_a[3];                        /* offset 32: [comp30 + 0x38..+0x43] */
    float    tint_vec_b[3];                        /* offset 44: [comp30 + 0x44..+0x4f] */
    float    livery_blend;                         /* offset 56: [comp30 + 0x51c] */
    uint32_t reserved;                             /* offset 60: 0 */
    uint32_t mod_hashes[XIAOHU_VEHICLE_PAINT_MAX_MODS]; /* offset 64: active mod/extra/swatch hashes */
} XiaohuVehiclePaintExt;

/* 72 bytes, align 4 */
typedef struct XiaohuVehicleWheelState {
    uint8_t  wheel_count;                       /* offset 0:  valid wheels (0..=8) */
    uint8_t  wheel_flags;                       /* offset 1:  XiaohuVehicleWheelFlags */
    uint16_t reserved;                          /* offset 2:  0 */
    float    steer_rad[XIAOHU_VEHICLE_WHEEL_MAX]; /* offset 4:  signed wheel steer angle (rad, +left / -right) */
    float    spin_rad[XIAOHU_VEHICLE_WHEEL_MAX];  /* offset 36: see XIAOHU_WHEEL_SPIN_IS_RATE */
    float    angular_vel;                       /* offset 68: the fastest wheel, rad/s (with SPIN_IS_RATE) */
} XiaohuVehicleWheelState;

/* 48 bytes, align 4 */
typedef struct XiaohuTransform {
    float axes[3][3];  /* right, forward, up basis rows in title convention */
    float pos[3];      /* unpacked world XYZ in metres */
} XiaohuTransform;

/* 48 bytes, align 4; matches retail QTS bank layout */
typedef struct XiaohuBoneQts {
    float quat[4];     /* XYZW unit quaternion */
    float trans[3];    /* XYZ translation */
    float pad0;
    float scale[3];    /* XYZ signed scale */
    float pad1;
} XiaohuBoneQts;

/* 96 bytes, align 8 */
typedef struct XiaohuEntitySample {
    uint64_t stable_id;       /* offset 0:  host-assigned generation-aware ID (never raw VA) */
    uint64_t model_hash;      /* offset 8:  64-bit model hash for REQUEST_MODEL / CREATE_* */
    uint32_t kind;            /* offset 16: XiaohuActorKind */
    uint32_t outfit_or_flags; /* offset 20: PedClothes ID / vehicle lights byte / flags */
    uint64_t parent_id;       /* offset 24: 0 or occupied vehicle / attach parent stable_id */
    int32_t  seat_or_slot;    /* offset 32: vehicle seat (-1 driver, -3 none) or attach slot */
    uint32_t bone_count;      /* offset 36: count of QTS entries in pose slice (0 if root-only) */
    uint32_t bone_offset;     /* offset 40: index into XiaohuSceneSnapshot::bones */
    uint32_t entity_flags;    /* offset 44: XiaohuEntityFlags bitmask */
    XiaohuTransform transform;/* offset 48: 48 bytes */
} XiaohuEntitySample;

/* 152 bytes, align 8 (append-only: base 0..104, pose +104, appearance +112..128, paint/crowd +128..152) */
typedef struct XiaohuSceneSnapshot {
    uint32_t size;                                 /* offset 0:   sizeof(XiaohuSceneSnapshot) == 152 */
    uint32_t flags;                                /* offset 4:   XiaohuSnapshotFlags bitmask */
    uint64_t session_epoch;                        /* offset 8:   verified local recording epoch */
    uint64_t tick_id;                              /* offset 16:  monotonic host snapshot tick */
    uint64_t timestamp_ns;                         /* offset 24:  same monotonic origin as Present */
    int32_t  calendar[8];                          /* offset 32:  calendar words from 0xab5cdc0 */
    uint32_t weather_from;                         /* offset 64:  active/origin weather hash or type */
    uint32_t weather_to;                           /* offset 68:  target weather hash or type */
    float    weather_blend;                        /* offset 72:  [0.0, 1.0] transition blend */
    uint32_t entity_count;                         /* offset 76:  number of entries in `entities` */
    const XiaohuEntitySample *entities;            /* offset 80:  owned host buffer (valid for callback) */
    uint32_t bone_count;                           /* offset 88:  number of entries in `bones` */
    const XiaohuBoneQts *bones;                    /* offset 96:  owned host buffer (NULL if bone_count==0) */
    /* Additive pose tail (present when size >= 112 and HAS_BONE_LAYOUTS is set): */
    const uint64_t *entity_bone_layouts;           /* offset 104: parallel [entity_count] layout hashes (NULL if absent) */
    /* Additive appearance tail (present when size >= 128 and HAS_APPEARANCE is set): */
    uint32_t appearance_count;                     /* offset 112: number of entries in `appearances` */
    uint32_t reserved_appearance;                  /* offset 116: reserved (0) */
    const XiaohuEntityAppearance *appearances;     /* offset 120: parallel to `entities` (NULL if 0) */
    /* Additive paint & crowd tail (present when size >= 152): */
    const XiaohuVehiclePaintExt *vehicle_paints;   /* offset 128: parallel [entity_count] (NULL if unset) */
    const XiaohuVehicleWheelState *vehicle_wheels; /* offset 136: parallel [entity_count] (NULL if unset) */
    uint32_t capture_cost_us;                      /* offset 144: per-tick snapshot gather duration (us) */
    uint16_t prop_count;                           /* offset 148: ACTOR_PROP entries in this snapshot */
    uint16_t parked_vehicle_count;                 /* offset 150: unoccupied non-puppet ACTOR_VEHICLE count */
} XiaohuSceneSnapshot;

/* Delivered on a host worker or script boundary with an immutable owned copy.
   Copy any needed data before returning; pointers are invalid after return. */
typedef void (*XiaohuSceneCaptureCallback)(const XiaohuSceneSnapshot *snapshot);

/* 72 bytes, align 8 */
typedef struct XiaohuPuppetDesc {
    uint32_t size;            /* offset 0:  sizeof(XiaohuPuppetDesc) == 72 */
    uint32_t kind;            /* offset 4:  XiaohuActorKind */
    uint64_t model_hash;      /* offset 8:  64-bit model hash (0 on PED => CLONE_PLAYER) */
    uint32_t outfit_or_flags; /* offset 16: PedClothes ID (if APPLY_OUTFIT) or vehicle flags */
    uint32_t desc_flags;      /* offset 20: XiaohuPuppetDescFlags bitmask */
    XiaohuTransform initial;  /* offset 24: 48 bytes */
} XiaohuPuppetDesc;

/* 88 bytes, align 8 */
typedef struct XiaohuPuppetPose {
    uint64_t puppet_id;         /* offset 0:  opaque host-owned handle (never raw pointer) */
    uint32_t visible;           /* offset 8:  0 = hidden, nonzero = visible */
    uint32_t bone_count;        /* offset 12: 0 = root transform only */
    XiaohuTransform transform;  /* offset 16: 48 bytes */
    const XiaohuBoneQts *bones; /* offset 64: optional pre-skinning QTS array */
    uint64_t parent_puppet_id;  /* offset 72: 0 = unseated, else target vehicle puppet_id */
    int32_t  seat_or_slot;      /* offset 80: -1 = driver, 0+ = passenger, -3 = unseated; PROP: XiaohuAttachSlot */
    uint32_t pose_flags;        /* offset 84: XiaohuPuppetPoseFlags bitmask; from bit
                                   XIAOHU_PUPPET_POSE_STEP_SHIFT on: how far the scene's own time went
                                   since the last frame, in tenths of a millisecond and one more
                                   (0: not said). Hair and loose clothes swing by it. */
} XiaohuPuppetPose;
#define XIAOHU_PUPPET_POSE_STEP_SHIFT 16
#define XIAOHU_PUPPET_POSE_STEP_JUMP  0xFFFFu /* the scene jumped, or begins */

/* 32 bytes. Hashes: Jenkins one-at-a-time of the lower-case name. */
typedef struct XiaohuAnimRequest {
    uint32_t size;        /* offset 0:  sizeof(XiaohuAnimRequest) == 32 */
    uint32_t dict_hash;   /* offset 4 */
    uint32_t clip_hash;   /* offset 8 */
    uint32_t flags;       /* offset 12: XiaohuAnimFlags */
    float    blend_in_s;  /* offset 16: 0 .. 10 seconds */
    float    blend_out_s; /* offset 20: 0 .. 10 seconds */
    float    rate;        /* offset 24: 0.05 .. 4, 1 = as made */
    float    start_phase; /* offset 28: 0 .. below 1 */
} XiaohuAnimRequest;

/* 32 bytes */
typedef struct XiaohuAnimStatus {
    uint32_t size;      /* offset 0:  sizeof(XiaohuAnimStatus) == 32 */
    int32_t  state;     /* offset 4:  XiaohuAnimState */
    uint32_t refusal;   /* offset 8:  XiaohuAnimRefusal when state is REFUSED */
    uint32_t dict_hash; /* offset 12 */
    uint32_t clip_hash; /* offset 16 */
    float    phase;     /* offset 20: 0 .. 1 */
    float    length_s;  /* offset 24 */
    uint32_t reserved;  /* offset 28 */
} XiaohuAnimStatus;

/* 64 bytes */
typedef struct XiaohuAnimClipInfo {
    uint32_t clip_hash;                  /* offset 0 */
    float    length_s;                   /* offset 4 */
    char     name[XIAOHU_ANIM_NAME_LEN]; /* offset 8: empty when the title kept no name */
} XiaohuAnimClipInfo;

/* 312 bytes, align 8 (additive tail from offset 208; offsets 0..208 unchanged) */
typedef struct XiaohuModApiV4 {
    XiaohuModApiV3 prefix;       /* offset 0:   144 bytes (size == 312, version == 4) */
    uint32_t scene_capabilities; /* offset 144: XiaohuSceneCaps bitmask */
    uint32_t reserved_v4;        /* offset 148: reserved (0) */

    /* 1. Coherent read-only capture (host gathers at verified script/pose boundary).
       max_hz == 0 means uncapped (every tick); max_pose_entities == 0 means root-only.
       Returns 1 on success, 0 on refusal/full. Unregister via kind XIAOHU_SCENE_CAPTURE. */
    int32_t (*on_scene_capture)(XiaohuSceneCaptureCallback cb, uint32_t max_hz,
                                uint32_t max_pose_entities);

    /* 2. Save-gated replay theatre lease (auto-cleaned on mod fault, unregister, or
       epoch loss). Refuses if expected_epoch == 0, mismatches current local epoch,
       a save is currently in flight, or another lease is active.
       Returns XIAOHU_SCENE_ENTER_OK (1) on success (*out_lease_id != 0),
       XIAOHU_SCENE_ENTER_NOT_READY (-1) if the world is still loading/settling
       (*out_lease_id == 0; caller may retry), or XIAOHU_SCENE_ENTER_REFUSED (0). */
    int32_t (*scene_enter)(uint64_t expected_epoch, uint32_t theatre_flags,
                           uint64_t *out_lease_id);
    /* Tears down all puppets owned by lease_id, restores saved calendar/weather/player,
       and reopens the save gate. Returns 1 on success, 0 if lease_id is invalid/exited. */
    int32_t (*scene_exit)(uint64_t lease_id);

    /* 3. Host-owned async puppets (script thread + GC mutator + 0x672280 handle capture).
       XIAOHU_ACTOR_PROP (3) needs XIAOHU_SCENE_PROP_PUPPETS (older hosts refuse it); at most
       64 props of the 128 puppets of a lease. Collision is off for every puppet.
       Returns 1 on enqueue (*out_puppet_id != 0), 0 on refusal. */
    int32_t (*puppet_create)(uint64_t lease_id, const XiaohuPuppetDesc *desc,
                             uint64_t *out_puppet_id);
    /* Returns 0 = pending, 1 = ready, -1 = failed/invalid/destroyed. */
    int32_t (*puppet_status)(uint64_t lease_id, uint64_t puppet_id);
    /* Returns 1 on enqueue/destroy, 0 if lease_id or puppet_id is invalid. */
    int32_t (*puppet_destroy)(uint64_t lease_id, uint64_t puppet_id);

    /* 4. Atomic per-frame pose + world staging (applied on next script tick).
       Pass calendar8 == NULL to leave calendar unchanged.
       Pass weather_from == 0 && weather_to == 0 to leave weather unchanged.
       Returns 1 on success, 0 on refusal/invalid arguments. */
    int32_t (*scene_apply_frame)(uint64_t lease_id, uint64_t sample_serial,
                                 const XiaohuPuppetPose *poses, uint32_t pose_count,
                                 const int32_t *calendar8,
                                 uint32_t weather_from, uint32_t weather_to,
                                 float weather_blend);

    /* 5. Additive appearance setter (offset 208; present when size >= 216).
       Stages vehicle paint/dirt/doors/lights/tyres or ped outfit for a host-owned
       puppet to be applied on the next script tick.
       Returns 1 on success, 0 on refusal/invalid arguments. */
    int32_t (*puppet_set_appearance)(uint64_t lease_id, uint64_t puppet_id,
                                     const XiaohuEntityAppearance *appearance);

    /* 6. Lossless comp30 vehicle paint/tint/livery/preset/mods setter (offset 216;
       present when size >= 224 and XIAOHU_SCENE_VEHICLE_PAINT_EXT is advertised).
       Returns 1 on success, 0 on refusal/invalid arguments. */
    int32_t (*puppet_set_vehicle_paint)(uint64_t lease_id, uint64_t puppet_id,
                                        const XiaohuVehiclePaintExt *paint);

    /* 7. Synchronous read-only model validity query (offset 224; present when
       size >= 232 and XIAOHU_SCENE_DIRECTOR_QUERIES is advertised).
       Checks CModelInfo::ByHash64 (0x000BF810) and [mi + 0x99] & 7 against kind
       (XIAOHU_ACTOR_PED => 6, XIAOHU_ACTOR_VEHICLE => 5, XIAOHU_ACTOR_PROP => 1, 3, 4, 7).
       Returns 1 if valid, 0 if unknown/wrong kind/zero hash, -1 if not ready. */
    int32_t (*query_model_valid)(uint64_t model_hash, uint32_t kind);

    /* 8. Read-only weather hash catalogue query (offset 232; present when
       size >= 240 and XIAOHU_SCENE_DIRECTOR_QUERIES is advertised).
       Reads pointer [0x0AB45EB8] (stride 0x38, count u32 [0x0AB45E80]), copies up to
       `capacity` nonzero u32 weather hashes into `out_hashes`, and returns total
       available nonzero count (0 if not ready). */
    uint32_t (*list_weather_hashes)(uint32_t *out_hashes, uint32_t capacity);

    /* 9. Short form of puppet_play_clip (offset 240; works when XIAOHU_SCENE_PUPPET_ANIM
       is advertised): blends of 0.25 s, from the start. Returns 1 when taken, else 0. */
    int32_t (*puppet_play_anim)(uint64_t lease_id, uint64_t puppet_id,
                                uint64_t anim_dict_hash, uint64_t anim_clip_hash,
                                uint32_t anim_flags, float rate);

    /* 10. Sets a ready prop that nobody holds down on what is below it, at most 10 m
       (offset 248; present when size >= 256 and XIAOHU_SCENE_PROP_PUPPETS is advertised).
       Returns 1 when noted for the next script tick, 0 on refusal. */
    int32_t (*puppet_snap_to_ground)(uint64_t lease_id, uint64_t puppet_id);

    /* 11. Its answer (offset 256; present when size >= 264), given once:
       0 = not yet, 1 = done and *out is the new place (stage it from now on; the host
       leaves the prop there while the staged transform stays the same),
       -1 = no ground found, or no such prop. */
    int32_t (*puppet_snap_result)(uint64_t lease_id, uint64_t puppet_id, XiaohuTransform *out);

    /* 12. Plays a clip of the title on a person of the scene (offset 264; this and the
       next two are present when size >= 288 and XIAOHU_SCENE_PUPPET_ANIM is advertised).
       The host loads the dictionary, checks that it holds the clip, starts it and lets the
       dictionary go at the end, at a stop, or when the scene is over. A new clip replaces
       the running one as soon as it is loaded. While a clip runs, bones staged for this
       person are ignored. Returns 1 when taken, or -(XiaohuAnimRefusal). */
    int32_t (*puppet_play_clip)(uint64_t lease_id, uint64_t puppet_id,
                                const XiaohuAnimRequest *request);
    /* 13. (offset 272) Blends the clip out. Returns 1, or 0 when none was asked for. */
    int32_t (*puppet_stop_clip)(uint64_t lease_id, uint64_t puppet_id, float blend_out_s);
    /* 14. (offset 280) Returns XiaohuAnimState; out may be NULL. */
    int32_t (*puppet_clip_status)(uint64_t lease_id, uint64_t puppet_id, XiaohuAnimStatus *out);

    /* 15. Catalogue (offsets 288, 296, 304; present when size >= 312 and
       XIAOHU_SCENE_ANIM_CATALOGUE is advertised). Needs no scene.
       1 = the title has this dictionary, 0 = no, -1 = not known yet, ask again. */
    int32_t (*anim_dict_exists)(uint32_t dict_hash);
    /* Copies up to `capacity` hashes in rising order; returns how many there are
       (0 = not known yet, ask again). */
    uint32_t (*anim_list_dicts)(uint32_t *out_hashes, uint32_t capacity);
    /* The clips of one dictionary: 1 = copied (*out_total = how many there are),
       0 = loading, ask again, below 0 = -(XiaohuAnimRefusal). One dictionary at a time. */
    int32_t (*anim_list_clips)(uint32_t dict_hash, XiaohuAnimClipInfo *out, uint32_t capacity,
                               uint32_t *out_total);
} XiaohuModApiV4;

#ifdef __cplusplus
}
#endif
