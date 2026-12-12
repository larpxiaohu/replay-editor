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
#include <deque>
#include <memory>
#include <mutex>
#include <optional>

namespace replay::picture {
struct PictureFrame {
    uint64_t time;
    std::shared_ptr<const std::vector<uint8_t>> blocks;
    uint64_t last = UINT64_MAX;
};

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
    static std::optional<Clip> parse(const format::Track &);
    bool hdr() const { return hdr_; }
    bool read_hdr(uint64_t pts, std::vector<uint8_t>& rgb48) const;
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    size_t frames() const { return frames_.size(); }
    // Decode the frame held at this clip-relative microsecond into a one-frame window.
    std::optional<playback::FrameClip> sample(uint64_t pts) const;
};

class Track {
  public:
    static constexpr uint64_t period_us = 125000, window_us = 60000000;
    static constexpr size_t payload_limit = 480ull * 1036800;
    static constexpr size_t video_limit = 192ull << 20, frame_limit = 65536;
    explicit Track(LocalRecordingEpoch current);
    ~Track();
    Track(const Track &) = delete;
    // Call on the present thread before overlays, with a completion hook installed.
    bool record(bool armed, const XiaohuPresent &, DXGI_COLOR_SPACE_TYPE) noexcept;
    // v1 reports submission on the presenter. v2 reports retirement on a host worker.
    void submitted(uint64_t frame, ID3D12CommandQueue *) noexcept;
    void retired(uint64_t frame, bool success) noexcept;
    // Non-render thread. Returns completed pictures within [begin,end], host microseconds.
    Clip snapshot(uint64_t begin, uint64_t end);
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
    std::mutex producer_mutex_;
    void process(Slot &);
    void publish(const Slot &, Bytes, bool h264);
    LocalRecordingEpoch current_;
    PTP_WORK work_;
    std::array<Slot, 3> slots_;
    size_t producer_ = 0, consumer_ = 0;
    bool pending_ = false;
    std::atomic<size_t> submitted_{0}, completed_{0};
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
};
} // namespace replay::picture
