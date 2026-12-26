// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/recorder.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <iosfwd>
#include <mutex>
#include <vector>

namespace replay::audio {
inline std::atomic<int> capturePercent{100}, previewPercent{100};
constexpr uint32_t rate = 48000;
// The longest sound track a clip may carry: ten minutes and the block they begin in.
constexpr uint32_t max_clip_seconds = 660;
enum class Encoding { u8, s16, s24, s32, f32 };
struct Packet {
    const void* data; // Interleaved little-endian PCM. Null means silence.
    uint32_t frames, sample_rate, channels;
    Encoding encoding;
    uint64_t start_ns; // First sample in the video frame clock domain.
};
struct Clip {
    std::vector<int16_t> stereo;
    // Render from a fractional clip frame position, advancing at timeline speed.
    double render(double position, double speed, int16_t* output, size_t frames) const;
    bool write_wave(std::ostream& dest) const;
    // The 44 bytes in front of the samples, for writers that stream them.
    static std::vector<uint8_t> wave_header(uint32_t data_bytes);
    static bool read_wave(std::istream& source, Clip& dest);
};
class Capture {
public:
    explicit Capture(unsigned seconds = 60, LocalRecordingEpoch query = resolve_local_recording_epoch());
    // Call on every title/session transition. Always discards buffered PCM.
    void set_local_session(bool local_single_player);
    bool enabled() const noexcept { return armed_epoch_.load(std::memory_order_acquire) != 0; }
    bool append(const Packet& p);
    // How far back the ring reaches (1..600 s). Allocates; not for the mixer or Present.
    // Keeps what is recorded as far as it fits.
    void set_seconds(unsigned seconds);
    unsigned seconds() const;
    // The host clock marks submission, not sample position.
    bool append_submission(const Packet& p);
    Clip snapshot(uint64_t begin_ns, uint64_t end_ns, bool require_overlap = false) const;
private:
    bool append_packet(const Packet& p, bool submission);
    std::atomic<bool> dropped_{false};
    uint32_t source_rate_ = 0, remainder_ = 0;
    mutable std::mutex mutex_;
    std::vector<int16_t> ring_;
    // Long silences are noted instead of written: this runs on the game's mixer.
    struct Quiet { uint64_t from, to; };
    std::vector<Quiet> quiet_;
    unsigned capacity_;
    const LocalRecordingEpoch query_;
    std::atomic<uint64_t> armed_epoch_{0};
    uint64_t first_ = 0, end_ = 0;
};

// Owns one preview voice. Call on the playback controller thread. The clip or mixer stays alive while queued.
class Mixer;
class Preview {
public:
    Preview() = default;
    ~Preview();
    Preview(const Preview&) = delete;
    Preview& operator=(const Preview&) = delete;
    bool play(std::shared_ptr<const Clip> clip, double start_seconds = 0, double speed = 1);
    bool play(std::shared_ptr<const Mixer> mixer, double start_seconds = 0, double speed = 1);
    bool set_speed(double speed); // changes the running voice within 40 ms, without a gap
    void stop();
private:
    struct Voice;
    Voice* voice_ = nullptr;
};
}
