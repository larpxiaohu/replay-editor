// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// What a film of the clip will look like, drawn into the picture the player sees: depth of
// field from the depth the host hands out, then colour look, vignette, grain and bars.
// Nothing is made or recorded until one of them is asked for.
#include "replay/look.hpp"
#include "../overlay/overlay.h"
#include <cstdint>
#include <memory>

namespace replay::fx {
// Depth picture of the frame being shown. In NON_PIXEL_SHADER_RESOURCE, and left there.
struct DepthPicture {
    ID3D12Resource* resource{};
    unsigned width{}, height{};    // the part in use, from the upper left corner
    float nearMetres{}, farMetres{};
    float verticalFov{};           // radians
    bool inverted{};               // 1 at the near plane
};
struct Focus {
    float metres{5};
    float blurPercent{};           // 100: 24 pixels of a 1080 line picture, far behind the focus
    float sharpMetres{};           // stays sharp this far before and behind (a body has depth)
};
struct LiveLook {
    Grade grade{};
    double barAspect{};            // 0: no bars
    unsigned grain{};              // 0, or the strength the film gets
    unsigned filmWidth{}, filmHeight{}; // 0: the film has the shape of the picture
    uint64_t seed{};
    float outside{.3f};            // what the film leaves out stays visible, darker (1: as it is)
    bool any() const noexcept { return !gradeIsIdentity(grade) || barAspect > 0 || grain; }
};
class LookPass {
public:
    LookPass();
    ~LookPass();
    LookPass(const LookPass&) = delete;
    LookPass& operator=(const LookPass&) = delete;
    // Once per Present, before the calls below.
    void begin();
    // Make the shaders ahead, on another thread.
    void warm(const overlay::Frame&);
    // S_OK drawn, S_FALSE left out this time (not ready yet, or nothing to do). `exact`, for a
    // film, waits instead. `pictureAspect` is the title's picture inside the window, 0: all of it.
    HRESULT focus(const overlay::Frame&, const DepthPicture&, const Focus&, double pictureAspect, bool exact);
    HRESULT look(const overlay::Frame&, const LiveLook&, double pictureAspect, bool exact);
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
