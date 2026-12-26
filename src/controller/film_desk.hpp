// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// What the project page needs of files: camera keys, titles and recorded sound of each clip,
// and the music with its beats. Every file is read once, on a thread of its own that gives way
// to the game, and again only when it has changed.
#include "film.hpp"
#include "replay/audio_mixer.hpp"
#include "replay/beats.hpp"
#include "replay/fault_guard.hpp"
#include "replay/marker_format.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace replay::film {
namespace fs = std::filesystem;
struct ClipFacts {
    fs::file_time_type modified{};
    double seconds{};
    std::optional<format::MarkerPath> markers;
    std::vector<format::Cue> cues;
    std::shared_ptr<const audio::Clip> game;
    std::string error;
};
struct Song {
    fs::file_time_type modified{};
    std::shared_ptr<const audio::Clip> sound;
    std::shared_ptr<const std::vector<std::uint8_t>> peaks;
    std::shared_ptr<const audio::BeatGrid> beats; // null while they are being looked for
    std::string error;
    double seconds{};
};

inline ClipFacts read_clip_facts(const fs::path& file) {
    ClipFacts facts;
    std::error_code ec;
    facts.modified = fs::last_write_time(file, ec);
    try {
        format::Clip clip;
        if (!format::load(file, clip, facts.error)) {
            if (facts.error.empty()) facts.error = "unreadable";
            return facts;
        }
        facts.error.clear();
        facts.seconds = clip.duration_ms * .001;
        format::ProjectClip base;
        std::string ignored;
        for (const auto& t : clip.tracks) {
            if (t.tag == format::marker_tag) base.edits.push_back(t);
            if (t.tag == format::fourcc('W','A','V','E') && t.version == 1 && !facts.game) {
                std::istringstream wave(std::string(t.payload.begin(), t.payload.end()), std::ios::binary);
                auto pcm = std::make_shared<audio::Clip>();
                if (audio::Clip::read_wave(wave, *pcm) && !pcm->stereo.empty()) facts.game = std::move(pcm);
            }
        }
        format::read_marker_path(base, facts.markers, ignored);
        format::read_cues(clip.tracks, facts.cues);
    } catch (const std::exception& e) { facts.error = e.what(); }
    return facts;
}

// The recorded sound along the film, slow motion and all.
inline void lay_sound(const audio::Clip& clip, const Cut& cut, audio::Clip& film) {
    const double rate = audio::rate;
    const auto first = uint64_t(std::llround(cut.start * rate)), end = uint64_t(std::llround((cut.start + cut.length) * rate));
    if (film.stereo.size() < end * 2) film.stereo.resize(size_t(end) * 2, 0);
    double position = cut.timing.start * rate;
    for (uint64_t at = first; at < end;) {
        const auto count = size_t(std::min<uint64_t>(end - at, 480));
        double step = 1;
        if (!cut.timing.plain()) {
            position = cut.timing.source((at - first) / rate) * rate;
            step = std::clamp((cut.timing.source((at - first + count) / rate) * rate - position) / double(count), .05, 2.);
        }
        position = clip.render(position, step, film.stereo.data() + at * 2, count);
        at += count;
    }
}

class Desk {
public:
    explicit Desk(fs::path clips): clips_(std::move(clips)) {}
    ~Desk() {
        { std::lock_guard lock(mutex_); stop_ = true; }
        signal_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    // Ask for everything this project names. Cheap when nothing is new.
    void want(const format::Project& p) {
        std::vector<fs::path> files, songs, plain;
        std::set<fs::path> seen;
        for (const auto& c : p.clips) {
            const auto file = clips_ / fs::u8path(c.file);
            if (seen.insert(file).second && stale(facts_, file)) files.push_back(file);
        }
        const auto song = [&](const std::string& name, bool beats) {
            const auto file = fs::u8path(name);
            if (seen.insert(file).second && stale(songs_, file)) (beats ? songs : plain).push_back(file);
        };
        for (const auto& t : p.audio.music) song(t.file, true);
        for (const auto& t : p.audio.ambience) song(t.file, false);
        for (const auto& t : p.audio.effects) song(t.file, false);
        if (files.empty() && songs.empty() && plain.empty()) return;
        {
            std::lock_guard lock(mutex_);
            for (auto& f : files) if (asked_.insert(f).second) queue_.push_back({f, Kind::clip});
            for (auto& f : plain) if (asked_.insert(f).second) queue_.push_back({f, Kind::sound});
            for (auto& f : songs) if (asked_.insert(f).second) queue_.push_back({f, Kind::music});
        }
        if (!thread_.joinable()) thread_ = std::thread([this] { if (!safety::attempt([this] { work(); })) { std::lock_guard lock(mutex_); broken_ = true; signal_.notify_all(); } });
        signal_.notify_all();
    }
    void forget(const fs::path& file) {
        facts_.erase(file);
        std::lock_guard lock(mutex_);
        asked_.erase(file);
    }
    // True when something new has come in.
    bool poll() {
        std::vector<std::pair<fs::path, ClipFacts>> facts;
        std::vector<std::pair<fs::path, Song>> songs;
        {
            std::lock_guard lock(mutex_);
            facts.swap(newFacts_);
            songs.swap(newSongs_);
        }
        for (auto& [file, f] : facts) { facts_[file] = std::move(f); newSound_ = true; }
        for (auto& [file, s] : songs) {
            auto& known = songs_[file];
            newSound_ = newSound_ || known.sound != s.sound; // the beat comes later and alone
            known = std::move(s);
        }
        return !facts.empty() || !songs.empty();
    }
    // Something one hears has come in since the last question.
    bool new_sound() { return std::exchange(newSound_, false); }
    // Everything but the beats is there.
    bool ready(const format::Project& p) const {
        for (const auto& c : p.clips) if (!facts_.count(clips_ / fs::u8path(c.file))) return false;
        const auto has = [&](const std::string& f) { return songs_.count(fs::u8path(f)) != 0; };
        return std::all_of(p.audio.music.begin(), p.audio.music.end(), [&](const auto& t) { return has(t.file); }) &&
            std::all_of(p.audio.ambience.begin(), p.audio.ambience.end(), [&](const auto& t) { return has(t.file); }) &&
            std::all_of(p.audio.effects.begin(), p.audio.effects.end(), [&](const auto& t) { return has(t.file); });
    }
    void wait(const format::Project& p) {
        want(p);
        poll();
        while (!ready(p)) {
            {
                std::unique_lock lock(mutex_);
                signal_.wait(lock, [&] { return broken_ || stop_ || !newFacts_.empty() || !newSongs_.empty(); });
                if (broken_ || stop_) return;
            }
            poll();
        }
    }
    const ClipFacts* facts(const std::string& leaf) const {
        const auto it = facts_.find(clips_ / fs::u8path(leaf));
        return it == facts_.end() ? nullptr : &it->second;
    }
    const Song* song(const std::string& file) const {
        const auto it = songs_.find(fs::u8path(file));
        return it == songs_.end() ? nullptr : &it->second;
    }
    // Camera keys and titles as they count: those of the project, else those of the clip.
    std::vector<replay_editor::ui::Marker> markers(const format::ProjectClip& c) const {
        std::optional<format::MarkerPath> path;
        std::string ignored;
        format::read_marker_path(c, path, ignored);
        if (!path) if (const auto* f = facts(c.file)) path = f->markers;
        return path ? std::move(path->markers) : std::vector<replay_editor::ui::Marker>{};
    }
    std::vector<format::Cue> cues(const format::ProjectClip& c) const {
        std::vector<format::Cue> out;
        if (!format::read_cues(c.edits, out)) if (const auto* f = facts(c.file)) out = f->cues;
        return out;
    }
    std::vector<Cut> cuts(const format::Project& p) const {
        std::vector<std::vector<replay_editor::ui::Marker>> all;
        for (const auto& c : p.clips) all.push_back(markers(c));
        return layout(p, all);
    }
    std::shared_ptr<const audio::Mixer> mixer(const format::Project& p, std::string& warning) {
        wait(p);
        const auto film = cuts(p);
        auto game = std::make_shared<audio::Clip>();
        for (size_t i = 0; i < film.size(); ++i) {
            const auto* f = facts(p.clips[i].file);
            if (f && f->game) lay_sound(*f->game, film[i], *game);
        }
        audio::Mixer::SourceMap sources;
        const auto add = [&](const std::string& file) {
            const auto* s = song(file);
            if (s && s->sound) sources.emplace(file, s->sound);
            else if (warning.empty()) warning = s ? s->error : "A sound file could not be read.";
        };
        for (const auto& t : p.audio.music) add(t.file);
        for (const auto& t : p.audio.ambience) add(t.file);
        for (const auto& t : p.audio.effects) add(t.file);
        if (game->stereo.empty()) game.reset();
        return audio::Mixer::create_from_clips(game, p.audio, sources, uint64_t(std::llround(length(film) * audio::rate)));
    }
private:
    enum class Kind { clip, sound, music };
    struct Task { fs::path file; Kind kind; };
    template<class Map> bool stale(const Map& map, const fs::path& file) {
        const auto it = map.find(file);
        if (it == map.end()) return true;
        std::error_code ec;
        const auto now = fs::last_write_time(file, ec);
        if (ec || now == it->second.modified) return false;
        std::lock_guard lock(mutex_);
        asked_.erase(file);
        return true;
    }
    void work() {
        // Whoever plays or edits must not notice that music is being listened to.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            Task task;
            {
                std::unique_lock lock(mutex_);
                signal_.wait(lock, [&] { return stop_ || !queue_.empty(); });
                if (stop_) return;
                // Clips first, then sounds; both were queued in that order.
                task = std::move(queue_.front());
                queue_.erase(queue_.begin());
            }
            if (task.kind == Kind::clip) {
                auto facts = read_clip_facts(task.file);
                std::lock_guard lock(mutex_);
                newFacts_.emplace_back(task.file, std::move(facts));
                signal_.notify_all();
                continue;
            }
            Song song;
            std::error_code ec;
            song.modified = fs::last_write_time(task.file, ec);
            auto sound = std::make_shared<audio::Clip>();
            if (audio::decode_file(task.file, *sound, song.error)) {
                song.seconds = double(sound->stereo.size() / 2) / audio::rate;
                song.sound = sound;
                if (task.kind == Kind::music)
                    song.peaks = std::make_shared<const std::vector<std::uint8_t>>(audio::waveform(*sound).peaks);
            } else if (song.error.empty()) song.error = "The sound file could not be read.";
            if (task.kind != Kind::music || !song.sound) song.beats = std::make_shared<const audio::BeatGrid>();
            publish(task.file, song);
            if (!song.beats) {
                song.beats = std::make_shared<const audio::BeatGrid>(audio::find_beats(*sound, &stop_));
                publish(task.file, song);
            }
        }
    }
    void publish(const fs::path& file, const Song& song) {
        std::lock_guard lock(mutex_);
        newSongs_.emplace_back(file, song);
        signal_.notify_all();
    }
    fs::path clips_;
    std::map<fs::path, ClipFacts> facts_;
    std::map<fs::path, Song> songs_;
    std::mutex mutex_;
    std::condition_variable signal_;
    std::vector<Task> queue_;
    std::set<fs::path> asked_;
    std::vector<std::pair<fs::path, ClipFacts>> newFacts_;
    std::vector<std::pair<fs::path, Song>> newSongs_;
    std::atomic<bool> stop_{false};
    bool broken_{}, newSound_{};
    std::thread thread_;
};
}
