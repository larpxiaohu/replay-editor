// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <dxgicommon.h>
#include <dxgiformat.h>

namespace replay::color {
inline DXGI_COLOR_SPACE_TYPE legacySpace(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    default: return DXGI_COLOR_SPACE_CUSTOM;
    }
}
inline bool supported(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) {
    switch (space) {
    case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
        return format == DXGI_FORMAT_R10G10B10A2_UNORM || legacySpace(format) == space;
    case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
        return format == DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:
        return format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return false;
    }
}
}
