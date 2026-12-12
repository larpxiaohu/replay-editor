// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "surface.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace replay::color {
// ST 2084 maps absolute linear light (1 scRGB unit = 80 nits) to full-range PQ.
inline uint16_t pq16(float light) {
    if (!(light > 0.f)) return 0;
    double p = std::pow((std::min)(1.,light/125.),2610./16384.);
    return static_cast<uint16_t>(65535.*std::pow((3424./4096.+2413./128.*p) /
                                                 (1.+2392./128.*p),2523./32.)+.5);
}
inline void hdrRow(const uint8_t* src, uint8_t* dst, size_t width, DXGI_COLOR_SPACE_TYPE space) {
    for (size_t x=0; x<width; ++x, dst+=6) {
        uint16_t rgb[3];
        if (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
            uint32_t packed;
            std::memcpy(&packed,src,4);
            src+=4;
            for (unsigned c=0; c<3; ++c)
                rgb[c]=static_cast<uint16_t>((((packed>>(10*c))&1023)*65535+511)/1023);
        } else { // Linear scRGB. Transform before clamping negative/out-of-gamut values.
            uint16_t half[4];
            std::memcpy(half,src,8);
            src+=8;
            using DirectX::PackedVector::XMConvertHalfToFloat;
            float r=XMConvertHalfToFloat(half[0]), g=XMConvertHalfToFloat(half[1]), b=XMConvertHalfToFloat(half[2]);
            rgb[0]=pq16(.627404f*r+.329283f*g+.043313f*b);
            rgb[1]=pq16(.069097f*r+.919540f*g+.011363f*b);
            rgb[2]=pq16(.016391f*r+.088013f*g+.895596f*b);
        }
        std::memcpy(dst,rgb,sizeof(rgb));
    }
}
}
