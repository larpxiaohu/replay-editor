// SPDX-License-Identifier: GPL-3.0-only
#include "replay/scene_history.hpp"
#include "replay/fault_guard.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace replay::tracks {
namespace {
constexpr std::uint64_t interval_us[detail_levels] = {0, 66000, 66000, 99000};
// How much smaller the record gets with the next step, for deciding when to go back up.
constexpr double step_ratio[detail_levels] = {2.0, 1.8, 1.8, 1.0};
constexpr unsigned hold_blocks = 5;

float distance2(const Transform& t, const std::array<float, 3>& p) {
    float d = 0;
    for (unsigned i = 0; i < 3; ++i) d += (t.position[i] - p[i]) * (t.position[i] - p[i]);
    return std::isfinite(d) ? d : std::numeric_limits<float>::max();
}
std::uint64_t wall_us() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
}

void reduce_detail(Frame& f, Detail detail) {
    if (detail < Detail::near_only) return;
    const std::size_t rigs = detail == Detail::near_only ? 8 : 3;
    const Character* player = nullptr;
    if (f.characters)
        for (const auto& c : *f.characters)
            if (c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) player = &c;
    std::array<float, 3> focus{};
    if (player) focus = player->transform.position;
    else if (f.camera) focus = f.camera->position;
    else return; // Nothing tells near from far.
    const auto own = player ? player->stable_id : 0;
    const auto ride = player ? player->parent_id : 0;

    std::vector<float> order;
    auto collect = [&](const auto& list) {
        if (list) for (const auto& e : *list)
            if (!e.qts_bones.empty() && e.stable_id != own && (!ride || e.stable_id != ride))
                order.push_back(distance2(e.transform, focus));
    };
    collect(f.characters);
    collect(f.vehicles);
    collect(f.props);
    if (order.size() > rigs) {
        std::nth_element(order.begin(), order.begin() + std::ptrdiff_t(rigs - 1), order.end());
        const float reach = order[rigs - 1];
        auto strip = [&](auto& list) {
            if (list) for (auto& e : *list)
                if (!e.qts_bones.empty() && e.stable_id != own && (!ride || e.stable_id != ride) &&
                    distance2(e.transform, focus) > reach) {
                    e.qts_bones.clear();
                    e.bone_layout_id = 0;
                }
        };
        strip(f.characters);
        strip(f.vehicles);
        strip(f.props);
    }
    if (detail == Detail::minimum && f.props)
        f.props->erase(std::remove_if(f.props->begin(), f.props->end(), [&](const Prop& p) {
            return distance2(p.transform, focus) > 30.f * 30.f;
        }), f.props->end());
}

SceneHistory::SceneHistory() = default;
SceneHistory::~SceneHistory() {
    stop_.store(true);
    {
        std::lock_guard lock(mutex_);
        wake_.notify_all();
        flushed_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
}

bool SceneHistory::offer(std::uint64_t time_us, std::shared_ptr<const SceneSample> sample) noexcept {
    if (!sample) return false;
    if (!started_) {
        try {
            worker_ = std::thread([this] { run(); });
            started_ = true;
        } catch (...) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
    const auto head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) >= queue_slots) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    auto& slot = queue_[head % queue_slots];
    slot.time = time_us;
    slot.flags = pending_;
    slot.generation = generation_.load(std::memory_order_relaxed);
    slot.sample = std::move(sample);
    pending_ = 0;
    head_.store(head + 1, std::memory_order_seq_cst);
    if (head + 1 - tail_.load(std::memory_order_relaxed) >= hurry_slots && !hurry_.exchange(true))
        SetThreadPriority(worker_.native_handle(), THREAD_PRIORITY_NORMAL);
    // The worker looks at the queue by itself; only a sleeping one needs a call.
    if (idle_.exchange(false, std::memory_order_seq_cst)) wake_.notify_all();
    return true;
}
void SceneHistory::next_world() noexcept { pending_ |= flag_world; }
void SceneHistory::clear() noexcept {
    generation_.fetch_add(1);
    pending_ = 0;
}
void SceneHistory::set_limits(std::uint64_t window_us, std::size_t bytes) noexcept {
    window_us_.store(window_us);
    limit_.store(bytes);
}
void SceneHistory::on_beat(std::function<void()> fn) {
    std::lock_guard lock(mutex_);
    beat_ = std::move(fn);
}
void SceneHistory::release() {
    SceneBlock unfinished;
    builder_.finish(unfinished);
    snap_.reset();
    std::deque<std::shared_ptr<const HistoryBlock>> gone;
    std::lock_guard lock(mutex_);
    gone.swap(blocks_);
    bytes_ = 0;
    held_us_ = 0;
    detail_ = 0;
}
SceneHistory::Stats SceneHistory::stats() const noexcept {
    return {accepted_.load(), dropped_.load(), thinned_.load(), held_us_.load(),
            bytes_.load(), limit_.load(), detail_.load()};
}

void SceneHistory::run() noexcept {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    SetThreadDescription(GetCurrentThread(), L"Replay scene recorder");
    unsigned quiet = 0;
    while (!stop_.load()) {
        const auto start = wall_us();
        bool any = false;
        safety::guard([&] {
            for (auto tail = tail_.load(std::memory_order_relaxed);
                 !stop_.load() && tail != head_.load(std::memory_order_acquire); ++tail) {
                auto item = std::move(queue_[tail % queue_slots]);
                queue_[tail % queue_slots] = {};
                tail_.store(tail + 1, std::memory_order_release);
                any = true;
                // Short of memory: this sample is lost, recording goes on.
                try { consume(item); }
                catch (const std::bad_alloc&) { dropped_.fetch_add(1, std::memory_order_relaxed); }
            }
        });
        work_us_ += wall_us() - start;
        // Asked of Windows, not of the flag: the lift may arrive after the queue is empty.
        if (GetThreadPriority(GetCurrentThread()) != THREAD_PRIORITY_BELOW_NORMAL)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        hurry_.store(false);
        std::function<void()> beat;
        {
            std::unique_lock lock(mutex_);
            const auto live = generation_.load();
            // A cleared session gives its memory back even if nothing follows it.
            if (!blocks_.empty() && blocks_.back()->generation != live) {
                blocks_.clear();
                bytes_ = 0;
                held_us_ = 0;
            }
            if (flush_wanted_ != flush_done_ && tail_.load() == head_.load()) {
                const auto wanted = flush_wanted_;
                lock.unlock();
                safety::guard([&] { try { seal(); } catch (const std::bad_alloc&) {} });
                lock.lock();
                flush_done_ = wanted;
                flushed_.notify_all();
            }
            quiet = any ? 0 : quiet + 1;
            const auto now = wall_us();
            if (now - last_beat_ >= 2000000) {
                last_beat_ = now;
                beat = beat_;
            }
            if (!beat && !stop_.load() && flush_wanted_ == flush_done_) {
                if (quiet < 40) {
                    wake_.wait_for(lock, std::chrono::milliseconds(50));
                } else {
                    // Nothing recorded for two seconds. Sleep until the next sample; the time
                    // limit covers a call that slips in between the look and the sleep.
                    idle_.store(true, std::memory_order_seq_cst);
                    if (tail_.load() == head_.load(std::memory_order_seq_cst))
                        wake_.wait_for(lock, std::chrono::milliseconds(1000));
                    idle_.store(false);
                }
            }
        }
        if (beat) safety::guard([&] { beat(); });
    }
}

void SceneHistory::consume(Item& item) {
    const auto live = generation_.load();
    if (item.generation != item_generation_) {
        // Another session. Nothing from the old one may stay.
        SceneBlock old;
        builder_.finish(old);
        snap_.reset();
        item_generation_ = item.generation;
        world_ = 0;
        last_time_ = 0;
    }
    if (item.generation != live) return;
    if (item.flags) seal();
    if (item.flags & flag_world) ++world_;
    if (last_time_ && item.time <= last_time_) return;

    const auto* raw = item.sample->raw();
    const bool open = !builder_.empty() || snap_;
    const auto began = !builder_.empty() ? builder_.first_us() : snap_ ? snap_->first_us : item.time;
    if (open && item.time - began >= block_us) seal();

    if (raw) {
        if (!builder_.empty()) seal();
        if (!snap_) {
            snap_ = std::make_shared<HistoryBlock>();
            snap_->first_us = item.time;
        }
        auto& out = snap_->snap;
        const auto at = out.size();
        const auto size = std::uint32_t(raw->size());
        out.resize(at + 12 + size);
        std::memcpy(out.data() + at, &item.time, 8);
        std::memcpy(out.data() + at + 8, &size, 4);
        if (size) std::memcpy(out.data() + at + 12, raw->data(), size);
        snap_->last_us = item.time;
        ++snap_->frames;
    } else {
        // Detail changes only between blocks, a full queue thins at once.
        const auto level = detail_.load();
        const bool behind = head_.load() - tail_.load() > queue_slots / 2;
        const auto spacing = behind ? std::max<std::uint64_t>(interval_us[level], 66000) : interval_us[level];
        if (!builder_.empty() && spacing && item.time - last_time_ < spacing - spacing / 4) {
            thinned_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (snap_) seal();
        Frame frame;
        if (!item.sample->read(frame)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        item.sample.reset(); // Returns the snapshot buffer to its pool early.
        reduce_detail(frame, static_cast<Detail>(level));
        if (!builder_.add(item.time, frame)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    last_time_ = item.time;
    accepted_.fetch_add(1, std::memory_order_relaxed);
}

void SceneHistory::seal() {
    std::shared_ptr<HistoryBlock> block;
    if (snap_) {
        block = std::move(snap_);
        snap_.reset();
        block->snap.shrink_to_fit();
    } else {
        SceneBlock scene;
        if (!builder_.finish(scene)) return;
        block = std::make_shared<HistoryBlock>();
        block->first_us = scene.first_us;
        block->last_us = scene.last_us;
        block->frames = scene.frames;
        block->scene = std::move(scene);
    }
    block->world = world_;
    block->generation = item_generation_;
    if (block->is_scene()) choose_detail(*block);
    const auto now = block->last_us;
    {
        std::lock_guard lock(mutex_);
        if (!blocks_.empty() && blocks_.back()->generation != block->generation) {
            blocks_.clear();
            bytes_ = 0;
        }
        if (block->generation != generation_.load()) return;
        bytes_ += block->bytes();
        blocks_.push_back(std::move(block));
    }
    trim(now);
}

void SceneHistory::trim(std::uint64_t now) {
    std::vector<std::shared_ptr<const HistoryBlock>> gone; // freed outside the lock
    std::lock_guard lock(mutex_);
    const auto window = window_us_.load();
    const auto limit = limit_.load();
    while (blocks_.size() > 1 && (bytes_ > limit || now - blocks_.front()->last_us > window)) {
        bytes_ -= blocks_.front()->bytes();
        gone.push_back(std::move(blocks_.front()));
        blocks_.pop_front();
    }
    held_us_ = blocks_.empty() ? 0 : blocks_.back()->last_us - blocks_.front()->first_us;
}

void SceneHistory::choose_detail(const HistoryBlock& block) {
    const auto span = std::max<std::uint64_t>(block.last_us - block.first_us, 1);
    const double busy = double(work_us_) / double(span);
    work_us_ = 0;
    ++held_level_;
    if (block.last_us - block.first_us < block_us / 2) return; // Too short to judge.
    const double projected = double(block.bytes()) / double(span) * double(window_us_.load());
    const double limit = double(limit_.load());
    const auto level = detail_.load();
    if (level + 1 < detail_levels && (projected > limit || (busy > 0.5 && level < unsigned(Detail::near_only)))) {
        detail_.store(level + 1);
        held_level_ = 0;
    } else if (level && held_level_ >= hold_blocks && busy < 0.25 &&
               projected * step_ratio[level - 1] < limit * 0.8) {
        detail_.store(level - 1);
        held_level_ = 0;
    }
}

bool SceneHistory::flush(unsigned timeout_ms) {
    std::unique_lock lock(mutex_);
    if (head_.load() == 0) return true;
    const auto wanted = ++flush_wanted_;
    wake_.notify_all();
    return flushed_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                             [&] { return flush_done_ >= wanted || stop_.load(); }) && !stop_.load();
}
HistoryWindow SceneHistory::window(std::uint64_t begin_us, std::uint64_t end_us) {
    HistoryWindow out;
    std::lock_guard lock(mutex_);
    const auto generation = generation_.load();
    for (const auto& b : blocks_)
        if (b->generation == generation && b->last_us >= begin_us && b->first_us <= end_us) out.push_back(b);
    if (out.empty()) return out;
    // Keep one world. The newest counts unless the load has only just finished.
    auto world = out.back()->world;
    auto first = std::find_if(out.begin(), out.end(), [&](const auto& b) { return b->world == world; });
    if (first != out.begin() && out.back()->last_us - (*first)->first_us < short_world_us)
        world = (*std::prev(first))->world;
    out.erase(std::remove_if(out.begin(), out.end(), [&](const auto& b) { return b->world != world; }), out.end());
    return out;
}
HistoryWindow SceneHistory::since(std::uint64_t after_us) {
    HistoryWindow out;
    std::lock_guard lock(mutex_);
    const auto generation = generation_.load();
    for (const auto& b : blocks_)
        if (b->generation == generation && b->first_us > after_us) out.push_back(b);
    return out;
}
} // namespace replay::tracks
