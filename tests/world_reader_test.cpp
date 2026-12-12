// SPDX-License-Identifier: GPL-3.0-only
#include "replay/world_reader.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <map>
#include <vector>

using namespace replay::world;
namespace {
constexpr auto digest = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";
struct Fixture {
    std::map<std::uint32_t, std::vector<std::uint8_t>> bytes{
        {0x2371038, {0xc5,0xfc,0x10,0x05,0x80,0xbd,0x7e,0x08}},
        {0x2370fa8, {0x8b,0x05,0x9a,0x55,0x7d,0x08}},
        {0x2370fb5, {0x8b,0x15,0x91,0x55,0x7d,0x08}},
        {0x2370f9b, {0x83,0x3d,0x2a,0x52,0x7d,0x08,0}},
        {0x2370f62, {0x80,0x3d,0x67,0x52,0x7d,0x08,0}},
        {0x2370976, {0x8b,0x05,0x6c,0x58,0x7d,0x08}},
        {0x2371b69, {0x8b,0x0d,0x41,0x46,0x7d,0x08}},
    };
    unsigned reads{};
    bool moving{};
    static bool copy(void* ctx, std::uint32_t rva, void* dst, std::size_t n) {
        auto& f = *static_cast<Fixture*>(ctx);
        ++f.reads;
        auto it = f.bytes.find(rva);
        if (it == f.bytes.end() || it->second.size() != n) return false;
        std::memcpy(dst, it->second.data(), n);
        if (f.moving) ++it->second.back();
        return true;
    }
};
}

int main() {
    Fixture f;
    Memory memory{&f, Fixture::copy};
    Reader::bind(memory, "unknown").capture(true);
    assert(f.reads == 0);
    Clock noon{3,9,0,2026,12,30,45,112};
    auto& clock = f.bytes[0xab5cdc0];
    clock.resize(sizeof(noon));
    std::memcpy(clock.data(), &noon, sizeof(noon));
    f.bytes[0xab46548] = {2,0,0,0,1,0,0,0};
    auto& controls = f.bytes[0xab461b0];
    controls.resize(60);
    std::fill_n(controls.begin() + 28, 4, std::uint8_t{0xff});
    controls[32] = 1;
    controls[56] = 7;
    controls[0] = 3;
    auto reader = Reader::bind(memory, digest);
    const unsigned probes = f.reads;
    auto denied = reader.capture(false);
    assert(!denied.clock && !denied.weather && f.reads == probes);
    auto sample = reader.capture(true);
    assert(sample.clock && sample.clock->hour == 12 && sample.clock->millisecond == 112);
    assert(sample.weather && sample.weather->season_set == 2 && sample.weather->cycle == 1);
    assert(sample.weather->forced_type == -1 && sample.weather->frozen &&
           sample.weather->transition_from == 7 && sample.weather->transition_target == 3);
    f.moving = true;
    sample = reader.capture(true);
    assert(!sample.clock && !sample.weather);
    f.moving = false;
    f.bytes[0x2370f9b].back() = 9;
    reader = Reader::bind(memory, digest);
    std::memcpy(clock.data(), &noon, sizeof(noon));
    sample = reader.capture(true);
    assert(sample.clock && !sample.weather);
    clock.clear();
    assert(!reader.capture(true).clock);
}
