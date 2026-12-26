// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// The beat of a piece of music, found from its sound alone.
#include "replay/audio.hpp"
#include <atomic>
#include <cstdint>
#include <vector>

namespace replay::audio {
struct BeatGrid {
    std::vector<float> beats;   // seconds of the file, rising
    unsigned bar{};             // index of the first beat that opens a bar (four beats each)
    float bpm{};                // 0: no beat was found
    float strength{};           // 0 to 1: how sure
};
struct Waveform {
    static constexpr unsigned per_second = 50;
    std::vector<std::uint8_t> peaks; // loudest sample of every 20 ms, 0 to 255
};
// Takes about one second for three minutes of music. `stop` ends it early with an empty grid.
BeatGrid find_beats(const Clip& clip, const std::atomic<bool>* stop = nullptr);
Waveform waveform(const Clip& clip);
}
