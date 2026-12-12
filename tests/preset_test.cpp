// SPDX-License-Identifier: GPL-3.0-only
#include "fx/preset_cube.h"
#include "fx/cube.h"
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
}
