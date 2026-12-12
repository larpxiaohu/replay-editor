// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace replay::playback {

// A decoded segment uses one pixel format, extent and colour space. The caller
// supplies that metadata to its presenter. Rows here are tightly packed RGBA8.
class FrameClip {
public:
    FrameClip(std::uint32_t width, std::uint32_t height, std::size_t byte_limit)
        : width_(width), height_(height), limit_(byte_limit) {}

    // Timestamps are clip-relative microseconds. Gaps hold the previous frame.
    bool append(std::uint64_t pts, const std::uint8_t* pixels,
                std::size_t pitch, std::size_t available) {
        if (!pixels || !width_ || !height_ || width_ > limit_ / 4)
            return false;
        const auto row = static_cast<std::size_t>(width_) * 4;
        if (height_ > limit_ / row || pitch < row || available < row ||
            height_ - 1 > (available - row) / pitch)
            return false;
        const auto bytes = row * height_;
        if (frames_.size() >= limit_ / bytes ||
            (!frames_.empty() && pts <= frames_.back().pts))
            return false;

        Frame frame{pts, std::vector<std::uint8_t>(bytes)};
        for (std::size_t y = 0; y < height_; ++y)
            std::copy_n(pixels + y * pitch, row, frame.pixels.data() + y * row);
        frames_.push_back(std::move(frame));
        return true;
    }

    // Borrowed immutable pixels, valid until destruction or reassignment of the
    // clip. Build and sample on one thread, or publish a sealed const clip.
    const std::uint8_t* sample(std::uint64_t pts) const {
        auto next = std::upper_bound(frames_.begin(), frames_.end(), pts,
            [](std::uint64_t time, const Frame& frame) { return time < frame.pts; });
        if (next == frames_.begin())
            return nullptr;
        return (--next)->pixels.data();
    }

    std::uint32_t width() const { return width_; }
    std::uint32_t height() const { return height_; }

private:
    struct Frame {
        std::uint64_t pts;
        std::vector<std::uint8_t> pixels;
    };
    std::uint32_t width_;
    std::uint32_t height_;
    std::size_t limit_;
    std::vector<Frame> frames_;
};

} // namespace replay::playback
