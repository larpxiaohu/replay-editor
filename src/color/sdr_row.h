// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "surface.h"

namespace replay::color {
inline uint8_t quantize(float v) {
    if (!(v > 0)) return 0; // Includes NaNs in a floating-point back buffer.
    return static_cast<uint8_t>((std::min)(v,1.f)*255.f + .5f);
}
inline uint8_t sdrByte(float light) {
    float v = light * (80.f/203.f);
    return quantize(v <= .0031308f ? 12.92f*v : 1.055f*std::pow(v,1.f/2.4f)-.055f);
}
inline const std::array<float,1024>& pqTable() {
    static const auto table = [] {
        std::array<float,1024> values{};
        for (unsigned i = 0; i < values.size(); ++i) {
            double p = std::pow(i/1023.,32./2523.);
            values[i] = static_cast<float>(125.*std::pow((std::max)(0.,p-3424./4096.) /
                                                         (2413./128.-2392./128.*p),16384./2610.));
        }
        return values;
    }();
    return table;
}
// Convert a high-depth readback row to full-range sRGB RGBA8. RGB clips
// outside the SDR gamut and above diffuse white. Alpha stays unassociated.
inline void sdrRow(const void* input, uint8_t* dst, size_t width, DXGI_COLOR_SPACE_TYPE space) {
    auto src = static_cast<const uint8_t*>(input);
    for (size_t x=0; x<width; ++x, dst+=4) {
        if (space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
            uint16_t pixel[4];
            std::memcpy(pixel,src,sizeof(pixel));
            src += sizeof(pixel);
            using DirectX::PackedVector::XMConvertHalfToFloat;
            for (unsigned c=0;c<3;++c) dst[c]=sdrByte(XMConvertHalfToFloat(pixel[c]));
            dst[3]=quantize(XMConvertHalfToFloat(pixel[3]));
        } else {
            uint32_t packed;
            std::memcpy(&packed,src,sizeof(packed));
            src += sizeof(packed);
            unsigned r=packed&1023, g=(packed>>10)&1023, b=(packed>>20)&1023;
            if (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                const auto& table=pqTable();
                float red=table[r], green=table[g], blue=table[b];
                dst[0]=sdrByte(1.660491f*red-.587641f*green-.072850f*blue);
                dst[1]=sdrByte(-.124550f*red+1.132900f*green-.008349f*blue);
                dst[2]=sdrByte(-.018151f*red-.100579f*green+1.118730f*blue);
            } else {
                dst[0]=quantize(r/1023.f);
                dst[1]=quantize(g/1023.f);
                dst[2]=quantize(b/1023.f);
            }
            dst[3]=static_cast<uint8_t>((packed>>30)*85);
        }
    }
}
}
