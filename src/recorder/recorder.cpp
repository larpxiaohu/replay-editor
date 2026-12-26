// SPDX-License-Identifier: GPL-3.0-only
#include "replay/recorder.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace replay {
namespace {
constexpr std::uint64_t interval_us = 33333;
constexpr std::size_t slots = Recorder::max_window_seconds * 1000000ull / interval_us + 1;
// Hosts already pace their scenes; this only guards against a burst.
constexpr std::uint64_t scene_interval_us = 12000;
// Without a new sample for this long the game was paused, stuck or loading.
constexpr std::uint64_t gap_us = 1000000;

// A pause returns to the same people and cars, a load to none of them.
bool world_replaced(const std::vector<std::uint64_t>& before, const std::vector<std::uint64_t>& after) {
    if (before.empty() || after.empty()) return false;
    std::size_t shared = 0;
    for (auto a = before.begin(), b = after.begin(); a != before.end() && b != after.end();) {
        if (*a < *b) ++a;
        else if (*b < *a) ++b;
        else { ++shared; ++a; ++b; }
    }
    return shared * 10 < std::min(before.size(), after.size());
}
}

struct Recorder::Storage {
    struct Frame { std::uint64_t time; std::size_t offset, size; };
    std::vector<Frame> frames;
    std::unique_ptr<std::uint8_t[]> bytes, scratch;
    std::size_t capacity, max_frame;
    std::size_t head = 0, count = 0, used = 0, tail = 0;

    Storage(std::size_t budget, std::size_t limit) : frames(slots), capacity(budget-limit), max_frame(limit) {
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

void Recorder::forget() noexcept {
    sampled_ = nobody_ = false;
    live_.reset();
    no_player_us_ = last_tick_ = 0;
}
std::uint64_t Recorder::refresh_session() noexcept {
    const auto current = query_ ? query_() : 0;
    if (current == epoch_) return current;
    epoch_ = current;
    if (history_) history_->clear();
    if (!current || !rolling_) storage_.reset();
    else if (storage_) storage_->clear();
    forget();
    if (manual_) manual_->abort();
    manual_.reset();
    return current;
}
void Recorder::set_window_seconds(unsigned seconds) noexcept {
    windowUs_=std::clamp(seconds,1u,max_window_seconds)*1000000ULL;
}
void Recorder::set_rolling(bool enabled) noexcept {
    rolling_ = enabled;
    if (!enabled && !manual_) storage_.reset();
    else if (!enabled && storage_) storage_->clear();
    // The next take may begin hours later at the other end of the map.
    if (!active()) forget();
}
bool Recorder::active() const noexcept {
    return (rolling_ || manual_) && query_ && query_() != 0;
}
RecordResult Recorder::finish_manual(std::uint64_t end_us) {
    auto sink = std::move(manual_);
    if (!rolling_) set_rolling(false);
    if (manual_has_frame_) sink->set_end(end_us);
    if (manual_has_frame_ && sink->commit()) return RecordResult::ok;
    sink->abort();
    return manual_has_frame_ ? RecordResult::write_failed : RecordResult::empty;
}
RecordResult Recorder::tick_history(std::uint64_t now, SampleHistory& history, EntitySource& source) {
    if (manual_ && manual_has_frame_ && manual_->failed()) {
        finish_manual(last_sample_);
        return RecordResult::idle; // The writer has already said why.
    }
    if (sampled_ && now-last_sample_ < (last_tick_ ? scene_interval_us : interval_us)) return RecordResult::idle;
    const auto sample = source.sample();
    if (!sample) return RecordResult::capture_failed;
    if (sample->epoch != epoch_ || refresh_session() != sample->epoch) return RecordResult::denied;
    // A source that has stopped keeps showing its last sample. Do not record it again.
    if (sample->tick && sample->tick == last_tick_) return RecordResult::idle;
    // The moment the game state was read is steadier than the moment it is picked up here.
    auto time = now;
    if (sample->time_us && sample->time_us <= now && now-sample->time_us < 250000 &&
        (!sampled_ || sample->time_us > last_sample_)) time = sample->time_us;

    auto result = RecordResult::ok;
    if (sample->player()) {
        players_known_ = true;
        if (nobody_) history.next_world(); // The menu before the game was loaded.
        nobody_ = false;
        if (live_ && (no_player_us_ || time-live_us_ >= gap_us)) {
            before_.clear();
            after_.clear();
            live_->actors(before_);
            sample->actors(after_);
            if (world_replaced(before_, after_)) {
                history.next_world();
                // A take that has not recorded anything yet simply begins here.
                if (manual_ && manual_has_frame_) {
                    finish_manual(live_us_);
                    if (!rolling_) return RecordResult::world_changed;
                    result = RecordResult::world_changed;
                }
            }
        }
        live_ = sample;
        live_us_ = time;
        no_player_us_ = 0;
    } else if (live_) {
        last_tick_ = sample->tick;
        if (!no_player_us_) no_player_us_ = time;
        if (time-no_player_us_ < gap_us) return RecordResult::idle;
        live_.reset();
        no_player_us_ = 0;
        history.next_world();
        if (!manual_ || !manual_has_frame_) return RecordResult::idle;
        finish_manual(live_us_);
        return RecordResult::world_changed;
    } else if (players_known_) {
        return RecordResult::idle; // Still loading; a take waits for the player.
    } else nobody_ = sample->tick != 0;
    sampled_ = true;
    last_sample_ = time;
    last_tick_ = sample->tick;
    if (manual_ && !manual_has_frame_) {
        history.cut();
        manual_origin_ = time;
        manual_->set_origin(time);
        manual_has_frame_ = true;
    }
    history.offer(time, sample); // A full queue loses this sample, never the take.
    return result;
}
RecordResult Recorder::tick(std::uint64_t now, EntitySource& source) {
    if (!rolling_ && !manual_) return RecordResult::idle;
    const auto epoch = refresh_session();
    if (!epoch) return RecordResult::idle;
    if (sampled_ && now < last_sample_) {
        if (storage_) storage_->clear();
        if (history_) history_->clear();
        forget();
        if (manual_) {
            manual_->abort();
            manual_.reset();
            if (!rolling_) set_rolling(false);
            return RecordResult::capture_failed;
        }
    }
    history_ = source.history();
    if (history_) return tick_history(now, *history_, source);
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
    if (manual_) return finish_manual(std::max(last_sample_, end_us));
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
    if (writer.collects()) {
        if (!history_ || !sampled_ || now < last_sample_) return RecordResult::empty;
        if (writer.begin()) {
            writer.set_origin(now > windowUs_ ? now-windowUs_ : 0);
            writer.set_end(now);
            if (writer.commit()) return RecordResult::ok;
        }
        writer.abort();
        return RecordResult::write_failed;
    }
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
