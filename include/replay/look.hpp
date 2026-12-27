// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <algorithm>
#include <cmath>

namespace replay::fx {
enum class Look {
    original = 0, warm = 1, cool = 2, noir = 3, vintage = 4, highContrast = 5,
    sepia = 6, bleachBypass = 7, tealOrange = 8, vivid = 9, matte = 10, western = 11
};
inline constexpr size_t lookCount = 12;
struct Grade {
    Look look = Look::original;
    float intensity = 1.f;
    float saturation = 1.f;   // 0..2 (1 = neutral)
    float contrast = 1.f;     // 0.5..1.5 (1 = neutral)
    float brightness = 0.f;   // -0.3..0.3 (0 = neutral)
    float vignette = 0.f;     // 0..1 (0 = off)
};
using Rgb = std::array<float, 3>;
inline constexpr int presetEdge = 33;

inline bool gradeNeedsLut(const Grade& grade) noexcept {
    const bool hasLook = grade.look != Look::original && std::isfinite(grade.intensity) && grade.intensity > 0.f;
    const bool hasSat = std::isfinite(grade.saturation) && std::abs(grade.saturation - 1.f) > 1e-4f;
    const bool hasCon = std::isfinite(grade.contrast) && std::abs(grade.contrast - 1.f) > 1e-4f;
    const bool hasBri = std::isfinite(grade.brightness) && std::abs(grade.brightness) > 1e-4f;
    return hasLook || hasSat || hasCon || hasBri;
}

inline bool gradeIsIdentity(const Grade& grade) noexcept {
    return !gradeNeedsLut(grade) && (!std::isfinite(grade.vignette) || grade.vignette <= 1e-4f);
}

// Contrast round middle grey. Black, white and what lies between stay apart: a straight line
// through the middle would sink a dusk scene, most of it below .15, into black.
inline float contrastCurve(float x, float power) {
    x = std::clamp(x, 0.f, 1.f);
    return x < .5f ? .5f * std::pow(2.f * x, power) : 1.f - .5f * std::pow(2.f - 2.f * x, power);
}

// Original transforms for display-referred SDR RGB in [0,1]. Black stays black, but for the
// two looks that are a faded print (vintage, matte).
inline Rgb gradeColor(Rgb rgb, Grade grade) {
    const float y = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    const float lit = std::clamp(y * 4.f, 0.f, 1.f); // a tint comes with the light
    Rgb target = rgb;
    switch (grade.look) {
    case Look::warm: target = {rgb[0]*1.06f+lit*.02f, rgb[1], rgb[2]*.90f}; break;
    case Look::cool: target = {rgb[0]*.90f, rgb[1], rgb[2]*1.06f+lit*.02f}; break;
    case Look::noir: target.fill(contrastCurve(y, 1.2f)); break;
    case Look::vintage:
        target = {.64f*rgb[0]+.22f*y+.12f, .62f*rgb[1]+.22f*y+.09f, .58f*rgb[2]+.22f*y+.08f};
        break;
    case Look::highContrast:
        for (float& c : target) c = contrastCurve(c, 1.3f); // 1.4 left .05 only .02
        break;
    case Look::sepia:
        target = {.393f*rgb[0]+.769f*rgb[1]+.189f*rgb[2],
                  .349f*rgb[0]+.686f*rgb[1]+.168f*rgb[2],
                  .272f*rgb[0]+.534f*rgb[1]+.131f*rgb[2]};
        break;
    case Look::bleachBypass: {
        const float by = contrastCurve(y, 1.35f);
        target = {rgb[0]*.45f + by*.55f, rgb[1]*.45f + by*.55f, rgb[2]*.45f + by*.55f};
        break;
    }
    case Look::tealOrange: {
        const float shadow = std::clamp(1.f - y * 1.4f, 0.f, 1.f) * lit;
        const float hi = std::clamp(y * 1.3f - .2f, 0.f, 1.f);
        target = {rgb[0] + hi*.14f - shadow*.08f, rgb[1] + hi*.03f + shadow*.04f, rgb[2] - hi*.10f + shadow*.14f};
        break;
    }
    case Look::vivid:
        target = {y + (rgb[0] - y) * 1.35f, y + (rgb[1] - y) * 1.35f, y + (rgb[2] - y) * 1.35f};
        for (float& c : target) c = contrastCurve(c, 1.12f);
        break;
    case Look::matte:
        target = {rgb[0]*.84f + .08f, rgb[1]*.84f + .08f, rgb[2]*.82f + .09f};
        break;
    case Look::western:
        target = {.76f*rgb[0] + .28f*y + lit*.06f, .68f*rgb[1] + .26f*y + lit*.03f, .52f*rgb[2] + .20f*y};
        break;
    default: break;
    }
    if (grade.look != Look::original) {
        const float mix = std::isfinite(grade.intensity) ? std::clamp(grade.intensity,0.f,1.f) : 0.f;
        for (unsigned i=0; i<3; ++i) {
            const float graded = std::clamp(target[i],0.f,1.f);
            rgb[i] = mix == 1.f ? graded : rgb[i] + mix * (graded-rgb[i]);
        }
    }
    const float sat = std::isfinite(grade.saturation) ? std::clamp(grade.saturation, 0.f, 2.f) : 1.f;
    const float con = std::isfinite(grade.contrast) ? std::clamp(grade.contrast, 0.5f, 1.5f) : 1.f;
    const float bri = std::isfinite(grade.brightness) ? std::clamp(grade.brightness, -0.3f, 0.3f) : 0.f;
    if (std::abs(sat - 1.f) > 1e-4f || std::abs(con - 1.f) > 1e-4f || std::abs(bri) > 1e-4f) {
        const float gy = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
        for (unsigned i = 0; i < 3; ++i) {
            float c = gy + (rgb[i] - gy) * sat;
            c = (c - .5f) * con + .5f + bri;
            rgb[i] = std::clamp(c, 0.f, 1.f);
        }
    }
    return rgb;
}
}
