// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../export/capture.hpp"
#include "../playback/frame_clip.h"
#include "codec.hpp"
#include "replay/clip_format.hpp"
#include "replay/recorder.hpp"
#include "xiaohu_mod_api.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace replay::picture {
struct PictureFrame {
    uint64_t time;
    std::shared_ptr<const std::vector<uint8_t>> blocks;
    uint64_t last = UINT64_MAX;
};

struct Coverage {
    uint64_t covered_us = 0;
    uint64_t duration_us = 0;
    uint64_t first_us = 0;
    uint64_t last_us = 0;
    size_t frames = 0;
    bool has_picture() const { return frames > 0 && (duration_us == 0 || covered_us > 0); }
    bool complete() const { return frames > 0 && covered_us >= duration_us; }
    float percent() const {
        if (!duration_us) return frames ? 100.f : 0.f;
        return float(std::min(100.0, 100.0 * double(covered_us) / double(duration_us)));
    }
};

// Writes a PICT track from pictures that stay where they are.
struct PictureWriter {
    struct Piece { uint64_t time{}, last{}; const uint8_t* data{}; size_t bytes{}; };
    unsigned width{}, height{};
    bool h264{}, hdr{};
    uint64_t duration{};
    std::vector<Piece> pieces;
    // Settled by plan(): which pieces fit, spread over the whole length.
    std::vector<size_t> chosen;
    size_t bytes{};
    uint16_t version{};
    bool gaps{};
    bool plan(size_t max_payload = SIZE_MAX);
    bool write(const std::function<bool(const uint8_t*, size_t)>&) const;
};

// Lightweight header scan for gallery display; reads track headers without loading payloads.
bool inspect_file_coverage(const std::filesystem::path& path, bool& has_picture, float& coverage_percent);

class Clip {
    friend class Track;
    unsigned width_ = 0, height_ = 0;
    bool hdr_ = false;
    uint64_t duration_ = 0;
    bool h264_ = false;
    const PictureFrame* frame_at(uint64_t pts) const;
    std::vector<PictureFrame> frames_;

  public:
    static constexpr uint32_t tag = format::fourcc('P', 'I', 'C', 'T');
    format::Track serialize(size_t max_payload = SIZE_MAX) const;
    // The same track without a copy of it.
    PictureWriter writer() const;
    static Clip assemble(unsigned width, unsigned height, bool h264, bool hdr, uint64_t duration,
                         std::vector<PictureFrame> frames);
    static std::optional<Clip> parse(const format::Track &);
    bool hdr() const { return hdr_; }
    bool h264() const { return h264_; }
    bool read_hdr(uint64_t pts, std::vector<uint8_t>& rgb48) const;
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    uint64_t duration() const { return duration_; }
    size_t frames() const { return frames_.size(); }
    const std::vector<PictureFrame>& raw_frames() const { return frames_; }
    Coverage coverage(uint64_t begin_us = 0, uint64_t end_us = UINT64_MAX) const;
    // Decode a representative non-black armed frame (preferring ~1/3 into the clip) for thumbnails.
    bool select_thumbnail(std::vector<uint8_t>& rgba, unsigned& width, unsigned& height) const;
    std::optional<uint64_t> frame_time(uint64_t pts) const;
    // Decode the frame held at this clip-relative microsecond into a one-frame window.
    std::optional<playback::FrameClip> sample(uint64_t pts) const;
};

// Every picture of a track stands alone, so any of them can go. Takes every second one
// from the oldest end first, down to one a second, and leaves the last five seconds
// alone, until `bytes` is at most `target`. Returns how many went. Frames need time,
// blocks and stop (the recording run they belong to; its first picture stays).
template<class Frames> size_t thin_pictures(Frames& frames, size_t& bytes, size_t target, uint64_t now) {
    size_t gone = 0;
    for (uint64_t spacing = 40000; spacing <= 1000000 && bytes > target; spacing *= 2) {
        Frames kept;
        uint64_t last = 0;
        for (auto& f : frames) {
            const bool same_run = !kept.empty() && kept.back().stop == f.stop;
            if (same_run && bytes > target && now - f.time > 5000000 && f.time - last < spacing) {
                bytes -= f.blocks->size();
                ++gone;
                continue;
            }
            last = f.time;
            kept.push_back(std::move(f));
        }
        frames.swap(kept);
    }
    return gone;
}

class Track {
  public:
    static constexpr uint64_t period_us = 125000, window_us = 60000000;
    static constexpr size_t payload_limit = 480ull * 1036800;
    static constexpr size_t video_limit = 192ull << 20, frame_limit = 65536;
    explicit Track(LocalRecordingEpoch current);
    ~Track();
    // Any thread. When the kept pictures outgrow max_bytes, older ones are thinned out
    // (down to one a second) before the window gets shorter. min_interval_us spaces the
    // captures of a hardware-encoded track; zero takes every Present.
    void set_limits(uint64_t keep_us, size_t max_bytes, uint64_t min_interval_us) noexcept {
        keep_us_ = keep_us; max_bytes_ = max_bytes; min_interval_us_ = min_interval_us;
    }
    struct Stats { size_t bytes{}, pictures{}; uint64_t thinned{}, missed{}; };
    Stats stats() const noexcept { return {held_bytes_, held_pictures_, thinned_, missed_}; }
    Track(const Track &) = delete;
    // Call on the present thread before overlays, with a completion hook installed.
    bool record(bool armed, const XiaohuPresent &, DXGI_COLOR_SPACE_TYPE) noexcept;
    // v1 reports submission on the presenter. v2 reports retirement on a host worker.
    void submitted(uint64_t frame, ID3D12CommandQueue *) noexcept;
    void retired(uint64_t frame, bool success) noexcept;
    // Non-render thread. Waits up to timeout_ms for already-submitted frames to finish encoding.
    void wait_submitted(uint64_t epoch, unsigned timeout_ms = 3000);
    // Non-render thread. Returns completed pictures within [begin,end], host microseconds.
    Clip snapshot(uint64_t begin, uint64_t end);
    // Give the pictures' memory back. Not for the presenter.
    void release();
    // Only after submission, outside host callbacks. Also used by orderly shutdown.
    void drain();

  private:
    static void CALLBACK finish(PTP_CALLBACK_INSTANCE, void *, PTP_WORK) noexcept;
    struct Slot {
        exporting::Capture capture;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        uint64_t frame = 0, time = 0, epoch = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_CUSTOM;
        bool retired = false, usable = true;
        std::shared_ptr<std::atomic<uint64_t>> stop;
    };
    void complete(uint64_t frame, ID3D12CommandQueue*, bool success) noexcept;
    void oldest_done(bool usable) noexcept; // under producer_mutex_, with one that waits
    std::mutex producer_mutex_;
    void process(Slot &);
    void publish(const Slot &, Bytes, bool h264);
    LocalRecordingEpoch current_;
    PTP_WORK work_;
    std::array<Slot, 3> slots_;
    // Pictures recorded, those of them the host has told the end of, those the worker is through with.
    // More than one can wait for the host: with frame generation it records a picture up to half a
    // frame before it sends it, and that can be longer than a frame before the card is done with it.
    size_t recorded_ = 0, producer_ = 0, consumer_ = 0;
    unsigned pendingPresents_ = 0;  // since the oldest frame that waits was the oldest
    bool encoderFaulted_ = false;   // worker only
    unsigned waitFailures_ = 0;     // worker only
    std::atomic<size_t> submitted_{0}, completed_{0};
    std::mutex complete_mutex_;
    std::condition_variable complete_cv_;
    std::mutex worker_mutex_;
    uint64_t last_time_ = 0, last_epoch_ = 0;
    std::atomic<uint64_t> fallback_extent_{0};
    HardwareEncoder encoder_;
    Bytes pixels_; // Reused by the serial readback worker.
    size_t history_bytes_ = 0;
    bool h264_ = false;
    std::mutex mutex_;
    uint64_t history_epoch_ = 0;
    bool history_hdr_ = false;
    uint64_t history_period_ = period_us;
    unsigned width_ = 0, height_ = 0;
    struct Captured : PictureFrame { std::shared_ptr<std::atomic<uint64_t>> stop; };
    std::shared_ptr<std::atomic<uint64_t>> active_;
    std::deque<Captured> history_;
    void make_room(size_t incoming, uint64_t now);
    std::atomic<uint64_t> keep_us_{window_us}, min_interval_us_{0}, thinned_{0}, missed_{0};
    std::atomic<size_t> max_bytes_{0}, held_bytes_{0}, held_pictures_{0}; // zero: the built-in limits
};
} // namespace replay::picture
