// SPDX-License-Identifier: GPL-3.0-only
#include "replay/audio.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <istream>
#include <ostream>
#include <stdexcept>

namespace replay::audio {
namespace {
uint64_t sample_at(uint64_t ns) {
    return ns / 1000000000 * rate + (ns % 1000000000 * rate + 500000000) / 1000000000;
}
unsigned width(Encoding fmt) {
    switch (fmt) {
    case Encoding::u8: return 1;
    case Encoding::s16: return 2;
    case Encoding::s24: return 3;
    case Encoding::s32: case Encoding::f32: return 4;
    }
    return 0;
}
int16_t sample(const unsigned char* p, Encoding fmt) {
    if (fmt == Encoding::u8) return static_cast<int16_t>((int(p[0]) - 128) * 256);
    if (fmt == Encoding::f32) {
        float f;
        std::memcpy(&f, p, sizeof(f));
        if (!std::isfinite(f)) return 0;
        return static_cast<int16_t>(std::clamp(f * 32768.f, -32768.f, 32767.f));
    }
    p += width(fmt) - 2;
    const int v = p[0] + 256 * int(p[1]);
    return static_cast<int16_t>(v >= 32768 ? v - 65536 : v);
}
unsigned capacity(unsigned sec) {
    if (sec == 0 || sec > 600) throw std::invalid_argument("audio capacity outside 1..600 seconds");
    return sec * rate * 2;
}
}
Capture::Capture(unsigned seconds, LocalRecordingEpoch query) : capacity_(capacity(seconds)), query_(query) {}
void Capture::set_local_session(bool local_single_player) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto epoch = local_single_player && query_ ? query_() : 0;
    if (epoch) ring_.resize(capacity_);
    else std::vector<int16_t>().swap(ring_);
    quiet_.clear();
    quiet_.reserve(64);
    armed_epoch_.store(epoch, std::memory_order_release);
    first_ = end_ = 0;
    source_rate_ = 0;
    dropped_ = false;
}
void Capture::set_seconds(unsigned seconds) {
    const auto wanted = capacity(seconds);
    std::vector<int16_t> next;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (capacity_ == wanted) return;
            if (ring_.empty() || next.size() == wanted) {
                if (!ring_.empty()) {
                    const uint64_t from = ring_.size() / 2, to = wanted / 2;
                    first_ = std::max(first_, end_ > to ? end_ - to : 0);
                    for (auto i = first_; i < end_;) {
                        const auto n = std::min({from - i % from, to - i % to, end_ - i});
                        std::copy_n(ring_.data() + i % from * 2, n * 2, next.data() + i % to * 2);
                        i += n;
                    }
                    ring_.swap(next);
                }
                capacity_ = wanted;
                return;
            }
        }
        next.resize(wanted); // Page in the new ring outside the lock.
    }
}
unsigned Capture::seconds() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capacity_ / (rate * 2);
}
bool Capture::append(const Packet& p) {
    return append_packet(p, false);
}
bool Capture::append_submission(const Packet& p) {
    return append_packet(p, true);
}
bool Capture::append_packet(const Packet& p, bool submission) {
    const auto epoch = armed_epoch_.load(std::memory_order_acquire);
    if (!epoch || query_() != epoch) return false;
    const unsigned bytes = width(p.encoding);
    if (!bytes || !p.frames || p.sample_rate < 8000 || p.sample_rate > 384000 ||
        p.frames > p.sample_rate || !p.channels || p.channels > 32) return false;
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock) {
        if (submission) dropped_.store(true);
        return false;
    }
    if (armed_epoch_ != epoch || query_() != epoch) return false;
    auto start = sample_at(p.start_ns);
    const auto skew = start < end_ ? end_ - start : start - end_;
    // ABI v1 has no device position. Allow 100 ms of submission jitter.
    const bool lost = dropped_.exchange(false);
    const bool contiguous = submission && source_rate_ == p.sample_rate && !lost && skew <= rate / 10;
    if (contiguous) start = end_;
    const auto phase = contiguous ? remainder_ : p.sample_rate / 2;
    const auto scaled = uint64_t(p.frames) * rate + phase;
    const auto stop = start + scaled / p.sample_rate;
    source_rate_ = submission ? p.sample_rate : 0;
    remainder_ = static_cast<uint32_t>(scaled % p.sample_rate);
    if (stop <= end_) return false;
    const size_t cap = ring_.size() / 2;
    if (!end_ || start >= end_ + cap) {
        first_ = end_ = start;
        quiet_.clear();
    } else if (start > end_ + rate / 4) {
        while (!quiet_.empty() && quiet_.front().to <= first_) quiet_.erase(quiet_.begin());
        if (quiet_.size() < quiet_.capacity()) {
            quiet_.push_back({end_, start});
            end_ = start;
        }
    }
    for (auto i = end_; i < start;) {
        const auto n = std::min<uint64_t>(cap - i % cap, start - i);
        std::fill_n(ring_.data() + i % cap * 2, n * 2, int16_t{0});
        i += n;
    }
    const auto* data = static_cast<const unsigned char*>(p.data);
    auto i = std::max(end_, start);
    const int gain=capturePercent.load(std::memory_order_relaxed);
    // Native stereo PCM needs only one contiguous copy on each side of wrap.
    if (!data || (gain==100 && p.sample_rate == rate && p.channels == 2 && p.encoding == Encoding::s16)) {
        while (i < stop) {
            const auto offset = i % cap;
            const auto n = std::min<uint64_t>(cap - offset, stop - i);
            auto* dest = ring_.data() + offset * 2;
            if (data) std::memcpy(dest, data + (i - start) * 4, n * 4);
            else std::fill_n(dest, n * 2, int16_t{0});
            i += n;
        }
    }
    for (; i < stop; ++i) {
        const auto j = i % cap * 2;
        const auto src = std::min<uint64_t>((i - start) * p.sample_rate / rate, p.frames - 1);
        const auto* row = data + src * p.channels * bytes;
        ring_[j] = static_cast<int16_t>(gain*sample(row, p.encoding)/100);
        ring_[j+1] = p.channels > 1 ? static_cast<int16_t>(gain*sample(row + bytes, p.encoding)/100) : ring_[j];
    }
    if (query_() != epoch) {
        first_ = end_ = 0;
        return false;
    }
    end_ = stop;
    if (stop > cap) first_ = std::max(first_, stop - cap);
    return true;
}
Clip Capture::snapshot(uint64_t begin_ns, uint64_t end_ns, bool require_overlap) const {
    const auto begin = sample_at(begin_ns), end = sample_at(end_ns);
    const auto epoch = armed_epoch_.load(std::memory_order_acquire);
    if (!epoch || query_() != epoch || end <= begin) return {};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (end - begin > capacity_/2) return {};
        if (require_overlap && std::max(begin, first_) >= std::min(end, end_)) return {};
    }
    Clip result;
    result.stereo.resize((end - begin) * 2);
    // The mixer drops a packet that finds the ring locked, so hold it only for short
    // pieces. Samples that leave the ring meanwhile stay silent.
    constexpr uint64_t piece = 4800;
    for (auto i = begin; i < end;) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (armed_epoch_ != epoch || query_() != epoch) return {};
        const size_t cap = capacity_/2;
        i = std::max(i, first_);
        const auto finish = std::min({end, end_, i + piece});
        if (i >= finish) break;
        const auto start = i;
        while (i < finish) {
            const auto n = std::min<uint64_t>(cap - i % cap, finish - i);
            std::copy_n(ring_.data() + i % cap * 2, n * 2, result.stereo.data() + (i - begin) * 2);
            i += n;
        }
        // Under the same lock: a silence that leaves the ring is forgotten, and what
        // lies in its place is old sound.
        for (const auto& q : quiet_) {
            const auto from = std::max(q.from, start), to = std::min(q.to, finish);
            if (from < to) std::fill_n(result.stereo.data() + (from - begin) * 2, (to - from) * 2, int16_t{0});
        }
    }
    if (query_() != epoch) return {};
    return result;
}
double Clip::render(double pos, double speed, int16_t* out, size_t frames) const {
    if (!out) return pos;
    const auto count = stereo.size()/2;
    for (size_t i = 0; i < frames; ++i) {
        if (pos >= 0 && pos < double(count) && speed >= .05 && speed <= 2) {
            const auto a = static_cast<size_t>(pos), b = std::min(a + 1, count - 1);
            for (unsigned c = 0; c < 2; ++c) {
                const auto v = stereo[a*2+c];
                out[i*2+c] = static_cast<int16_t>(v + (stereo[b*2+c] - v) * (pos - double(a)));
            }
        } else out[i*2] = out[i*2+1] = 0;
        pos += speed;
    }
    return pos;
}
// Canonical RIFF PCM16 stereo stream, shared by the clip sidecar and FFmpeg.
std::vector<uint8_t> Clip::wave_header(uint32_t bytes) {
    std::vector<uint8_t> out;
    out.reserve(44);
    auto put = [&](uint32_t v, unsigned n) {
        while (n--) { out.push_back(uint8_t(v & 255)); v >>= 8; }
    };
    auto text = [&](const char* s, size_t n) { out.insert(out.end(), s, s + n); };
    text("RIFF",4); put(bytes+36,4); text("WAVEfmt ",8); put(16,4);
    put(1,2); put(2,2); put(rate,4); put(rate*4,4); put(4,2); put(16,2);
    text("data",4); put(bytes,4);
    return out;
}
bool Clip::write_wave(std::ostream& dest) const {
    if (stereo.size() % 2 || stereo.size() > (UINT32_MAX-36)/2) return false;
    const uint32_t bytes = static_cast<uint32_t>(stereo.size()*2);
    const auto head = wave_header(bytes);
    dest.write(reinterpret_cast<const char*>(head.data()), std::streamsize(head.size()));
    if (bytes) dest.write(reinterpret_cast<const char*>(stereo.data()), bytes);
    return bool(dest);
}
bool Clip::read_wave(std::istream& src, Clip& dest) {
    std::array<unsigned char,44> h{};
    if (!src.read(reinterpret_cast<char*>(h.data()),h.size())) return false;
    auto u32 = [&](size_t i) { return uint32_t(h[i]) | uint32_t(h[i+1])<<8 |
        uint32_t(h[i+2])<<16 | uint32_t(h[i+3])<<24; };
    const auto bytes = u32(40);
    if (std::memcmp(h.data(),"RIFF",4) || std::memcmp(h.data()+8,"WAVEfmt ",8) ||
        u32(16)!=16 || u32(20)!=0x00020001 || u32(24)!=rate || u32(28)!=rate*4 ||
        u32(32)!=0x00100004 || std::memcmp(h.data()+36,"data",4) || bytes%4 ||
        bytes > max_clip_seconds*rate*4 || u32(4)!=bytes+36) return false;
    Clip next;
    next.stereo.resize(bytes/2);
    if (bytes && !src.read(reinterpret_cast<char*>(next.stereo.data()),bytes)) return false;
    dest = std::move(next);
    return true;
}
}
