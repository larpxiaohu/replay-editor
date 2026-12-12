// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

namespace replay {
using LocalRecordingEpoch = std::uint64_t (*)();
LocalRecordingEpoch resolve_local_recording_epoch() noexcept;
enum class RecordResult { ok, idle, denied, empty, capture_failed, write_failed };

// One complete, independently decodable entity snapshot in dst (including its
// schema/version). Return false if unavailable or too large. Never retain dst.
class EntitySource {
public:
    virtual ~EntitySource() = default;
    virtual bool capture(std::uint8_t* dst, std::size_t capacity, std::size_t& used) = 0;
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
    // Additional fixed metadata: at most 1801 frame descriptors.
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

private:
    struct Storage;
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
