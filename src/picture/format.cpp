// SPDX-License-Identifier: GPL-3.0-only
#include "bc1.hpp"
#include "track.hpp"

namespace replay::picture {
format::Track Clip::serialize(size_t max_payload) const {
    const bool gaps = std::any_of(frames_.begin(), frames_.end(), [&](const PictureFrame& frame){ return frame.last < duration_; });
    format::Track out{tag, uint16_t((hdr_ ? 3 : h264_ ? 2 : 1) + (gaps ? 3 : 0)), {}};
    if (max_payload < 20) return out;
    size_t bytes = 20, count = 0;
    for (const auto& frame : frames_) {
        const auto stride = (h264_ ? 12u : 8u) + (gaps ? 8 : 0) + frame.blocks->size();
        if (stride > max_payload - bytes) break;
        bytes += stride;
        ++count;
    }
    if (!count) return out;
    out.payload.reserve(bytes);
    auto write = [&](uint64_t v, unsigned bytes) {
        while (bytes--) {
            out.payload.push_back(uint8_t(v));
            v >>= 8;
        }
    };
    write(width_, 4);
    write(height_, 4);
    write(duration_, 8);
    write(count, 4);
    for (size_t i = 0; i < count; ++i) {
        // Keep the endpoints and spread retained pictures across the full cut.
        const auto index = h264_ ? i : count > 1 ? i * (frames_.size() - 1) / (count - 1) : 0;
        const auto& frame = frames_[index];
        write(frame.time, 8);
        if (gaps) write(frame.last,8);
        if (h264_)
            write(frame.blocks->size(), 4);
        out.payload.insert(out.payload.end(), frame.blocks->begin(), frame.blocks->end());
    }
    return out;
}
std::optional<Clip> Clip::parse(const format::Track &track) {
    if (track.tag != tag || (track.version < 1 || track.version > 6) || track.payload.size() < 20)
        return {};
    auto it = track.payload.begin();
    auto read = [&](unsigned bytes) {
        uint64_t v = 0;
        for (unsigned n = 0; n < bytes; ++n)
            v |= uint64_t(*it++) << (8 * n);
        return v;
    };
    Clip clip;
    const bool gaps = track.version > 3;
    clip.h264_ = track.version == 2 || track.version == 5;
    clip.hdr_ = track.version == 3 || track.version == 6;
    clip.width_ = unsigned(read(4));
    clip.height_ = unsigned(read(4));
    clip.duration_ = read(8);
    auto count = read(4);
    if (!clip.width_ || !clip.height_ || clip.width_ > 16384 || clip.height_ > 16384 ||
        uint64_t(clip.width_) * clip.height_ > 1920ull * 1080 || !count ||
        count > (clip.h264_ ? Track::frame_limit : Track::window_us / Track::period_us))
        return {};
    auto size = clip.hdr_ ? size_t(clip.width_)*clip.height_*4 : bc1::size(clip.width_, clip.height_);
    if (!clip.h264_ &&
        (size * count > Track::payload_limit || count * (size + (gaps ? 16 : 8)) != track.payload.size() - 20))
        return {};
    size_t total = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (size_t(track.payload.end() - it) < (clip.h264_ ? 12u : 8u) + (gaps ? 8 : 0))
            return {};
        auto pts = read(8);
        auto last = gaps ? read(8) : clip.duration_;
        if (last < pts || last > clip.duration_) return {};
        if (clip.h264_) {
            size = size_t(read(4));
            if (!size || size > 8u * 1024 * 1024 || size > size_t(track.payload.end() - it) ||
                (total += size) > Track::video_limit)
                return {};
        }
        if (pts > clip.duration_ || (i && pts <= clip.frames_.back().time))
            return {};
        auto data = std::make_shared<const bc1::Bytes>(it, it + size);
        it += size;
        clip.frames_.push_back({pts, std::move(data), last});
    }
    if (it != track.payload.end())
        return {};
    return clip;
}
} // namespace replay::picture
