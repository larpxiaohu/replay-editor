// SPDX-License-Identifier: GPL-3.0-only
#include "replay/recorder.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace replay {
namespace {
constexpr std::uint64_t window_us = 60000000;
constexpr std::uint64_t interval_us = 33333;
constexpr std::size_t slots = window_us / interval_us + 1;
}

struct Recorder::Storage {
    struct Frame { std::uint64_t time; std::size_t offset, size; };
    std::array<Frame, slots> frames;
    std::unique_ptr<std::uint8_t[]> bytes, scratch;
    std::size_t capacity, max_frame;
    std::size_t head = 0, count = 0, used = 0, tail = 0;

    Storage(std::size_t budget, std::size_t limit) : capacity(budget-limit), max_frame(limit) {
        bytes.reset(new std::uint8_t[capacity]);
        scratch.reset(new std::uint8_t[max_frame]);
    }
    void clear() { head = count = used = tail = 0; }
    void pop() {
        used -= frames[head].size;
        head = (head + 1) % slots;
        --count;
    }
    void expire(std::uint64_t now, std::uint64_t limit) {
        while (count && now >= frames[head].time && now - frames[head].time > limit) pop();
    }
    void push(std::uint64_t now, std::size_t size) {
        while (count == slots || size > capacity-used) pop();
        frames[(head+count) % slots] = {now, tail, size};
        const auto first = std::min(size, capacity-tail);
        std::memcpy(bytes.get()+tail, scratch.get(), first);
        std::memcpy(bytes.get(), scratch.get()+first, size-first);
        tail = (tail+size) % capacity;
        ++count;
        used += size;
    }
    const std::uint8_t* view(const Frame& f) {
        const auto first = std::min(f.size, capacity-f.offset);
        if (first == f.size) return bytes.get()+f.offset;
        std::memcpy(scratch.get(), bytes.get()+f.offset, first);
        std::memcpy(scratch.get()+first, bytes.get(), f.size-first);
        return scratch.get();
    }
};

LocalRecordingEpoch resolve_local_recording_epoch() noexcept {
#ifdef _WIN32
    auto host = GetModuleHandleW(nullptr);
    if (host) return reinterpret_cast<LocalRecordingEpoch>(
        GetProcAddress(host, "xiaohu_local_recording_epoch_v1"));
#endif
    return nullptr;
}

Recorder::Recorder(std::size_t budget, std::size_t max_frame, LocalRecordingEpoch query)
    : budget_(budget), max_frame_(max_frame), query_(query) {
    if (!max_frame || max_frame > budget/2) throw std::invalid_argument("invalid recorder buffer budget");
}
Recorder::~Recorder() { if (manual_) manual_->abort(); }

std::uint64_t Recorder::refresh_session() noexcept {
    const auto current = query_ ? query_() : 0;
    if (current == epoch_) return current;
    epoch_ = current;
    if (!current || !rolling_) storage_.reset();
    else if (storage_) storage_->clear();
    sampled_ = false;
    if (manual_) manual_->abort();
    manual_.reset();
    return current;
}
void Recorder::set_window_seconds(unsigned seconds) noexcept {
    windowUs_=std::clamp(seconds,1u,60u)*1000000ULL;
}
void Recorder::set_rolling(bool enabled) noexcept {
    rolling_ = enabled;
    if (!enabled && !manual_) storage_.reset();
    else if (!enabled && storage_) storage_->clear();
    if (!active()) sampled_ = false;
}
bool Recorder::active() const noexcept {
    return (rolling_ || manual_) && query_ && query_() != 0;
}
RecordResult Recorder::tick(std::uint64_t now, EntitySource& source) {
    if (!rolling_ && !manual_) return RecordResult::idle;
    const auto epoch = refresh_session();
    if (!epoch) return RecordResult::idle;
    if (sampled_ && now < last_sample_) {
        if (storage_) storage_->clear();
        sampled_ = false;
        if (manual_) {
            manual_->abort();
            manual_.reset();
            if (!rolling_) set_rolling(false);
            return RecordResult::capture_failed;
        }
    }
    if (sampled_ && now-last_sample_ < interval_us) return RecordResult::idle;
    sampled_ = true;
    last_sample_ = now;
    if (!storage_) {
        try { storage_ = std::make_unique<Storage>(budget_, max_frame_); }
        catch (const std::bad_alloc&) { return RecordResult::capture_failed; }
    }
    auto& s = *storage_;
    s.expire(now,windowUs_);
    std::size_t size = 0;
    if (!source.capture(s.scratch.get(), s.max_frame, size) || !size || size > s.max_frame)
        return RecordResult::capture_failed;
    if (refresh_session() != epoch) return RecordResult::denied;
    if (rolling_) s.push(now, size);
    if (manual_) {
        if (!manual_has_frame_) {
            manual_origin_ = now;
            manual_->set_origin(now);
        }
        if (!manual_->append(now-manual_origin_, s.scratch.get(), size)) {
            manual_->abort();
            manual_.reset();
            if (!rolling_) set_rolling(false);
            return RecordResult::write_failed;
        }
        manual_has_frame_ = true;
    }
    return RecordResult::ok;
}
RecordResult Recorder::toggle_manual(std::unique_ptr<ClipSink> writer, std::uint64_t end_us) {
    const bool stopping = static_cast<bool>(manual_);
    if (!refresh_session() || (stopping && !manual_)) return RecordResult::denied;
    if (manual_) {
        auto sink = std::move(manual_);
        if (!rolling_) set_rolling(false);
        if (manual_has_frame_) sink->set_end(std::max(last_sample_, end_us));
        if (manual_has_frame_ && sink->commit()) return RecordResult::ok;
        sink->abort();
        return manual_has_frame_ ? RecordResult::write_failed : RecordResult::empty;
    }
    if (!writer) return RecordResult::write_failed;
    if (!writer->begin()) {
        writer->abort();
        return RecordResult::write_failed;
    }
    manual_has_frame_ = false;
    manual_ = std::move(writer);
    return RecordResult::ok;
}
RecordResult Recorder::save_recent(std::uint64_t now, ClipSink& writer) {
    const auto epoch = refresh_session();
    if (!epoch) return RecordResult::denied;
    if (!storage_) return RecordResult::empty;
    auto& s = *storage_;
    if (sampled_ && now < last_sample_) return RecordResult::empty;
    s.expire(now,windowUs_);
    if (!s.count) return RecordResult::empty;
    bool ok = writer.begin();
    const auto origin = s.frames[s.head].time;
    if (ok) writer.set_origin(origin);
    for (std::size_t i = 0; ok && i < s.count; ++i) {
        const auto& frame = s.frames[(s.head+i) % slots];
        ok = writer.append(frame.time-origin, s.view(frame), frame.size);
    }
    if (refresh_session() != epoch) {
        writer.abort();
        return RecordResult::denied;
    }
    if (ok) writer.set_end(now);
    if (ok && writer.commit()) return RecordResult::ok;
    writer.abort();
    return RecordResult::write_failed;
}
} // namespace replay
