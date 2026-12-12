// SPDX-License-Identifier: GPL-3.0-only
#include "../src/playback/frame_clip.h"
#include <array>
#include <cassert>

int main() {
    using replay::playback::FrameClip;
    FrameClip clip(1, 2, 16);
    std::array<std::uint8_t, 10> source{1,2,3,4,99,99,5,6,7,8};
    assert(!clip.sample(0));
    assert(!clip.append(10, source.data(), 6, 9));
    assert(!clip.append(10, source.data(), 3, 10));
    assert(clip.append(10, source.data(), 6, 10));
    assert(!clip.append(10, source.data(), 6, 10));
    source[0] = 9;
    assert(clip.append(30, source.data(), 6, 10));
    assert(!clip.append(40, source.data(), 6, 10));
    assert(!clip.sample(9));
    assert(clip.sample(30)[0] == 9 && clip.sample(UINT64_MAX)[0] == 9);
    const std::array<std::uint8_t, 8> first{1,2,3,4,5,6,7,8};
    assert(std::equal(first.begin(), first.end(), clip.sample(29)));
    assert(clip.sample(10)[0] == 1);
    FrameClip huge(UINT32_MAX, UINT32_MAX, SIZE_MAX);
    assert(!huge.append(0, source.data(), SIZE_MAX, SIZE_MAX));
}
