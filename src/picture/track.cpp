// SPDX-License-Identifier: GPL-3.0-only
#include "track.hpp"
#include "bc1.hpp"
#include "../color/hdr_row.h"
#include "../color/sdr_row.h"
#include <stdexcept>

namespace replay::picture {
namespace {
constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
bool is_hdr(DXGI_COLOR_SPACE_TYPE space) {
    return space == pq || space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
}
// Limit retained native-resolution pictures to the same rolling memory budget.
uint64_t cadence(bool hdr, size_t pixels) {
    if (!hdr) return Track::period_us;
    const auto frames = Track::payload_limit / (4 * pixels);
    return std::max(Track::period_us, (Track::window_us + frames - 1) / frames);
}
}
const PictureFrame* Clip::frame_at(uint64_t pts) const {
    if (pts > duration_)
        return {};
    auto next = std::upper_bound(frames_.begin(), frames_.end(), pts,
                                 [](uint64_t t, const PictureFrame &f) { return t < f.time; });
    if (next == frames_.begin())
        return {};
    const auto& frame = *std::prev(next);
    return pts <= frame.last ? &frame : nullptr;
}
bool Clip::read_hdr(uint64_t pts, std::vector<uint8_t>& rgb48) const {
    auto* frame = frame_at(pts);
    if (!hdr_ || !frame) return false;
    size_t pixels = size_t(width_)*height_;
    rgb48.resize(pixels*6);
    color::hdrRow(frame->blocks->data(), rgb48.data(), pixels, pq);
    return true;
}
std::optional<playback::FrameClip> Clip::sample(uint64_t pts) const {
    auto* frame = frame_at(pts);
    if (!frame) return {};
    std::vector<uint8_t> pixels;
    if (hdr_) {
        pixels.resize(size_t(width_)*height_*4);
        color::sdrRow(frame->blocks->data(), pixels.data(), size_t(width_)*height_, pq);
        // Replay pictures cover the frame even when swapchain alpha was unused.
        for (size_t alpha=3; alpha<pixels.size(); alpha+=4) pixels[alpha]=255;
    } else if (h264_) pixels = decodeH264(*frame->blocks, width_, height_);
    else pixels = bc1::decode(*frame->blocks, width_, height_);
    if (pixels.empty()) return {};
    playback::FrameClip window(width_, height_, pixels.size());
    if (!window.append(frame->time, pixels.data(), width_ * 4, pixels.size()))
        return {};
    return window;
}

Track::Track(LocalRecordingEpoch current)
    : current_(current), work_(CreateThreadpoolWork(finish, this, nullptr)) {
    if (!work_)
        throw std::runtime_error("Create picture-track worker");
}
Track::~Track() {
    drain();
    CloseThreadpoolWork(work_);
}
void Track::drain() { WaitForThreadpoolWorkCallbacks(work_, FALSE); }

bool Track::record(bool armed, const XiaohuPresent &p, DXGI_COLOR_SPACE_TYPE space) noexcept {
    std::lock_guard lock(producer_mutex_);
    if (!armed) {
        if (active_) active_->store(p.timestamp_ns / 1000);
        active_.reset();
        return false;
    }
    if (!current_ || pending_ || producer_ - completed_.load() >= slots_.size())
        return false;
    auto &slot = slots_[producer_ % slots_.size()];
    if (slot.retired)
        return false;
    try {
        const auto epoch = current_();
        const auto time = p.timestamp_ns / 1000;
        if (!epoch || (epoch == last_epoch_ && time <= last_time_))
            return false;
        auto *surface = static_cast<ID3D12Resource *>(p.back_buffer);
        auto *list = static_cast<ID3D12GraphicsCommandList *>(p.command_list);
        if (!surface || !p.queue || !list)
            return false;
        auto desc = surface->GetDesc();
        if (!desc.Width || !desc.Height || desc.Width > 16384 || desc.Height > 16384 ||
            desc.Width * desc.Height > 1920ull * 1080)
            return false;
        const auto extent = (desc.Width << 32) | desc.Height;
        if (epoch == last_epoch_ && (is_hdr(space) || fallback_extent_.load() == extent) && time - last_time_ < cadence(is_hdr(space), desc.Width*desc.Height))
            return false;
        if (slot.capture.width() != desc.Width || slot.capture.height() != desc.Height ||
            slot.format != desc.Format || slot.space != space || slot.queue.Get() != p.queue)
            slot.capture = {};
        if (!active_) active_ = std::make_shared<std::atomic<uint64_t>>(UINT64_MAX);
        slot.stop = active_;
        slot.capture.record(list, surface, space);
        slot.queue = static_cast<ID3D12CommandQueue *>(p.queue);
        slot.format = desc.Format;
        slot.space = space;
        slot.frame = p.frame;
        last_time_ = slot.time = time;
        last_epoch_ = slot.epoch = epoch;
        pending_ = true;
        return true;
    } catch (...) {
        slot.capture = {};
        return false;
    }
}
void Track::submitted(uint64_t frame, ID3D12CommandQueue *queue) noexcept {
    if (queue) complete(frame, queue, true);
}
void Track::retired(uint64_t frame, bool success) noexcept {
    complete(frame, nullptr, success);
}
void Track::complete(uint64_t frame, ID3D12CommandQueue* queue, bool success) noexcept {
    std::lock_guard lock(producer_mutex_);
    if (!pending_)
        return;
    auto &slot = slots_[producer_ % slots_.size()];
    if (frame != slot.frame || (queue && queue != slot.queue.Get()))
        return;
    slot.usable = success;
    if (!success) {
        slot.stop->store(std::min(slot.time, slot.stop->load()));
        if (active_ == slot.stop) active_.reset();
    }
    pending_ = false;
    submitted_.store(++producer_);
    SubmitThreadpoolWork(work_);
}
void CALLBACK Track::finish(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept {
    auto &self = *static_cast<Track *>(context);
    std::lock_guard serial(self.worker_mutex_);
    auto &slot = self.slots_[self.consumer_ % self.slots_.size()];
    if (self.consumer_ == self.submitted_.load())
        return;
    try {
        slot.capture.wait(slot.queue.Get());
    } catch (...) {
        slot.retired = true;
    }
    if (!slot.retired && slot.usable) {
        try {
            self.process(slot);
        } catch (...) { /* Drop this sample on allocation failure. */
        }
    }
    self.completed_.store(++self.consumer_);
}
void Track::process(Slot &slot) {
    if (current_() != slot.epoch)
        return;
    auto w = slot.capture.width(), h = slot.capture.height();
    const auto extent = (uint64_t(w) << 32) | h;
    if (is_hdr(slot.space)) {
        Bytes bytes;
        slot.capture.copyPq10(bytes);
        publish(slot,std::move(bytes),false);
        return;
    }
    bool hardware = fallback_extent_.load() != extent;
    if (!hardware && history_epoch_ == slot.epoch && !history_.empty() &&
        slot.time - history_.back().time < period_us)
        return;
    Bytes bytes;
    slot.capture.copyPixels(pixels_, false);
    if (hardware) {
        bytes = encoder_.encode(pixels_, w, h, slot.capture.bgra());
        hardware = !bytes.empty();
        fallback_extent_.store(hardware ? 0 : extent);
    }
    if (!hardware)
        bytes = bc1::encode(pixels_, w, h, slot.capture.bgra());
    publish(slot, std::move(bytes), hardware);
}
void Track::publish(const Slot &slot, Bytes bytes, bool h264) {
    auto blocks = std::make_shared<const Bytes>(std::move(bytes));
    const auto w = slot.capture.width(), h = slot.capture.height();
    std::lock_guard lock(mutex_);
    if (current_() != slot.epoch)
        return;
    if (history_epoch_ != slot.epoch || w != width_ || h != height_ || h264 != h264_ || history_hdr_ != is_hdr(slot.space)) {
        history_.clear();
        history_bytes_ = 0;
    }
    history_hdr_ = is_hdr(slot.space);
    history_period_ = cadence(history_hdr_,size_t(w)*h);
    history_epoch_ = slot.epoch;
    width_ = w;
    height_ = h;
    h264_ = h264;
    const auto budget = h264 ? video_limit : payload_limit;
    while (!history_.empty() &&
           (slot.time - history_.front().time >= window_us || history_.size() >= frame_limit ||
            history_bytes_ + blocks->size() > budget)) {
        history_bytes_ -= history_.front().blocks->size();
        history_.pop_front();
    }
    history_.push_back({{slot.time, blocks}, slot.stop});
    history_bytes_ += blocks->size();
}
Clip Track::snapshot(uint64_t begin, uint64_t end) {
    Clip clip;
    if (begin > end || !current_)
        return clip;
    // A save can race a retirement. Bound the preceding picture until the
    // pending timestamp has a known outcome, including in serialized clips.
    std::shared_ptr<std::atomic<uint64_t>> pendingSegment;
    uint64_t pendingTime = UINT64_MAX;
    {
        std::lock_guard lock(producer_mutex_);
        if (pending_) {
            const auto& slot = slots_[producer_ % slots_.size()];
            pendingSegment = slot.stop;
            pendingTime = slot.time;
        }
    }
    std::lock_guard lock(mutex_);
    if (!history_epoch_ || current_() != history_epoch_ || history_.empty())
        return clip;
    clip.h264_ = h264_;
    clip.hdr_ = history_hdr_;
    clip.width_ = width_;
    clip.height_ = height_;
    clip.duration_ = end - begin;
    auto first = std::lower_bound(history_.begin(), history_.end(), begin,
                                  [](const PictureFrame &f, uint64_t t) { return f.time < t; });
    auto append = [&](const Captured& f) {
        const auto start = std::max(f.time,begin);
        const auto stop = std::min(f.stop->load(), f.stop == pendingSegment ? pendingTime : UINT64_MAX);
        if (start < stop) clip.frames_.push_back({start-begin,f.blocks,std::min(stop-1,end)-begin});
    };
    // A cut between samples starts on the picture already on screen.
    if (first != history_.begin() && (first == history_.end() || first->time != begin)) {
        auto &prior = *std::prev(first);
        if (first != history_.end() || prior.stop->load()!=UINT64_MAX || begin-prior.time<=history_period_) append(prior);
    }
    for (; first != history_.end() && first->time <= end; ++first)
        append(*first);
    if (current_() != history_epoch_)
        return {};
    return clip;
}
} // namespace replay::picture
