// SPDX-License-Identifier: GPL-3.0-only
#include "replay/fault_guard.hpp"
#include "replay/audio_host.hpp"
#include "xiaohu_mod_api.h"
#include <cstddef>

namespace replay::audio {
Capture& host_capture() {
    // The v1 ABI retains subscribers for the process lifetime.
    static auto* capture = new Capture;
    return *capture;
}
namespace {
void capture_audio(const XiaohuAudio* block) {
    if (!host_capture().enabled() || !block || !block->channels || block->block_align != block->channels * (block->bits / 8))
        return;
    Encoding enc;
    if (block->format == 3 && block->bits == 32) enc = Encoding::f32;
    else if (block->format == 1) {
        switch (block->bits) {
        case 8: enc = Encoding::u8; break;
        case 16: enc = Encoding::s16; break;
        case 24: enc = Encoding::s24; break;
        case 32: enc = Encoding::s32; break;
        default: return;
        }
    } else return;
    host_capture().append_submission({block->samples,block->frames,block->rate,block->channels,enc,block->timestamp_ns});
}
}
bool attach_audio(const XiaohuModApi* api) {
    if (!api || api->version != XIAOHU_MOD_API_VERSION ||
        api->size < offsetof(XiaohuModApi,on_audio) + sizeof(api->on_audio) || !api->on_audio)
        return false;
    static std::mutex init_mutex;
    static bool registered = false;
    std::lock_guard<std::mutex> lock(init_mutex);
    if (!registered) {
        host_capture();
        registered = api->on_audio([](const XiaohuAudio* block) {
            safety::guard([&] { capture_audio(block); });
        }) != 0;
    }
    return registered;
}
}
