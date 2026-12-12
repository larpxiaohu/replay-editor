// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../../include/replay/look.hpp"
#include <iomanip>
#include <locale>
#include <ostream>

namespace replay::fx {
inline void writePresetCube(std::ostream& out, Grade grade) {
    out.imbue(std::locale::classic());
    out << "LUT_3D_SIZE " << presetEdge << '\n' << std::setprecision(9);
    constexpr float step = 1.f / (presetEdge-1);
    for (int b=0; b<presetEdge; ++b)
        for (int g=0; g<presetEdge; ++g)
            for (int r=0; r<presetEdge; ++r) {
                const auto c = gradeColor({r*step,g*step,b*step},grade);
                out << c[0] << ' ' << c[1] << ' ' << c[2] << '\n';
            }
}
}
