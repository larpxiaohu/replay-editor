// SPDX-License-Identifier: GPL-3.0-only
#include "bc1.hpp"
#include "track.hpp"
#include <algorithm>

namespace replay::picture {
bool PictureWriter::plan(size_t max_payload) {
    gaps = std::any_of(pieces.begin(), pieces.end(), [&](const Piece& p){ return p.last < duration; });
    version = uint16_t((hdr ? 3 : h264 ? 2 : 1) + (gaps ? 3 : 0));
    chosen.clear();
    bytes = 0;
    if (max_payload < 20 || pieces.empty()) return false;
    const size_t head = (h264 ? 12u : 8u) + (gaps ? 8 : 0);
    // Keep the endpoints and spread retained pictures across the full cut.
    auto pick = [&](size_t count) {
        chosen.clear();
        bytes = 20;
        for (size_t i = 0; i < count; ++i) {
            const auto index = count > 1 ? i * (pieces.size() - 1) / (count - 1) : 0;
            chosen.push_back(index);
            bytes += head + pieces[index].bytes;
        }
        return bytes <= max_payload;
    };
    const size_t most = h264 ? Track::frame_limit : Track::window_us / Track::period_us;
    size_t high = std::min(pieces.size(), most);
    if (pick(high)) return true;
    size_t low = 0;
    while (low + 1 < high) {
        const auto middle = low + (high - low) / 2;
        (pick(middle) ? low : high) = middle;
    }
    if (low && pick(low)) return true;
    chosen.clear();
    bytes = 0;
    return false;
}
bool PictureWriter::write(const std::function<bool(const uint8_t*, size_t)>& sink) const {
    auto put = [](uint8_t* at, uint64_t v, unsigned count) {
        while (count--) { *at++ = uint8_t(v); v >>= 8; }
        return at;
    };
    uint8_t head[20];
    put(put(put(put(head, width, 4), height, 4), duration, 8), chosen.size(), 4);
    if (!sink(head, sizeof(head))) return false;
    for (size_t i = 0; i < chosen.size(); ++i) {
        const auto& piece = pieces[chosen[i]];
        // A picture stays up over the ones that were left out after it.
        auto last = piece.last;
        for (size_t n = chosen[i] + 1; n < (i + 1 < chosen.size() ? chosen[i + 1] : pieces.size()); ++n)
            if (last + 1 >= pieces[n].time) last = std::max(last, pieces[n].last);
        auto* end = put(head, piece.time, 8);
        if (gaps) end = put(end, last, 8);
        if (h264) end = put(end, piece.bytes, 4);
        if (!sink(head, size_t(end - head)) || !sink(piece.data, piece.bytes)) return false;
    }
    return true;
}
PictureWriter Clip::writer() const {
    PictureWriter out{width_, height_, h264_, hdr_, duration_};
    out.pieces.reserve(frames_.size());
    for (const auto& f : frames_) out.pieces.push_back({f.time, std::min(f.last, duration_), f.blocks->data(), f.blocks->size()});
    return out;
}
format::Track Clip::serialize(size_t max_payload) const {
    auto pieces = writer();
    const bool fits = pieces.plan(max_payload);
    format::Track out{tag, pieces.version, {}};
    if (!fits) return out;
    out.payload.reserve(pieces.bytes);
    pieces.write([&](const uint8_t* data, size_t size) {
        out.payload.insert(out.payload.end(), data, data + size);
        return true;
    });
    return out;
}
Clip Clip::assemble(unsigned width, unsigned height, bool h264, bool hdr, uint64_t duration,
                    std::vector<PictureFrame> frames) {
    Clip clip;
    clip.width_ = width;
    clip.height_ = height;
    clip.h264_ = h264;
    clip.hdr_ = hdr;
    clip.duration_ = duration;
    clip.frames_ = std::move(frames);
    return clip;
}std::optional<Clip> Clip::parse(const format::Track &track) {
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
    if (!clip.width_ || !clip.height_ || clip.width_ > max_dimension || clip.height_ > max_dimension ||
        uint64_t(clip.width_) * clip.height_ > max_pixels || !count ||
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
                (total += size) > format::clip_limit)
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
