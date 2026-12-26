// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <cmath>

namespace replay::overlay {
// The part of the frame a film shows, 0..1: without the black sides of the title's picture,
// what the film's shape crops, and the cinema bars.
struct Visible {
    float left{}, top{}, right{1}, bottom{1};
    bool whole() const { return left <= 0 && top <= 0 && right >= 1 && bottom >= 1; }
};
// Aspects of 0 are none.
inline Visible visible_part(double width, double height, double pictureAspect, double filmAspect, double barAspect) {
    Visible part;
    if (!(width > 0) || !(height > 0)) return part;
    double w = width, h = height;
    for (const double aspect : {pictureAspect, filmAspect}) {
        if (!(aspect > 0) || !std::isfinite(aspect)) continue;
        w = (std::min)(w, h * aspect);
        h = (std::min)(h, w / aspect);
    }
    if (barAspect > 0 && std::isfinite(barAspect)) h = (std::min)(h, w / barAspect);
    // A rounded pixel cuts nothing.
    if (width - w >= 3) { part.left = float((1 - w / width) / 2); part.right = 1 - part.left; }
    if (height - h >= 3) { part.top = float((1 - h / height) / 2); part.bottom = 1 - part.top; }
    return part;
}

// Where a text of this size begins, in pixels, so that nothing of it is cut off.
struct TextPlace { float x, y; };
inline TextPlace text_place(const Visible& part, float width, float height, float x, float y, float textWidth, float textHeight) {
    if (part.whole()) return {x, y};
    const float margin = (part.bottom - part.top) * height * .02f;
    const auto inside = [margin](float at, float size, float low, float high) {
        low += margin; high -= margin;
        return size >= high - low ? (low + high - size) / 2 : (std::clamp)(at, low, high - size);
    };
    return {inside(x, textWidth, part.left * width, part.right * width),
            inside(y, textHeight, part.top * height, part.bottom * height)};
}
}
