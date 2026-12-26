// SPDX-License-Identifier: GPL-3.0-only
#include "fx/preset_cube.h"
#include "fx/cube.h"
#include "replay/visible_part.hpp"
#include <cassert>
#include <sstream>

int main() {
    using namespace replay::fx;
    const Rgb neutral{.5f,.5f,.5f};
    const auto warm = gradeColor(neutral,{Look::warm,1});
    const auto cool = gradeColor(neutral,{Look::cool,1});
    assert(warm[0]>warm[1] && warm[1]>warm[2]);
    assert(cool[0]<cool[1] && cool[1]<cool[2]);
    const auto noir = gradeColor({1,0,0},{Look::noir,1});
    assert(noir[0]==noir[1] && noir[1]==noir[2]);
    for (auto look : {Look::original,Look::warm,Look::cool,Look::noir,Look::vintage,Look::highContrast}) {
        const Rgb sample{.25f,.5f,.75f};
        assert(gradeColor(sample,{look,0})==sample);
        const auto full = gradeColor(sample,{look,1});
        const auto half = gradeColor(sample,{look,.5f});
        std::stringstream stream;
        writePresetCube(stream,{look,.5f});
        Cube cube;
        assert(readCube(stream,cube) && cube.size==33);
        const auto texel = cube.texels[8+33*(16+33*24)];
        for (unsigned ch=0; ch<3; ++ch) {
            assert(std::abs(half[ch]-(sample[ch]+full[ch])*.5f)<1e-6f);
            assert(texel[ch]==half[ch]);
        }
    }
    // A dusk scene stays readable: what is dark stays apart from black, and black gets no tint.
    for (auto look : {Look::warm,Look::cool,Look::noir,Look::highContrast,Look::sepia,Look::bleachBypass,
                      Look::tealOrange,Look::vivid,Look::western}) {
        const auto black = gradeColor({0,0,0},{look,1});
        assert(black[0]==0 && black[1]==0 && black[2]==0);
        const auto light = [](const Rgb& c) { return .2126f*c[0]+.7152f*c[1]+.0722f*c[2]; };
        for (float v : {.05f,.1f,.15f}) {
            const auto dusk = gradeColor({v,v,v},{look,1});
            assert(light(dusk) > v*.45f && light(dusk) > light(gradeColor({v*.5f,v*.5f,v*.5f},{look,1})));
            for (float c : dusk) assert(std::abs(c-light(dusk)) < .06f);
        }
    }
    // A title at .82 of a 1080p film with 2.39 bars (138 lines each): above the lower one.
    using namespace replay::overlay;
    const auto part = visible_part(1920, 1080, 0, 0, 2.39);
    assert(std::abs(part.top*1080-138.3f) < 1 && part.left==0 && part.right==1);
    const auto title = text_place(part, 1920, 1080, 760, .82f*1080, 400, 75.6f);
    assert(title.x==760 && title.y+75.6f < 1080-138.3f && title.y > 700);
    // The same film out of a 21:9 window with the title's 16:9 picture in it: the sides count, too.
    const auto wide = visible_part(3440, 1440, 16./9, 16./9, 2.39);
    assert(std::abs(wide.left*3440-440) < 1 && std::abs(wide.top*1440-184.4f) < 1);
    assert(text_place(wide, 3440, 1440, 0, 700, 300, 100).x > 440);
    // Longer than the picture: both ends lose the same.
    assert(std::abs(text_place(wide, 3440, 1440, 0, 700, 3000, 100).x - 220) < 1);
    const auto whole = visible_part(1920, 1080, 16./9, 16./9, 0);
    assert(whole.whole() && text_place(whole, 1920, 1080, -5, 1070, 100, 50).y==1070);
}
