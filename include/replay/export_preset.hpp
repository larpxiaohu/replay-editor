// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>

namespace replay::exporting {
enum class Preset { original, hd, qhd, uhd30, uhd60, vertical, archive, hevcHdr10, av1Hdr10 };
struct PresetInfo {
    const char* label;
    const char* suffix;
    unsigned width, height, fps;
};
inline constexpr std::array<PresetInfo, 9> presets{{
    {"Use export plan settings", "", 0, 0, 0},
    {"1080p60", "1080p60", 1920, 1080, 60},
    {"1440p60", "1440p60", 2560, 1440, 60},
    {"4K30", "4k30", 3840, 2160, 30},
    {"4K60", "4k60", 3840, 2160, 60},
    {"Vertical 1080 x 1920 (60 fps)", "vertical-1080x1920-60", 1080, 1920, 60},
    {"Lossless archive (FFV1, source size)", "archive", 0, 0, 0},
    {"HDR10 HEVC (source size)", "hdr10-hevc", 0, 0, 0},
    {"HDR10 AV1 (source size)", "hdr10-av1", 0, 0, 0},
}};
}
