// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// The title may draw 16:9 in the middle of a wider window. A picture shows it: every pixel
// beside that rectangle is exactly black, and the rectangle itself is not.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace replay::exporting {
// Columns to cut off on either side, 0 for a picture that fills its window.
inline unsigned findSideBars(const std::vector<uint8_t>& pixels, unsigned width, unsigned height,
                             size_t pixelBytes = 4, size_t colourBytes = 3) {
    if (!height || uint64_t(width) * 9 <= uint64_t(height) * 16 + 9 * 8 ||
        pixels.size() < size_t(width) * height * pixelBytes) return 0;
    const unsigned inner = (unsigned(uint64_t(height) * 16 / 9) + 1) & ~1u;
    const unsigned bar = (width - inner) / 2;
    const auto black = [&](unsigned x, unsigned y) {
        const auto* p = pixels.data() + (size_t(y) * width + x) * pixelBytes;
        return std::all_of(p, p + colourBytes, [](uint8_t v) { return !v; });
    };
    bool content = false;
    for (unsigned y = 0; y < height; ++y) {
        // Two columns at the seam may hold a blend of both.
        for (unsigned x = 0; x + 2 < bar; ++x)
            if (!black(x, y) || !black(width - 1 - x, y)) return 0;
        for (unsigned x = bar + 2; !content && x < bar + inner / 8; ++x)
            content = !black(x, y) || !black(width - 1 - x, y);
    }
    return content ? bar : 0;
}
// The same, where the shape of the title's picture is known: a film that begins with a fade
// from black shows nothing to find them by.
inline unsigned sideBarsOf(unsigned width, unsigned height, double pictureAspect) {
    if (!(pictureAspect > 0) || !(height * pictureAspect < double(width) - 8)) return 0;
    const unsigned inner = (unsigned(height * pictureAspect) + 1) & ~1u;
    return (width - inner) / 2;
}
// A look that lifts black must not lift them, too.
inline void keepSideBarsBlack(std::vector<uint8_t>& rgba, unsigned width, unsigned height, unsigned bar) {
    if (!bar || rgba.size() < size_t(width) * height * 4) return;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < bar; ++x)
            for (const unsigned at : {x, width - 1 - x})
                std::memset(rgba.data() + (size_t(y) * width + at) * 4, 0, 3);
}
// Cut them off an RGBA picture and return its new width.
inline unsigned cropSideBars(std::vector<uint8_t>& rgba, unsigned width, unsigned height) {
    const unsigned bar = findSideBars(rgba, width, height);
    if (!bar) return width;
    const unsigned inner = width - bar * 2;
    for (unsigned y = 0; y < height; ++y)
        std::memmove(rgba.data() + size_t(y) * inner * 4, rgba.data() + (size_t(y) * width + bar) * 4, size_t(inner) * 4);
    rgba.resize(size_t(inner) * height * 4);
    return inner;
}
}
