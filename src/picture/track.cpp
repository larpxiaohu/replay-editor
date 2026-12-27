// SPDX-License-Identifier: GPL-3.0-only
#include "track.hpp"
#include "bc1.hpp"
#include "replay/fault_guard.hpp"
#include "../color/hdr_row.h"
#include "../color/sdr_row.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace replay::picture {
namespace {
constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
bool is_hdr(DXGI_COLOR_SPACE_TYPE space) {
    return space == pq || space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
}
// Limit retained native-resolution pictures to the same rolling memory budget.
uint64_t cadence(bool hdr, unsigned w, unsigned h, uint64_t keep, size_t budget) {
    const size_t bytes = hdr ? size_t(w) * h * 4 : bc1::size(w, h);
    const size_t limit = budget ? std::min(budget, Track::payload_limit) : Track::payload_limit;
    // The clip format holds at most 480 pictures of this kind.
    const auto frames = bytes ? std::min<uint64_t>(limit / bytes, Track::window_us / Track::period_us) : 0;
    if (!frames) return keep;
    return std::max(Track::period_us, (keep + frames - 1) / frames);
}
uint64_t read_le(const uint8_t* p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}
bool is_black_rgba(const uint8_t* rgba, unsigned w, unsigned h) {
    if (!rgba || !w || !h) return true;
    const unsigned stepX = std::max(1u, w / 64u);
    const unsigned stepY = std::max(1u, h / 64u);
    size_t total = 0, bright = 0;
    double sumLuma = 0.0;
    for (unsigned y = 0; y < h; y += stepY) {
        const uint8_t* row = rgba + size_t(y) * w * 4;
        for (unsigned x = 0; x < w; x += stepX) {
            const uint8_t r = row[size_t(x) * 4 + 0];
            const uint8_t g = row[size_t(x) * 4 + 1];
            const uint8_t b = row[size_t(x) * 4 + 2];
            ++total;
            if (r > 10 || g > 10 || b > 10) ++bright;
            sumLuma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
        }
    }
    if (!total) return true;
    return bright == 0 || (bright * 200 < total && sumLuma < 2.0 * double(total));
}
}
bool inspect_file_coverage(const std::filesystem::path& path, bool& has_picture, float& coverage_percent) {
    has_picture = false;
    coverage_percent = -1.f;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    uint8_t head[16];
    if (!in.read(reinterpret_cast<char*>(head), sizeof(head))) return false;
    if (read_le(head, 4) != format::fourcc('V', 'C', 'L', 'P') || (head[4] != 1 && head[4] != 2) || head[5] != 0)
        return false;
    const uint64_t trackCount = read_le(head + 14, 2);
    if (trackCount > 128) return false;
    for (uint64_t t = 0; t < trackCount; ++t) {
        uint8_t th[14];
        if (!in.read(reinterpret_cast<char*>(th), sizeof(th))) return false;
        const uint32_t tag = uint32_t(read_le(th, 4));
        const uint16_t version = uint16_t(read_le(th + 4, 2));
        const uint64_t payloadSize = read_le(th + 6, 8);
        if (tag != Clip::tag) {
            if (payloadSize > uint64_t(std::numeric_limits<std::streamoff>::max())) return false;
            in.seekg(std::streamoff(payloadSize), std::ios::cur);
            if (!in) return false;
            continue;
        }
        if (version < 1 || version > 6 || payloadSize < 20) {
            has_picture = false;
            coverage_percent = 0.f;
            return true;
        }
        uint8_t ph[20];
        if (!in.read(reinterpret_cast<char*>(ph), sizeof(ph))) return false;
        const unsigned w = unsigned(read_le(ph + 0, 4));
        const unsigned h = unsigned(read_le(ph + 4, 4));
        const uint64_t durUs = read_le(ph + 8, 8);
        const uint64_t count = read_le(ph + 16, 4);
        const bool gaps = version > 3;
        const bool isH264 = version == 2 || version == 5;
        const bool isHdr = version == 3 || version == 6;
        if (!w || !h || w > max_dimension || h > max_dimension || uint64_t(w) * h > max_pixels ||
            !count || count > (isH264 ? Track::frame_limit : Track::window_us / Track::period_us)) {
            has_picture = false;
            coverage_percent = 0.f;
            return true;
        }
        if (!gaps) {
            uint8_t ptsBuf[8];
            if (!in.read(reinterpret_cast<char*>(ptsBuf), sizeof(ptsBuf))) return false;
            const uint64_t firstPts = read_le(ptsBuf, 8);
            if (firstPts > durUs) {
                has_picture = false;
                coverage_percent = 0.f;
                return true;
            }
            const uint64_t covered = durUs - firstPts;
            has_picture = durUs == 0 ? (count > 0) : (covered > 0);
            coverage_percent = durUs ? float(std::min(100.0, 100.0 * double(covered) / double(durUs)))
                                     : (count ? 100.f : 0.f);
            return true;
        }
        const uint64_t fixedBytes = isHdr ? uint64_t(w) * h * 4 : uint64_t(bc1::size(w, h));
        struct FrameSpan { uint64_t pts, last; };
        std::vector<FrameSpan> spans;
        spans.reserve(size_t(count));
        for (uint64_t i = 0; i < count; ++i) {
            uint8_t fh[20];
            const size_t fhLen = isH264 ? 20u : 16u;
            if (!in.read(reinterpret_cast<char*>(fh), std::streamsize(fhLen))) return false;
            const uint64_t pts = read_le(fh, 8);
            const uint64_t last = read_le(fh + 8, 8);
            const uint64_t bytes = isH264 ? read_le(fh + 16, 4) : fixedBytes;
            if (pts > durUs || last < pts || last > durUs) return false;
            spans.push_back({pts, last});
            if (bytes > uint64_t(std::numeric_limits<std::streamoff>::max())) return false;
            in.seekg(std::streamoff(bytes), std::ios::cur);
            if (!in) return false;
        }
        uint64_t covered = 0;
        for (size_t i = 0; i < spans.size(); ++i) {
            const uint64_t a = spans[i].pts;
            uint64_t b = durUs;
            if (i + 1 < spans.size()) {
                b = spans[i].last >= spans[i + 1].pts ? spans[i + 1].pts : (spans[i].last + 1);
            } else {
                b = spans[i].last >= durUs ? durUs : std::min(durUs, spans[i].last + 1);
            }
            if (b > a) covered += (b - a);
        }
        covered = std::min(covered, durUs);
        has_picture = durUs == 0 ? (!spans.empty()) : (covered > 0);
        coverage_percent = durUs ? float(std::min(100.0, 100.0 * double(covered) / double(durUs)))
                                 : (!spans.empty() ? 100.f : 0.f);
        return true;
    }
    has_picture = false;
    coverage_percent = 0.f;
    return true;
}

Coverage Clip::coverage(uint64_t begin_us, uint64_t end_us) const {
    Coverage out{};
    const uint64_t clampedEnd = std::min(end_us, duration_);
    if (begin_us > clampedEnd) return out;
    out.duration_us = clampedEnd - begin_us;
    if (frames_.empty()) return out;
    if (begin_us == clampedEnd) {
        if (const auto* f = frame_at(begin_us)) {
            out.frames = 1;
            out.first_us = out.last_us = f->time;
        }
        return out;
    }
    bool any = false;
    for (size_t i = 0; i < frames_.size(); ++i) {
        const uint64_t a = frames_[i].time;
        uint64_t b = duration_;
        if (i + 1 < frames_.size()) {
            b = frames_[i].last >= frames_[i + 1].time ? frames_[i + 1].time : (frames_[i].last + 1);
        } else {
            b = frames_[i].last >= duration_ ? duration_ : std::min(duration_, frames_[i].last + 1);
        }
        const uint64_t lo = std::max(a, begin_us);
        const uint64_t hi = std::min(b, clampedEnd);
        if (hi > lo) {
            out.covered_us += (hi - lo);
            ++out.frames;
            if (!any) { out.first_us = lo; any = true; }
            out.last_us = hi;
        }
    }
    out.covered_us = std::min(out.covered_us, out.duration_us);
    return out;
}

bool Clip::select_thumbnail(std::vector<uint8_t>& rgba, unsigned& width, unsigned& height) const {
    if (frames_.empty() || !width_ || !height_) return false;
    std::vector<size_t> candidates;
    auto push_unique = [&](size_t idx) {
        if (idx >= frames_.size()) return;
        if (std::find(candidates.begin(), candidates.end(), idx) == candidates.end())
            candidates.push_back(idx);
    };
    auto add_target = [&](uint64_t target) {
        if (const auto* f = frame_at(target)) {
            push_unique(size_t(f - frames_.data()));
            return;
        }
        auto it = std::lower_bound(frames_.begin(), frames_.end(), target,
                                   [](const PictureFrame& f, uint64_t t) { return f.time < t; });
        if (it == frames_.end()) push_unique(frames_.size() - 1);
        else if (it == frames_.begin()) push_unique(0);
        else {
            auto prev = std::prev(it);
            const uint64_t dPrev = target - prev->time;
            const uint64_t dCur = it->time - target;
            push_unique(size_t((dPrev <= dCur ? prev : it) - frames_.begin()));
        }
    };
    add_target(duration_ / 3);
    add_target(duration_ / 2);
    add_target((duration_ * 2) / 3);
    add_target(duration_ / 6);
    add_target((duration_ * 5) / 6);
    push_unique(0);
    push_unique(frames_.size() - 1);
    for (size_t k = 1; k <= 8; ++k) push_unique((frames_.size() * k) / 9);

    for (size_t idx : candidates) {
        const uint64_t pts = frames_[idx].time;
        auto window = sample(pts);
        if (!window) continue;
        const uint8_t* pixels = window->sample(pts);
        if (!pixels) continue;
        if (!is_black_rgba(pixels, width_, height_)) {
            width = width_;
            height = height_;
            rgba.assign(pixels, pixels + size_t(width_) * height_ * 4);
            return true;
        }
    }
    return false;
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
std::optional<uint64_t> Clip::frame_time(uint64_t pts) const {
    if (const auto* frame = frame_at(pts)) return frame->time;
    return {};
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
void Track::wait_submitted(uint64_t epoch, unsigned timeout_ms) {
    const size_t target = submitted_.load();
    if (completed_.load() >= target) return;
    std::unique_lock lock(complete_mutex_);
    complete_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
        return completed_.load() >= target || (current_ && current_() != epoch);
    });
}

bool Track::record(bool armed, const XiaohuPresent &p, DXGI_COLOR_SPACE_TYPE space) noexcept {
    std::lock_guard lock(producer_mutex_);
    if (!armed) {
        if (active_) active_->store(p.timestamp_ns / 1000);
        active_.reset();
        return false;
    }
    // The host never said what became of this frame. Give the picture up, or
    // there would be none for the rest of the session.
    if (recorded_ != producer_ && ++pendingPresents_ > 120) oldest_done(false);
    if (!current_) return false;
    // Present times wander; a quarter of the spacing keeps 30 a second at 30.
    if (const auto spacing = min_interval_us_.load(std::memory_order_relaxed)) {
        const auto time = p.timestamp_ns / 1000;
        if (last_epoch_ && time > last_time_ && time - last_time_ < spacing - spacing / 4) return false;
    }
    if (recorded_ - completed_.load() >= slots_.size()) {
        missed_.fetch_add(1, std::memory_order_relaxed); // The worker is behind: this picture is lost, no wait.
        return false;
    }
    auto &slot = slots_[recorded_ % slots_.size()];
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
        if (!desc.Width || !desc.Height || desc.Width > max_dimension || desc.Height > max_dimension ||
            desc.Width * desc.Height > max_pixels)
            return false;
        const auto extent = (desc.Width << 32) | desc.Height;
        if (epoch == last_epoch_ && (is_hdr(space) || fallback_extent_.load() == extent) &&
            time - last_time_ < cadence(is_hdr(space), unsigned(desc.Width), desc.Height, keep_us_.load(), max_bytes_.load()))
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
        if (recorded_ == producer_) pendingPresents_ = 0;
        ++recorded_;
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
    size_t at = producer_;
    while (at != recorded_ && slots_[at % slots_.size()].frame != frame) ++at;
    if (at == recorded_ || (queue && queue != slots_[at % slots_.size()].queue.Get()))
        return;
    // The host tells them in order: of an older one nothing more will come.
    while (producer_ != at) oldest_done(false);
    oldest_done(success);
}
// One that failed ends its run of pictures. A picture recorded behind it before that was known
// goes with it.
void Track::oldest_done(bool usable) noexcept {
    auto &slot = slots_[producer_ % slots_.size()];
    slot.usable = usable;
    if (!usable) {
        slot.stop->store(std::min(slot.time, slot.stop->load()));
        if (active_ == slot.stop) active_.reset();
    }
    pendingPresents_ = 0;
    submitted_.store(++producer_);
    SubmitThreadpoolWork(work_);
}
void CALLBACK Track::finish(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept {
    auto &self = *static_cast<Track *>(context);
    // The game's own threads come first. The presenter takes none of this worker's locks.
    struct Below {
        const int before = GetThreadPriority(GetCurrentThread());
        Below() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
        ~Below() { SetThreadPriority(GetCurrentThread(), before); }
    } below;
    std::lock_guard serial(self.worker_mutex_);
    auto &slot = self.slots_[self.consumer_ % self.slots_.size()];
    if (self.consumer_ == self.submitted_.load())
        return;
    bool arrived = false;
    if (slot.usable) {
        try {
            slot.capture.wait(slot.queue.Get());
            arrived = true;
        } catch (...) {
            // A stall costs this picture. A card that keeps failing is left alone.
            if (++self.waitFailures_ >= 3) slot.retired = true;
        }
    }
    if (!arrived) {
        // Nobody knows whether the card still writes here: keep the destination alive
        // and start with a new one. The game's back buffer must be let go, or no window
        // could be resized any more.
        slot.capture.retainPendingCopy();
        slot.capture = {};
    }
    if (arrived) {
        try {
            self.process(slot);
        } catch (...) { /* Drop this sample on allocation failure. */
        }
    }
    {
        std::lock_guard lock(self.complete_mutex_);
        self.completed_.store(++self.consumer_);
    }
    self.complete_cv_.notify_all();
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
    if (!hardware) {
        // release() may empty the history at any moment once recording has stopped.
        std::lock_guard lock(mutex_);
        if (history_epoch_ == slot.epoch && !history_.empty() &&
            slot.time - history_.back().time < cadence(false, w, h, keep_us_.load(), max_bytes_.load()))
            return;
    }
    Bytes bytes;
    slot.capture.copyPixels(pixels_, false);
    if (hardware) {
        // The card maker's encoder runs in here. A fault in it costs the encoder, not the game.
        if (!encoderFaulted_ && !safety::attempt([&] { bytes = encoder_.encode(pixels_, w, h, slot.capture.bgra()); })) {
            encoderFaulted_ = true;
            encoder_.abandon();
            bytes = {};
        }
        hardware = !bytes.empty();
        if (!hardware && !encoderFaulted_) encoder_.close();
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
    history_period_ = cadence(history_hdr_, w, h, keep_us_.load(), max_bytes_.load());
    history_epoch_ = slot.epoch;
    width_ = w;
    height_ = h;
    h264_ = h264;
    make_room(blocks->size(), slot.time);
    history_.push_back({{slot.time, blocks}, slot.stop});
    history_bytes_ += blocks->size();
    held_bytes_ = history_bytes_;
    held_pictures_ = history_.size();
}
void Track::release() {
    std::deque<Captured> gone;
    std::lock_guard lock(mutex_);
    gone.swap(history_);
    history_bytes_ = 0;
    held_bytes_ = held_pictures_ = 0;
}
void Track::make_room(size_t incoming, uint64_t now) {
    const auto keep = keep_us_.load();
    const size_t wanted = max_bytes_.load();
    const size_t budget = wanted ? wanted : h264_ ? video_limit : payload_limit;
    const size_t most = h264_ ? frame_limit : window_us / period_us;
    auto drop_front = [&] {
        history_bytes_ -= history_.front().blocks->size();
        history_.pop_front();
    };
    while (!history_.empty() && now - history_.front().time >= keep) drop_front();
    if (history_bytes_ + incoming <= budget && history_.size() < most) return;
    if (wanted) {
        // Going a fifth below the limit keeps this from running again for each new picture.
        const size_t target = budget - budget / 5;
        thinned_ += thin_pictures(history_, history_bytes_, target > incoming ? target - incoming : 0, now);
    }
    while (!history_.empty() && (history_bytes_ + incoming > budget || history_.size() >= most)) drop_front();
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
        if (recorded_ != producer_) {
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
