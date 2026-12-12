// SPDX-License-Identifier: GPL-3.0-only
#include "replay/entity_tracks.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using Clock = std::chrono::steady_clock;
using replay::tracks::Frame;

// Synthetic recorder-worker kernel. All fixtures and output are allocated before timing.
static bool measure(unsigned detailed) {
    Frame frame;
    frame.generation = 1;
    auto& characters = frame.characters.emplace(24);
    for (unsigned i = 0; i < characters.size(); ++i) {
        auto& c = characters[i];
        c.handle = i + 1;
        c.outfit = 1;
        if (i >= detailed) continue;
        c.bones.resize(80);
        for (unsigned j = 0; j < c.bones.size(); ++j) {
            c.bones[j].index = static_cast<std::uint16_t>(j);
            c.bones[j].rows[3][0] = static_cast<float>(i + j);
        }
    }
    auto& vehicles = frame.vehicles.emplace(8);
    for (unsigned i = 0; i < vehicles.size(); ++i) {
        vehicles[i].handle = i + 1;
        vehicles[i].lights = 1;
        vehicles[i].parts.resize(4);
    }
    auto& props = frame.props.emplace(64);
    for (unsigned i = 0; i < props.size(); ++i) props[i].handle = i + 1;
    std::vector<std::uint8_t> destination(256 * 1024);
    std::vector<double> samples(4096);
    std::size_t bytes = 0;
    for (int i = -128; i < static_cast<int>(samples.size()); ++i) {
        const auto start = Clock::now();
        if (!replay::tracks::encode(frame, destination.data(), destination.size(), bytes)) return false;
        const auto end = Clock::now();
        if (i >= 0) samples[i] = std::chrono::duration<double, std::micro>(end - start).count();
    }
    std::sort(samples.begin(), samples.end());
    std::printf("%u detailed: %zu bytes/sample, p50 %.2f us, p99 %.2f us, max %.2f us\n",
                detailed, bytes, samples[2047], samples[4055], samples.back());
    return bytes == 14 + 3 * 14 + 24 * 61 + detailed * 80 * 50 + 8 * 234 + 64 * 52;
}

int main() {
    return measure(4) && measure(24) ? 0 : 1;
}
