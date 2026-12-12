// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <istream>
#include <vector>

namespace replay::fx {
struct Cube {
    unsigned size = 0;
    std::array<float,3> domainMin{0,0,0}, domainMax{1,1,1};
    // R32G32B32A32_FLOAT volume, R varies fastest.
    std::vector<std::array<float,4>> texels;
};
// Reads a single 3D .cube table; on invalid input leaves output untouched.
bool readCube(std::istream& input, Cube& output);
}
