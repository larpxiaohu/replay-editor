// SPDX-License-Identifier: GPL-3.0-only
// Adapted for Xiaohu by VIctory contributors, 2026-12-11: isolated marker FOV constants from Redemption Editor src/editor_protocol.h.
#pragma once

namespace replay::freecam {
struct Vec3 {
    float x{}, y{}, z{};
};
constexpr float kMarkerFovMin = 10.0f;
constexpr float kMarkerFovMax = 100.0f;
constexpr float kMarkerFovDefault = 45.0f;
}
