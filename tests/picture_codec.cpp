// SPDX-License-Identifier: GPL-3.0-only
#include "picture/track.hpp"
#include <cassert>
#include <fstream>
#include <iterator>

using namespace replay::picture;
int main(int argc, char **argv) {
    assert(argc >= 2);
    std::ifstream input(argv[1], std::ios::binary);
    Bytes packet((std::istreambuf_iterator<char>(input)), {});
    assert(!packet.empty());
    replay::format::Track wire{Clip::tag, 2, {}};
    auto put = [&](uint64_t v, unsigned n) {
        while (n--) {
            wire.payload.push_back(uint8_t(v));
            v >>= 8;
        }
    };
    put(64, 4);
    put(64, 4);
    put(20000, 8);
    put(2, 4);
    for (unsigned pts : {0, 16667}) {
        put(pts, 8);
        put(packet.size(), 4);
        wire.payload.insert(wire.payload.end(), packet.begin(), packet.end());
    }
    auto clip = Clip::parse(wire);
    assert(clip && clip->frames() == 2 && clip->serialize().payload == wire.payload);
    auto broken = wire;
    broken.payload[31] = 255;
    assert(!Clip::parse(broken));
    broken = wire;
    broken.payload.push_back(0);
    assert(!Clip::parse(broken));
    wire.payload.pop_back();
    assert(!Clip::parse(wire));
    if (argc > 2) {
        // Runtime DLLs were deliberately staged for this integration test.
        for (auto pos : {16667u, 0u, 16666u}) {
            auto window = clip->sample(pos);
            assert(window);
            auto p = window->sample(pos);
            assert(p && p[0] > 220 && p[1] < 20 && p[2] < 20);
            if (pos == 16667)
                assert(!window->sample(pos - 1));
        }
        assert(!clip->sample(20001));
        assert(decodeH264(packet, 16, 16).empty());
        HardwareEncoder encoder;
        Bytes green(256 * 256 * 4);
        for (size_t i = 1; i < green.size(); i += 4)
            green[i] = 255;
        auto encoded = encoder.encode(green, 256, 256, false);
        if (encoded.empty()) {
            puts("Hardware encoder unavailable");
            return 0;
        }
        for (int i = 0; i < 3; ++i) {
            auto decoded = decodeH264(encoded, 256, 256);
            assert(decoded.size() == green.size() && decoded[1] > 210 && decoded[0] < 35);
            encoded = encoder.encode(green, 256, 256, false);
            assert(!encoded.empty());
        }
        puts("Hardware encode and independent decode passed");
    }
}
