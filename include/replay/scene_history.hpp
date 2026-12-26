// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/recorder.hpp"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace replay::tracks {

// How much of a sample is kept. Only recording detail is ever given up, in this order.
enum class Detail : unsigned {
    full = 0,    // every sample, every skeleton the host delivers
    half_rate,   // 15 samples a second, playback interpolates
    near_only,   // 15 a second, skeletons of the player and the eight nearest actors
    minimum,     // 10 a second, skeletons of the player and the three nearest, near props only
};
inline constexpr unsigned detail_levels = 4;
void reduce_detail(Frame& frame, Detail detail);

// A finished stretch of about two seconds, immutable once published.
struct HistoryBlock {
    std::uint64_t first_us{}, last_us{};
    std::uint32_t world{};       // changes when the game loaded another world
    std::uint32_t generation{};  // changes when the recorded session ended
    std::uint32_t frames{};
    SceneBlock scene;            // empty for sources that deliver no 3D scene
    format::Bytes snap;          // SNAP v1 entries with absolute times
    bool is_scene() const noexcept { return scene.frames != 0; }
    std::size_t bytes() const noexcept { return scene.bytes() + snap.capacity() + sizeof(HistoryBlock); }
};
using HistoryWindow = std::vector<std::shared_ptr<const HistoryBlock>>;

// Rolling record of the scene. offer() and the control calls belong to one thread
// (Present) and never wait, allocate large buffers or take a lock: when the worker
// falls behind, samples are dropped and counted. Compression runs on a worker below
// normal priority. window() and flush() are for save threads.
class SceneHistory final : public SampleHistory {
public:
    static constexpr std::size_t queue_slots = 48;
    // With every core busy a thread below normal hardly runs. This far behind it is lifted.
    static constexpr std::size_t hurry_slots = queue_slots / 3;
    static constexpr std::uint64_t block_us = 2000000;
    // A save right after a load still means the moment before it.
    static constexpr std::uint64_t short_world_us = 5000000;

    struct Stats {
        std::uint64_t accepted{}, dropped{}, thinned{};
        std::uint64_t held_us{};
        std::size_t bytes{}, limit{};
        unsigned detail{};
    };

    SceneHistory();
    ~SceneHistory() override;

    // Present thread.
    bool offer(std::uint64_t time_us, std::shared_ptr<const SceneSample> sample) noexcept override;
    void cut() noexcept override { pending_ |= flag_cut; }
    void next_world() noexcept override;
    void clear() noexcept override;

    // Any thread, takes effect at once.
    void set_limits(std::uint64_t window_us, std::size_t bytes) noexcept;
    // Called about every two seconds on the worker while samples arrive.
    void on_beat(std::function<void()> fn);
    void release(); // Only from the beat: gives everything back.
    Stats stats() const noexcept;
    std::size_t backlog() const noexcept { return std::size_t(head_.load() - tail_.load()); }

    // Save threads. Waits until everything offered up to now is in finished blocks.
    bool flush(unsigned timeout_ms);
    // Blocks that touch [begin, end], oldest first, all of one session and one world:
    // the current one, or the one before it when the current one has only just begun.
    HistoryWindow window(std::uint64_t begin_us, std::uint64_t end_us);
    // Every block after `after_us`, of one session, whatever the world.
    HistoryWindow since(std::uint64_t after_us);

private:
    enum : std::uint32_t { flag_cut = 1, flag_world = 2 };
    struct Item {
        std::uint64_t time{};
        std::uint32_t flags{}, generation{};
        std::shared_ptr<const SceneSample> sample;
    };
    void run() noexcept;
    void consume(Item& item);
    void seal();
    void trim(std::uint64_t now);
    void choose_detail(const HistoryBlock& block);

    // Single producer, single consumer.
    std::array<Item, queue_slots> queue_;
    std::atomic<std::uint64_t> head_{0}, tail_{0};
    std::uint32_t pending_ = 0;
    std::atomic<std::uint32_t> generation_{1};

    std::atomic<std::uint64_t> window_us_{60000000};
    std::atomic<std::size_t> limit_{96u << 20};
    std::atomic<std::uint64_t> accepted_{0}, dropped_{0}, thinned_{0}, held_us_{0};
    std::atomic<std::size_t> bytes_{0};
    std::atomic<unsigned> detail_{0};

    // Worker state.
    SceneBlockBuilder builder_;
    std::shared_ptr<HistoryBlock> snap_;
    std::uint32_t item_generation_ = 0, world_ = 0;
    std::uint64_t last_time_ = 0, last_beat_ = 0;
    std::uint64_t work_us_ = 0;
    unsigned held_level_ = 0;

    std::mutex mutex_; // Blocks and handshakes; never taken by the producer.
    std::deque<std::shared_ptr<const HistoryBlock>> blocks_;
    std::function<void()> beat_;
    std::uint64_t flush_wanted_ = 0, flush_done_ = 0;
    std::condition_variable wake_, flushed_;
    std::atomic<bool> stop_{false}, idle_{false};
    std::atomic<bool> hurry_{false}; // the worker runs at normal priority until the queue is empty
    bool started_ = false; // producer only
    std::thread worker_;
};
} // namespace replay::tracks
