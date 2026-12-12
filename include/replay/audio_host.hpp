// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/audio.hpp"
struct XiaohuModApi;

namespace replay::audio {
// Process-lifetime callback registration. Call from controller initialization.
// The capture starts disarmed. Gate it on confirmed local mode via set_local_session.
bool attach_audio(const XiaohuModApi* api);
Capture& host_capture();
}
