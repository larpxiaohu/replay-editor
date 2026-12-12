// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace replay::picture {
using Bytes = std::vector<std::uint8_t>;
class HardwareEncoder {
    struct State;
    std::unique_ptr<State> state_;

  public:
    HardwareEncoder();
    ~HardwareEncoder();
    // Returns an Annex B access unit with parameter sets and a single IDR picture.
    // An empty result selects BC1 for this extent.
    Bytes encode(const Bytes &, unsigned width, unsigned height, bool bgra);
};
Bytes decodeH264(const Bytes &, unsigned width, unsigned height);
} // namespace replay::picture
