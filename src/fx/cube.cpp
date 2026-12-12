// SPDX-License-Identifier: GPL-3.0-only
#include "cube.h"
#include <cmath>
#include <locale>
#include <sstream>
#include <string>
#include <utility>

namespace replay::fx {
bool readCube(std::istream& input, Cube& output) {
    Cube cube;
    bool hasMin = false, hasMax = false;
    std::string line;
    while (std::getline(input,line)) {
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.resize(comment);
        std::istringstream fields(line);
        fields.imbue(std::locale::classic());
        std::string token;
        if (!(fields >> token)) continue;
        if (token == "TITLE" && cube.texels.empty()) continue;
        if (token == "LUT_3D_SIZE") {
            if (cube.size || !(fields >> cube.size) || cube.size < 2 || cube.size > 128) return false;
            cube.texels.reserve(size_t(cube.size)*cube.size*cube.size);
        } else {
            std::array<float,3> rgb;
            if (token == "DOMAIN_MIN" || token == "DOMAIN_MAX") {
                bool& seen = token == "DOMAIN_MIN" ? hasMin : hasMax;
                if (seen || !cube.texels.empty()) return false;
                seen = true;
            } else {
                if (!cube.size || cube.texels.size() >= size_t(cube.size)*cube.size*cube.size) return false;
                fields.clear();
                fields.seekg(0);
            }
            for (float& channel : rgb)
                if (!(fields >> channel) || !std::isfinite(channel)) return false;
            if (token == "DOMAIN_MIN") cube.domainMin = rgb;
            else if (token == "DOMAIN_MAX") cube.domainMax = rgb;
            else cube.texels.push_back({rgb[0],rgb[1],rgb[2],1});
        }
        if (fields >> token) return false;
    }
    if (input.bad() || !input.eof() || !cube.size ||
        cube.texels.size() != size_t(cube.size)*cube.size*cube.size) return false;
    for (size_t i=0; i<3; ++i)
        if (cube.domainMin[i] >= cube.domainMax[i]) return false;
    output = std::move(cube);
    return true;
}
}
