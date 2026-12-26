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
    auto makeHeader = [&](unsigned w, unsigned h) {
        replay::format::Track tr{Clip::tag, 2, {}};
        auto append = [&](uint64_t v, unsigned n) {
            while (n--) {
                tr.payload.push_back(uint8_t(v));
                v >>= 8;
            }
        };
        append(w, 4);
        append(h, 4);
        append(20000, 8);
        append(1, 4);
        append(0, 8);
        append(packet.size(), 4);
        tr.payload.insert(tr.payload.end(), packet.begin(), packet.end());
        return tr;
    };
    assert(Clip::parse(makeHeader(2560, 1440)));
    assert(Clip::parse(makeHeader(3440, 1440)));
    assert(Clip::parse(makeHeader(3840, 2160)));
    assert(!Clip::parse(makeHeader(4098, 2160)));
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
        for (auto [hw, hh] : {std::pair{2560u, 1440u}, std::pair{3440u, 1440u}, std::pair{3840u, 2160u}}) {
            Bytes frame(size_t(hw) * hh * 4);
            for (size_t i = 0; i < frame.size(); i += 4) {
                frame[i] = 255;
                frame[i + 3] = 255;
            }
            auto pkt = encoder.encode(frame, hw, hh, false);
            assert(!pkt.empty());
            auto dec = decodeH264(pkt, hw, hh);
            assert(dec.size() == frame.size() && dec[0] > 210 && dec[1] < 35 && dec[2] < 35);
        }
        puts("Hardware encode and independent decode passed");
    }
}
