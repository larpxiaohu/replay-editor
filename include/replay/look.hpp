// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <algorithm>
#include <cmath>

namespace replay::fx {
enum class Look { original, warm, cool, noir, vintage, highContrast };
struct Grade {
    Look look = Look::original;
    float intensity = 1.f;
};
using Rgb = std::array<float, 3>;
inline constexpr int presetEdge = 33;

// Original transforms for display-referred SDR RGB in [0,1].
inline Rgb gradeColor(Rgb rgb, Grade grade) {
    const float y = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    Rgb target = rgb;
    switch (grade.look) {
    case Look::warm: target = {rgb[0]*1.06f+.02f, rgb[1], rgb[2]*.90f}; break;
    case Look::cool: target = {rgb[0]*.90f, rgb[1], rgb[2]*1.06f+.02f}; break;
    case Look::noir: target.fill((y-.5f)*1.2f+.5f); break;
    case Look::vintage:
        target = {.64f*rgb[0]+.22f*y+.12f, .62f*rgb[1]+.22f*y+.09f, .58f*rgb[2]+.22f*y+.08f};
        break;
    case Look::highContrast:
        for (float& c : target) c = (c-.5f)*1.4f+.5f;
        break;
    default: return rgb;
    }
    const float mix = std::isfinite(grade.intensity) ? std::clamp(grade.intensity,0.f,1.f) : 0.f;
    for (unsigned i=0; i<3; ++i) {
        const float graded = std::clamp(target[i],0.f,1.f);
        rgb[i] = mix == 1.f ? graded : rgb[i] + mix * (graded-rgb[i]);
    }
    return rgb;
}
}
