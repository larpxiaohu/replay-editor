// SPDX-License-Identifier: GPL-3.0-only
// Saving: puts scene blocks, pictures and sound of one stretch of time into a clip
// file, and keeps manual takes on disk while they run.
#pragma once
#include "picture/track.hpp"
#include "replay/audio.hpp"
#include "replay/scene_history.hpp"
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <atomic>
#include <vector>
#include <windows.h>

namespace replay::take {
namespace fs = std::filesystem;

// Runs a save thread below everything the game does, disk access included. Hold
// Normal while touching locks the game's threads may want next.
struct Background {
    Background() { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); }
    ~Background() { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
};
struct Normal {
    Normal() { if (!depth++) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
    ~Normal() { if (!--depth) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); }
    Normal(const Normal&) = delete;
    Normal& operator=(const Normal&) = delete;
private:
    static inline thread_local unsigned depth = 0; // one inside another ends with the outer one
};

struct SoundPiece { std::uint64_t start{}; const std::int16_t* stereo{}; std::uint64_t frames{}; }; // absolute 48 kHz frames
// Everything borrowed; the owner keeps it alive until save_part returns.
struct Part {
    std::uint64_t origin_us{}, end_us{};
    std::vector<const tracks::HistoryBlock*> blocks;
    picture::PictureWriter pictures; // times relative to origin
    std::vector<SoundPiece> sound;
    std::size_t max_bytes = format::clip_limit - (1u << 20);
    std::uint64_t duration_ms{}; // out: what the file says
};
std::uint64_t sound_frame(std::uint64_t us); // the audio ring's rounding
// Writes a new clip. Pictures are thinned out when the whole would exceed max_bytes.
bool save_part(const fs::path& destination, Part& part, std::string& error);
// A free gallery name; the directory is created.
fs::path new_clip_path(const fs::path& directory);
void write_thumbnail(const fs::path& clip, const picture::Clip& pictures);

struct Sources {
    tracks::SceneHistory* scene{};
    picture::Track* pictures{};
    audio::Capture* sound{};
    LocalRecordingEpoch epoch{};
    std::function<std::uint64_t()> now_us; // the presentation clock
};
struct Limits {
    std::uint64_t segment_us = 4000000;         // how much a crash can cost
    std::uint64_t part_us = 120000000;          // longest clip made of a take
    std::size_t part_bytes = 256u << 20;
    std::size_t file_bytes = 256u << 20;        // journal files are dropped one by one
    std::uint64_t spare_bytes = 1ull << 30;     // left free on the drive
    fs::path projects;                          // a take of several clips becomes a project here
    std::function<void()> before_write;         // tests: a slow drive
};
using Report = std::function<void(const std::string& status, const fs::path& clip)>;

// One manual take. While it runs, a background thread appends what the rings hold to
// journal files beside the clips; if the drive cannot follow, the rings thin and
// expire by their own rules and the take continues. Clips are made after the stop.
class Take {
public:
    Take(fs::path directory, Sources sources, Limits limits, Report report);
    ~Take(); // finishes or abandons as asked, then joins
    // Present thread, none of them waits.
    void start(std::uint64_t origin_us) noexcept;
    void stop(std::uint64_t end_us) noexcept;
    void abandon() noexcept;
    bool finished() const noexcept { return finished_.load(); }
    // The drive is full or gone: nothing more is written, what is there can still be kept.
    bool troubled() const noexcept { return trouble_.load(); }
    // Everything it needs from the rings is written down.
    bool collected() const noexcept { return collected_.load() || finished_.load(); }
    bool stopping() const noexcept { return end_.load() != UINT64_MAX; }
private:
    void run() noexcept;
    void work();
    const fs::path directory_;
    const Sources sources_;
    const Limits limits_;
    const Report report_;
    std::atomic<std::uint64_t> origin_{UINT64_MAX}, end_{UINT64_MAX};
    std::atomic<bool> abandon_{false}, finished_{false}, trouble_{false}, collected_{false};
    HANDLE wake_{};
    std::thread thread_;
};

// Turns journals left behind by a game that ended without stopping its take into
// clips, and removes leftovers of interrupted saves. Journals of a running game are
// left alone. Returns the number of clips made.
unsigned recover(const fs::path& directory, const Limits& limits, const Report& report,
                 const std::atomic<bool>* cancel = nullptr);
} // namespace replay::take
