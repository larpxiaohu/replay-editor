#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define XIAOHU_MOD_API_VERSION 1u
/* Resolve xiaohu_get_mod_api from the main executable. NULL when disabled or
   version is unknown. Each registration returns 1 on success or 0 for NULL
   or full (16 subscribers per event). Callbacks have process lifetime.
   No callback may unwind, block, unload its module or re-enter the presenter. */
typedef struct XiaohuPresent {
    void *device, *queue, *back_buffer, *command_list;
    uint32_t width, height, format, buffer_index;
    uint64_t frame, timestamp_ns;
} XiaohuPresent;
/* Borrowed D3D12 objects on the renderer thread. Back buffer enters and leaves
   in PRESENT. Record only, never close or submit the host list. Use your own
   fence after submission before recycling mod-owned GPU resources. */
typedef void (*XiaohuPresentCallback)(const XiaohuPresent *);
typedef struct XiaohuPad {
    uint32_t buttons;
    float left_trigger, right_trigger, left_x, left_y, right_x, right_y;
} XiaohuPad;
typedef struct XiaohuInput {
    uint32_t kind, message; /* 1=Win32 keyboard/mouse, 2=GameInput pad reading */
    uintptr_t hwnd, wparam;
    intptr_t lparam;
    const XiaohuPad *pad;
} XiaohuInput;
/* Window, raw mouse or title input thread. Return nonzero to consume this
   event. 2 also lets the Windows pointer go until another answer. Older hosts
   take 2 for 1. */
typedef int32_t (*XiaohuInputCallback)(const XiaohuInput *);
typedef struct XiaohuAudio {
    const void *samples; /* borrowed interleaved PCM; NULL means silence */
    uint32_t frames, rate;
    uint16_t channels, block_align, bits, format; /* 1=PCM integer, 3=float */
    uint64_t timestamp_ns; /* first sample, same monotonic origin as Present */
} XiaohuAudio;
/* The Windows process-loopback worker supplies the mixed audio of the host
   process tree in stereo PCM16 at 48 kHz. Copy samples before returning. */
typedef void (*XiaohuAudioCallback)(const XiaohuAudio *);
typedef struct XiaohuModApi {
    uint32_t size, version;
    int32_t (*on_present)(XiaohuPresentCallback);
    int32_t (*on_input)(XiaohuInputCallback);
    int32_t (*on_audio)(XiaohuAudioCallback);
    uintptr_t (*title_address)(uint32_t rva, size_t bytes);
    int32_t (*read_title)(uint32_t rva, void *dst, size_t bytes);
    int32_t (*write_title)(uint32_t rva, const void *src, size_t bytes);
    /* 0=release, 1=pause, 2=scale multiplier, 3=fixed seconds per update.
       Returns zero if unavailable or invalid. */
    int32_t (*set_clock)(uint32_t mode, float value);
    void (*log)(const char *utf8, size_t length);
    /* Optional ABI tail. Check size before use. Called after the frame list is
       submitted. Schedule GPU readback on a worker. The queue is borrowed. */
    int32_t (*on_submitted)(void (*callback)(uint64_t frame, void *queue));
} XiaohuModApi;
typedef const XiaohuModApi *(*XiaohuGetModApi)(uint32_t version);
const XiaohuModApi *xiaohu_get_mod_api(uint32_t version);
#ifdef __cplusplus
}
#endif
