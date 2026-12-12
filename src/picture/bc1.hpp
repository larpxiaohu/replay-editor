// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <climits>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace replay::picture::bc1 {
using RGB = std::array<int, 3>;
using Bytes = std::vector<std::uint8_t>;
inline unsigned pack(RGB c) { return ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3); }
inline RGB unpack(unsigned packed) {
    int r = (packed >> 11) & 31, g = (packed >> 5) & 63, b = packed & 31;
    return {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
}
inline auto palette(unsigned a, unsigned b) {
    std::array<RGB, 4> p{unpack(a), unpack(b)};
    for (int k = 0; k < 3; ++k) {
        p[2][k] = a > b ? (2 * p[0][k] + p[1][k]) / 3 : (p[0][k] + p[1][k]) / 2;
        p[3][k] = a > b ? (p[0][k] + 2 * p[1][k]) / 3 : 0;
    }
    return p;
}
inline size_t size(unsigned w, unsigned h) { return size_t((w + 3) / 4) * ((h + 3) / 4) * 8; }
// Little-endian BC1 blocks. Select endpoints along the widest RGB axis.
inline Bytes encode(const Bytes &rgba, unsigned w, unsigned h, bool bgra) {
    Bytes out(size(w, h));
    auto dst = out.data();
    for (unsigned y = 0; y < h; y += 4)
        for (unsigned x = 0; x < w; x += 4, dst += 8) {
            RGB lo{255, 255, 255}, hi{};
            std::array<RGB, 16> colors;
            for (unsigned i = 0; i < 16; ++i) {
                auto offset = (size_t(std::min(h - 1, y + i / 4)) * w + std::min(w - 1, x + i % 4)) * 4;
                auto &c = colors[i];
                c = {rgba[offset + (bgra ? 2 : 0)], rgba[offset + 1], rgba[offset + (bgra ? 0 : 2)]};
                for (int k = 0; k < 3; ++k) {
                    lo[k] = std::min(lo[k], c[k]);
                    hi[k] = std::max(hi[k], c[k]);
                }
            }
            int axis = 0;
            for (int k = 1; k < 3; ++k)
                if (hi[k] - lo[k] > hi[axis] - lo[axis])
                    axis = k;
            auto ends = std::minmax_element(colors.begin(), colors.end(),
                                            [axis](const RGB &l, const RGB &r) { return l[axis] < r[axis]; });
            uint16_t a = static_cast<uint16_t>(pack(*ends.first)),
                     b = static_cast<uint16_t>(pack(*ends.second));
            if (a < b)
                std::swap(a, b);
            auto p = palette(a, b);
            uint32_t indices = 0;
            for (unsigned i = 0; i < 16 && a != b; ++i) {
                int best = INT_MAX, index = 0;
                for (int n = 0; n < 4; ++n) {
                    int error = 0;
                    for (int k = 0; k < 3; ++k) {
                        auto d = colors[i][k] - p[n][k];
                        error += d * d;
                    }
                    if (error < best) {
                        best = error;
                        index = n;
                    }
                }
                indices |= uint32_t(index) << (2 * i);
            }
            std::memcpy(dst, &a, 2);
            std::memcpy(dst + 2, &b, 2);
            std::memcpy(dst + 4, &indices, 4);
        }
    return out;
}
inline Bytes decode(const Bytes &bytes, unsigned w, unsigned h) {
    Bytes out(size_t(w) * h * 4);
    auto src = bytes.data();
    for (unsigned y = 0; y < h; y += 4)
        for (unsigned x = 0; x < w; x += 4, src += 8) {
            auto p = palette(src[0] + 256u * src[1], src[2] + 256u * src[3]);
            uint32_t indices;
            std::memcpy(&indices, src + 4, 4);
            for (unsigned j = 0; j < 4 && y + j < h; ++j)
                for (unsigned i = 0; i < 4 && x + i < w; ++i) {
                    auto dst = out.data() + (size_t(y + j) * w + x + i) * 4;
                    auto c = p[(indices >> (2 * (j * 4 + i))) & 3];
                    std::copy(c.begin(), c.end(), dst);
                    dst[3] = 255;
                }
        }
    return out;
}
} // namespace replay::picture::bc1
