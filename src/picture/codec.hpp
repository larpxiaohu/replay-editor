// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace replay::picture {
using Bytes = std::vector<std::uint8_t>;
inline constexpr unsigned max_dimension = 16384;
inline constexpr uint64_t max_pixels = 4096ull * 2160;
class HardwareEncoder {
    struct State;
    std::unique_ptr<State> state_;

  public:
    HardwareEncoder();
    ~HardwareEncoder();
    // Returns an Annex B access unit with parameter sets and a single IDR picture.
    // An empty result selects BC1 for this extent.
    Bytes encode(const Bytes &, unsigned width, unsigned height, bool bgra);
    void close();   // Ends the card's encoding session.
    void abandon(); // After a fault inside the encoder: never touch it again.
};
Bytes decodeH264(const Bytes &, unsigned width, unsigned height);
} // namespace replay::picture
