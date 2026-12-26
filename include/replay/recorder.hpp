// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace replay {
using LocalRecordingEpoch = std::uint64_t (*)();
LocalRecordingEpoch resolve_local_recording_epoch() noexcept;
// world_changed: the game loaded another world. A manual take was ended at the last
// sample before the load and handed to its writer.
enum class RecordResult { ok, idle, denied, empty, capture_failed, write_failed, world_changed };

namespace tracks { struct Frame; }
// One immutable scene snapshot that is cheap to hold and expensive to read.
struct SceneSample {
    virtual ~SceneSample() = default;
    // Worker threads only. False when the sample carries raw bytes instead of a scene.
    virtual bool read(tracks::Frame&) const = 0;
    virtual const std::vector<std::uint8_t>* raw() const noexcept { return nullptr; }
    // False while the game has no player character, as during a load.
    virtual bool player() const noexcept { return true; }
    // Identities that do not survive a load, in ascending order.
    virtual void actors(std::vector<std::uint64_t>&) const {}
    std::uint64_t epoch = 0, tick = 0, time_us = 0;
};
// Where a source keeps its own rolling record. All calls come from the recorder's
// thread and must not wait. The owner frees it when nothing is recorded any more: a
// take that has just been stopped still collects its last seconds from it.
class SampleHistory {
public:
    virtual ~SampleHistory() = default;
    virtual bool offer(std::uint64_t time_us, std::shared_ptr<const SceneSample>) noexcept = 0;
    virtual void cut() noexcept = 0;        // the next sample starts a new block
    virtual void next_world() noexcept = 0; // what follows does not continue what was recorded
    virtual void clear() noexcept = 0;
};

// One complete, independently decodable entity snapshot in dst (including its
// schema/version). Return false if unavailable or too large. Never retain dst.
class EntitySource {
public:
    virtual ~EntitySource() = default;
    virtual bool capture(std::uint8_t* dst, std::size_t capacity, std::size_t& used) = 0;
    // Sources with a history deliver samples through it; capture() is then unused and
    // their writers collect from the history themselves (ClipSink::collects).
    virtual SampleHistory* history() { return nullptr; }
    virtual std::shared_ptr<const SceneSample> sample() { return {}; }
};

// One writer per clip. begin/append/commit return false on failure. abort
// discards partial output and is valid even after an unsuccessful begin.
// append consumes its bytes before returning. Timestamps are clip-relative.
class ClipSink {
public:
    virtual ~ClipSink() = default;
    // Absolute host microseconds. Origin arrives before the first append, end before commit.
    virtual void set_end(std::uint64_t) {}
    virtual void set_origin(std::uint64_t) {}
    virtual bool begin() = 0;
    // True for writers that read the source's history between origin and end.
    virtual bool collects() const { return false; }
    // True once such a writer cannot go on. The recorder then commits what it has.
    virtual bool failed() const { return false; }
    virtual bool append(std::uint64_t time_us, const std::uint8_t* data, std::size_t size) = 0;
    virtual bool commit() = 0;
    virtual void abort() noexcept = 0;
};

// Single-threaded. Dispatch events and monotonic host timestamps in order.
// Missing host authority disables capture.
// Sinks/sources must report failures via their return values.
class Recorder {
public:
    // Budget includes the rolling byte arena and one snapshot scratch buffer.
    // Additional fixed metadata: one 24-byte descriptor per sample of the longest window.
    explicit Recorder(std::size_t budget = 64u << 20, std::size_t max_frame = 1u << 20,
                      LocalRecordingEpoch query = resolve_local_recording_epoch());
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    void set_window_seconds(unsigned seconds) noexcept;
    void set_rolling(bool enabled) noexcept;
    bool active() const noexcept;
    bool manual_active() const noexcept { return static_cast<bool>(manual_); }
    RecordResult tick(std::uint64_t now_us, EntitySource& source);
    // F4 starts a clip with a supplied writer, or finishes the active manual
    // clip (writer may be null on stop). The recorder owns the active writer.
    RecordResult toggle_manual(std::unique_ptr<ClipSink> writer = {}, std::uint64_t end_us = 0);
    // Shift+F4. Uses a distinct writer even when manual recording is active.
    RecordResult save_recent(std::uint64_t now_us, ClipSink& writer);

    static constexpr unsigned max_window_seconds = 600;
    std::uint64_t window_us() const noexcept { return windowUs_; }

private:
    struct Storage;
    RecordResult tick_history(std::uint64_t now, SampleHistory& history, EntitySource& source);
    RecordResult finish_manual(std::uint64_t end_us);
    SampleHistory* history_ = nullptr;
    // Last sample that showed a player, for telling a load from a pause.
    std::shared_ptr<const SceneSample> live_;
    std::uint64_t live_us_ = 0, last_tick_ = 0, no_player_us_ = 0;
    bool nobody_ = false; // samples without a player came first
    bool players_known_ = false; // this source says who the player is
    void forget() noexcept;      // what was seen last says nothing about what comes next
    std::vector<std::uint64_t> before_, after_;
    const std::size_t budget_, max_frame_;
    std::unique_ptr<Storage> storage_;
    std::unique_ptr<ClipSink> manual_;
    std::uint64_t refresh_session() noexcept;
    LocalRecordingEpoch query_;
    std::uint64_t epoch_ = 0;
    std::uint64_t windowUs_ = 60000000;
    bool rolling_ = true;
    bool sampled_ = false;
    bool manual_has_frame_ = false;
    std::uint64_t last_sample_ = 0, manual_origin_ = 0;
};
} // namespace replay
