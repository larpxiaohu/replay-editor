// SPDX-License-Identifier: GPL-3.0-only
#include "editing.hpp"
#include "replay/fault_guard.hpp"
#include "picture/track.hpp"
#include "recorded_targets.hpp"
#include "film_desk.hpp"
#include "sound_browser.hpp"
#include "replay/audio.hpp"
#include "replay/audio_mixer.hpp"
#include "replay/gallery.hpp"
#include "replay/movies.hpp"
#include "replay/export.hpp"
#include "replay/projects.hpp"
#include "replay/marker_format.hpp"
#include "replay/stills.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <future>
#include <map>
#include <sstream>
#include <thread>

namespace replay::controller {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using A = ui::Action;
namespace {
constexpr auto trim_tag = format::fourcc('T','R','I','M');
constexpr auto wave_tag = format::fourcc('W','A','V','E');
void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}
uint32_t read32(const uint8_t* b) {
    return uint32_t(b[0]) | uint32_t(b[1])<<8 | uint32_t(b[2])<<16 | uint32_t(b[3])<<24;
}
// Read only the fixed size v1/v2 header for gallery previews. Opening validates the entire file.
uint32_t duration(const fs::path& path) {
    std::ifstream input(path,std::ios::binary);
    uint8_t bytes[14];
    if (!input.read(reinterpret_cast<char*>(bytes),sizeof(bytes)) ||
        read32(bytes)!=format::fourcc('V','C','L','P') || (bytes[4]!=1 && bytes[4]!=2) || bytes[5] || read32(bytes+10)) return 0;
    return read32(bytes+6);
}
std::pair<uint64_t,uint64_t> clip_range(const format::Clip& clip) {
    for (const auto& t:clip.tracks) if (t.tag==trim_tag) {
        require(t.version==1 && t.payload.size()==8,"Unsupported clip trim track.");
        auto first=read32(t.payload.data()),last=read32(t.payload.data()+4);
        require(first<last && last<=clip.duration_ms,"Invalid clip trim.");
        return {first,last};
    }
    return {0,clip.duration_ms};
}
class Library {
    fs::path root;
    std::map<fs::path,ui::Id> paths;
    struct Preview {
        fs::file_time_type modified;
        std::shared_ptr<ui::GalleryPreview> image;
    };
    struct CoverageEntry {
        fs::file_time_type modified;
        bool hasPicture{};
        float percent{-1.f};
        bool hasSceneTrack{};
    };
    std::map<ui::Id,Preview> previews;
    std::map<ui::Id,CoverageEntry> coverages;
    struct MovieCacheEntry {
        fs::file_time_type modified{};
        std::uintmax_t bytes{};
        movies::Entry entry;
        std::shared_ptr<ui::GalleryPreview> mini;
        std::shared_ptr<ui::MovieFrame> thumb;
    };
    std::map<fs::path, MovieCacheEntry> movieCache;
    movies::Player moviePlayer;
    std::uint64_t movieFrameSerial{};
    std::vector<EditingService::StillEvent> stillEvents;
    ui::Id serial{};
    format::Project project;
    std::vector<ui::Id> segmentIds;
    format::Clip source;
    fs::file_time_type sourceTime{};
    bool showPictures{}, picturesRead{};
    std::optional<picture::Clip> pictures;
    uint64_t shownPicture{UINT64_MAX};
    struct Loaded {
        fs::path file;
        fs::file_time_type modified{};
        format::Clip clip;
        RecordedTargets targets;
        std::shared_ptr<const tracks::SceneTrack> scene;
        std::string error;
    };
    // The clip that follows in the film, read while this one plays.
    std::future<std::shared_ptr<Loaded>> aheadJob;
    std::shared_ptr<Loaded> ahead;
    fs::path aheadFile;
    film::Desk desk;
    std::vector<film::Cut> cuts;
    film::Notes notes;
    struct FilmState { format::Project project; std::vector<ui::Id> ids; };
    std::vector<FilmState> filmUndo, filmRedo;
    audio::Preview movieVoice;
    std::shared_ptr<const audio::Clip> movieSound;
    std::future<std::shared_ptr<const audio::Clip>> movieSoundJob;
    fs::path movieSoundFile, movieJobFile;
    RecordedTargets targets;
    std::shared_ptr<const tracks::SceneTrack> sceneTrack;
    std::string error;
    audio::Preview audioPreview;
    std::shared_ptr<const audio::Mixer> previewMixer;
    uint64_t previewRevision{}, builtRevision{};
    bool previewPlaying{};
    double previewSpeed{1.0};
    struct EditState {
        std::vector<ui::Marker> markers;
        std::vector<format::Cue> cues;
        double trimStartSeconds{}, trimEndSeconds{};
        ui::SplineSettings splineDefaults;
        format::ClipWorld world;
    };
    std::vector<EditState> undoStack, redoStack;
    bool clipDirty{}, projectDirty{}; // changed since the file was read or written
    A lastTrim{A::saveEdits};
    size_t lastTrimDepth{};
    std::chrono::steady_clock::time_point lastTrimTime{};
    // Whatever the player leaves behind is kept. A save that fails says so
    // and does not stop them from going on.
    void autosave() {
        if (!clipDirty && !projectDirty) return;
        try {
            if (projectDirty && s.activeProject)
                require(format::save(file(s.activeProject,gallery::Kind::project),project,error),error);
            projectDirty = false;
            if (clipDirty && s.activeClip && !s.activeSegment) saveClip();
            clipDirty = false;
        } catch (const std::exception& e) { s.status = std::string("Your last changes could not be saved: ") + e.what(); }
    }

    EditState capture_edit_state() const {
        return {s.markers, s.cues, s.trimStartSeconds, s.trimEndSeconds, s.splineDefaults, s.clipWorld};
    }
    void push_undo() {
        undoStack.push_back(capture_edit_state());
        if (undoStack.size() > 64) undoStack.erase(undoStack.begin());
        redoStack.clear();
        s.canUndo = !undoStack.empty();
        s.canRedo = false;
        (s.activeSegment ? projectDirty : clipDirty) = true;
    }
    void clear_history() {
        undoStack.clear();
        redoStack.clear();
        s.canUndo = s.canRedo = false;
    }
    void restore_edit_state(EditState&& st) {
        (s.activeSegment ? projectDirty : clipDirty) = true;
        s.markers = std::move(st.markers);
        s.cues = std::move(st.cues);
        s.trimStartSeconds = st.trimStartSeconds;
        s.trimEndSeconds = st.trimEndSeconds;
        s.splineDefaults = st.splineDefaults;
        if (s.clipWorld != st.world) {
            s.clipWorld = st.world;
            if (s.activeClip) format::store_world(s.activeSegment
                ? project.clips[index(s.activeSegment)].edits : source.tracks, s.clipWorld);
        }
        if (s.activeSegment) {
            const size_t segIdx = index(s.activeSegment);
            require(format::write_marker_path(project.clips[segIdx], {s.splineDefaults, s.markers}, error), error);
            format::store_cues(project.clips[segIdx].edits, s.cues);
            require(projects::trim(project, segIdx, std::llround(s.trimStartSeconds * 1000),
                                   std::llround(s.trimEndSeconds * 1000), error), error);
            updateSegments();
        } else if (s.activeClip) {
            format::store_cues(source.tracks, s.cues);
        }
        s.canUndo = !undoStack.empty();
        s.canRedo = !redoStack.empty();
    }

    static bool extract_wave(const format::Clip& clip, audio::Clip& out) {
        for (const auto& t : clip.tracks) {
            if (t.tag != wave_tag || t.version != 1) continue;
            std::istringstream wave(std::string(t.payload.begin(), t.payload.end()), std::ios::binary);
            if (audio::Clip::read_wave(wave, out)) return true;
        }
        return false;
    }
    // The sound alone. A clip is up to hundreds of megabytes of pictures and
    // people; reading all of it at every cut made the preview stand still.
    static bool extract_wave_file(const fs::path& path, audio::Clip& out) {
        std::error_code ec;
        const uint64_t size = fs::file_size(path, ec);
        std::ifstream f(path, std::ios::binary);
        uint8_t head[16]{};
        if (ec || !f || !f.read(reinterpret_cast<char*>(head), sizeof(head))) return false;
        const unsigned version = head[4] | unsigned(head[5]) << 8, tracks = head[14] | unsigned(head[15]) << 8;
        if (read32(head) != format::fourcc('V','C','L','P') || (version != 1 && version != 2) || tracks > 128) return false;
        uint64_t at = sizeof(head);
        for (unsigned i = 0; i < tracks; ++i) {
            uint8_t track[14]{};
            if (!f.read(reinterpret_cast<char*>(track), sizeof(track))) return false;
            at += sizeof(track);
            const unsigned trackVersion = track[4] | unsigned(track[5]) << 8;
            const uint64_t length = read32(track + 6) | uint64_t(read32(track + 10)) << 32;
            if (length > size - std::min(size, at)) return false;
            // read_wave checks the head and the length of the sound itself.
            if (read32(track) == wave_tag && trackVersion == 1) return audio::Clip::read_wave(f, out);
            at += length;
            if (!f.seekg(static_cast<std::streamoff>(at))) return false;
        }
        return false;
    }
    double timeline_seconds() const {
        if (s.activeSegment) {
            const size_t idx = index(s.activeSegment);
            if (idx < cuts.size()) return cuts[idx].start + cuts[idx].timing.film(s.playheadSeconds);
        }
        return std::max(0.0, s.playheadSeconds);
    }
    double effective_speed() const {
        // In a project slow motion is part of the film's sound, and the music keeps its pace.
        const double slowed = s.activeProject ? 1. : replay_editor::markers::replay_rate(s.markers, s.playheadSeconds);
        return std::clamp(s.playbackPercent * 0.01 * slowed, 0.05, 2.0);
    }
    void rebuild_preview_mixer() {
        if (builtRevision == previewRevision && previewMixer) return;
        previewMixer.reset();
        builtRevision = previewRevision;
        std::string warning;
        if (s.activeProject && !project.clips.empty()) {
            try {
                previewMixer = desk.mixer(project, warning);
                refresh_film();
            } catch (const std::exception& e) {
                warning = e.what();
            }
        } else if (s.activeClip) {
            auto game = std::make_shared<audio::Clip>();
            if (!extract_wave(source, *game) || game->stereo.empty()) game.reset();
            const uint64_t total_frames = uint64_t(source.duration_ms) * (audio::rate / 1000);
            try {
                previewMixer = audio::Mixer::create(game, format::AudioMix{}, total_frames, {}, true, &warning);
            } catch (const std::exception& e) {
                warning = e.what();
            }
        }
        if (!warning.empty() && s.status.empty()) s.status = warning;
    }
    std::chrono::steady_clock::time_point voiceSince{};
    double voiceFrom{};
    void sync_preview(bool force_restart) {
        if (!s.playing || !s.activeClip || s.film.waiting) {
            stop_preview();
            return;
        }
        const bool dirty = builtRevision != previewRevision || !previewMixer;
        rebuild_preview_mixer();
        if (!previewMixer || !previewMixer->has_audio()) {
            stop_preview();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const double speed = effective_speed();
        const double change = std::abs(speed - previewSpeed);
        // Reading a long clip may have held the picture up. The sound waits for nobody.
        if (previewPlaying && s.activeProject && change < 1e-4 &&
            std::abs(voiceFrom + std::chrono::duration<double>(now - voiceSince).count() * speed - timeline_seconds()) > .12)
            force_restart = true;
        // A replay speed that slides from key to key bends the running sound. Reopening the
        // sound device on every frame of the slide would cost time and crackle.
        if (!force_restart && !dirty && previewPlaying && change > 1e-4 && change < .1 && audioPreview.set_speed(speed)) {
            voiceFrom = timeline_seconds();
            voiceSince = now;
            previewSpeed = speed;
            return;
        }
        if (force_restart || dirty || !previewPlaying || change > 1e-4) {
            previewSpeed = speed;
            voiceFrom = timeline_seconds();
            previewPlaying = audioPreview.play(previewMixer, voiceFrom, speed);
            voiceSince = std::chrono::steady_clock::now();
        }
    }

    // ---- the film
    std::vector<std::vector<format::Cue>> all_cues() const {
        std::vector<std::vector<format::Cue>> out;
        for (const auto& c : project.clips) out.push_back(desk.cues(c));
        return out;
    }
    void refresh_film() {
        auto& f = s.film;
        if (!s.activeProject) {
            const auto played = f.played;
            f = {};
            f.played = played;
            cuts.clear();
            s.nextSceneTrack.reset();
            return;
        }
        desk.want(project);
        desk.poll();
        cuts = desk.cuts(project);
        const auto cues = all_cues();
        for (size_t i = 0; i < s.segments.size() && i < cuts.size(); ++i) {
            auto& g = s.segments[i];
            g.rawSeconds = film::raw_seconds(project.clips[i]);
            g.filmStart = cuts[i].start;
            g.filmLength = cuts[i].length;
            const auto join = i + 1 < cuts.size() ? film::join_at(project, cues, i + 1) : film::JoinView{};
            g.joinNext = int(join.kind);
            g.joinSeconds = join.seconds;
        }
        f.length = film::length(cuts);
        const auto start = film::join_at(project, cues, 0), end = project.clips.empty() ? film::JoinView{} : film::join_at(project, cues, project.clips.size());
        f.startJoin = int(start.kind); f.startSeconds = start.seconds;
        f.endJoin = int(end.kind); f.endSeconds = end.seconds;
        f.endFade = project.audio.score_lane.fade_out_ms * .001;
        f.gameGain = project.audio.game_gain.empty() ? 100 : int(project.audio.game_gain.front().gain_percent);
        f.canUndo = !filmUndo.empty();
        f.canRedo = !filmRedo.empty();
        notes = film::read_notes(project);
        f.marks.clear();
        for (auto m : notes.marks) f.marks.push_back(m * .001);
        f.music.clear();
        auto beats = std::make_shared<std::vector<ui::FilmBeat>>();
        std::vector<film::Beat> found;
        for (auto& t : project.audio.music) {
            ui::FilmMusic m;
            const auto* song = desk.song(t.file);
            if (song && song->seconds > 0) {
                // A piece laid in before its length was known ends with its file.
                const auto most = uint32_t(std::max(1., song->seconds * 1000 - t.source_ms));
                if (t.duration_ms > most) t.duration_ms = most;
                t.fade_in_ms = std::min(t.fade_in_ms, t.duration_ms);
                t.fade_out_ms = std::min(t.fade_out_ms, t.duration_ms - t.fade_in_ms);
            }
            m.file = t.file;
            m.start = t.start_ms * .001; m.length = t.duration_ms * .001; m.source = t.source_ms * .001;
            m.fadeIn = t.fade_in_ms * .001; m.fadeOut = t.fade_out_ms * .001;
            m.gain = int(t.gain_percent);
            const auto choice = choice_for(t.file);
            m.tempo = int(choice.tempo);
            m.shift = choice.shift_ms * .001;
            if (song) {
                m.fileSeconds = song->seconds;
                m.error = song->error;
                m.peaks = song->peaks;
                m.listening = !song->beats;
                if (song->beats) {
                    m.bpm = song->beats->bpm * (choice.tempo == 1 ? .5f : choice.tempo == 2 ? 2.f : 1.f);
                    m.strength = song->beats->strength;
                    film::add_beats(found, t, *song->beats, choice);
                }
            } else m.listening = true;
            f.music.push_back(std::move(m));
        }
        film::in_order(found);
        for (const auto& b : found) beats->push_back({float(b.seconds), b.bar});
        f.beats = std::move(beats);
        f.seconds = s.activeSegment ? timeline_seconds() : std::min(f.seconds, f.length);
    }
    film::BeatChoice choice_for(const std::string& song) const {
        for (const auto& b : notes.beats) if (b.file == song) return b;
        return {song};
    }
    std::vector<film::Beat> film_beats() const {
        std::vector<film::Beat> out;
        if (s.film.beats) for (const auto& b : *s.film.beats) out.push_back({b.seconds, b.bar});
        return out;
    }
    void remember_film() {
        filmUndo.push_back({project, segmentIds});
        if (filmUndo.size() > 64) filmUndo.erase(filmUndo.begin());
        filmRedo.clear();
        projectDirty = true;
    }
    // Camera keys and weather/time have an undo of their own: a clip keeps those it has now.
    void restore_film(FilmState state) {
        for (size_t i = 0; i < state.ids.size(); ++i) {
            const auto now = std::find(segmentIds.begin(), segmentIds.end(), state.ids[i]);
            if (now == segmentIds.end()) continue;
            const auto& current = project.clips[size_t(now - segmentIds.begin())].edits;
            auto& edits = state.project.clips[i].edits;
            const auto clipOwned = [](const auto& t) {
                return t.tag == format::marker_tag || t.tag == format::world_edit_tag;
            };
            edits.erase(std::remove_if(edits.begin(), edits.end(), clipOwned), edits.end());
            std::copy_if(current.begin(), current.end(), std::back_inserter(edits), clipOwned);
        }
        state.project.name = project.name;
        project = std::move(state.project);
        segmentIds = std::move(state.ids);
        projectDirty = true;
        after_film_edit();
    }
    // The open clip shows what the project says about it now.
    void after_film_edit() {
        if (s.activeSegment && std::find(segmentIds.begin(), segmentIds.end(), s.activeSegment) == segmentIds.end()) {
            const double at = s.film.seconds;
            closeClip();
            updateSegments();
            if (!project.clips.empty()) go_to(std::min(at, film::length(cuts)));
            return;
        }
        updateSegments();
        if (!s.activeSegment) return;
        const auto i = index(s.activeSegment);
        const auto& c = project.clips[i];
        s.trimStartSeconds = c.in_ms * .001;
        s.trimEndSeconds = c.out_ms * .001;
        s.playheadSeconds = std::clamp(s.playheadSeconds, s.trimStartSeconds, s.trimEndSeconds);
        s.cues.clear();
        if (!format::read_cues(c.edits, s.cues)) format::read_cues(source.tracks, s.cues);
        s.clipWorld = {};
        try {
            if (!format::read_world(c.edits, s.clipWorld)) format::read_world(source.tracks, s.clipWorld);
        } catch (const std::exception&) { s.clipWorld = {}; }
        s.film.seconds = timeline_seconds();
        clear_history();
    }
    void store_cues(const std::vector<std::vector<format::Cue>>& next) {
        for (size_t i = 0; i < project.clips.size(); ++i) {
            std::vector<format::Cue> had;
            const bool own = format::read_cues(project.clips[i].edits, had);
            if (!own) had = desk.cues(project.clips[i]);
            const auto same = [](const format::Cue& a, const format::Cue& b) {
                return a.kind == b.kind && a.begin_ms == b.begin_ms && a.end_ms == b.end_ms && a.text == b.text && a.style == b.style;
            };
            if (had.size() != next[i].size() || !std::equal(had.begin(), had.end(), next[i].begin(), same))
                format::store_cues(project.clips[i].edits, next[i]);
        }
    }
    void set_range(size_t i, uint64_t in, uint64_t out) {
        auto& c = project.clips[i];
        const auto oldIn = c.in_ms, oldOut = c.out_ms;
        if (oldIn == in && oldOut == out) return;
        require(projects::trim(project, i, in, out, error), error);
        auto cues = desk.cues(c);
        if (cues.empty()) return;
        film::move_ends(cues, oldIn, oldOut, in, out);
        format::store_cues(c.edits, cues);
    }
    // Put the playhead at a moment of the film: the right clip, the right place in it.
    void go_to(double seconds) {
        require(!cuts.empty(), "The project has no clips yet.");
        seconds = std::clamp(seconds, 0., film::length(cuts));
        const auto i = film::cut_at(cuts, seconds);
        const bool playing = s.playing;
        if (s.activeSegment != segmentIds[i]) openClip(s.segments[i].clip, segmentIds[i]);
        s.playheadSeconds = std::clamp(cuts[i].timing.source(seconds - cuts[i].start), s.trimStartSeconds, s.trimEndSeconds);
        s.playing = playing;
        s.film.seconds = seconds;
    }
    void end_film() {
        s.film.playing = s.film.waiting = false;
        s.playing = false;
        stop_preview();
    }
    static std::shared_ptr<Loaded> load_clip(const fs::path& file) {
        auto out = std::make_shared<Loaded>();
        out->file = file;
        std::error_code ec;
        out->modified = fs::last_write_time(file, ec);
        if (!format::load(file, out->clip, out->error)) {
            if (out->error.empty()) out->error = "The clip could not be read.";
            return out;
        }
        out->error.clear();
        out->targets.index(out->clip);
        out->scene = out->targets.shared_scene_track();
        if (out->scene) { // the Director's lists look here as soon as the clip is open
            out->scene->prefetch(out->scene->duration_us() / 2);
            out->scene->prefetch(0);
        }
        return out;
    }
    // While the film plays the following clip is made ready, so that a cut is a cut.
    void look_ahead() {
        if (aheadJob.valid() && aheadJob.wait_for(0s) == std::future_status::ready) ahead = aheadJob.get();
        const size_t next = s.film.playing && s.activeSegment ? index(s.activeSegment) + 1 : segmentIds.size();
        if (next >= segmentIds.size()) {
            if (!s.film.playing && !aheadJob.valid()) { ahead.reset(); aheadFile.clear(); }
            s.nextSceneTrack.reset();
            return;
        }
        const auto file = root / "clips" / fs::u8path(project.clips[next].file);
        const bool here = s.segments[next].clip == s.activeClip;
        if (!here && aheadFile != file && !aheadJob.valid()) {
            ahead.reset();
            aheadFile = file;
            aheadJob = std::async(std::launch::async, [file] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                try { return load_clip(file); }
                catch (const std::exception& e) {
                    auto bad = std::make_shared<Loaded>();
                    bad->error = e.what();
                    return bad;
                }
            });
        }
        std::shared_ptr<const tracks::SceneTrack> scene;
        if (project.clips.size() == s.segments.size() && s.segments[next].useSceneReplay)
            scene = here ? sceneTrack : ahead && ahead->file == file ? ahead->scene : nullptr;
        if (scene == s.nextSceneTrack && std::abs(s.nextSceneSeconds - s.segments[next].inSeconds) < 1e-6) return;
        s.nextSceneTrack = scene;
        s.nextSceneSeconds = s.segments[next].inSeconds;
        if (scene) scene->prefetch(scene_us(s.nextSceneSeconds));
        std::optional<format::MarkerPath> path;
        std::string ignored;
        format::read_marker_path(project.clips[next], path, ignored);
        if (!path) if (const auto* f = desk.facts(project.clips[next].file)) path = f->markers;
        s.nextMarkers = path ? std::move(path->markers) : std::vector<ui::Marker>{};
        s.nextSpline = path ? path->defaults : ui::SplineSettings{};
    }
    void film_command(const ui::Command& c) {
        require(s.activeProject != 0, "Select a project.");
        const auto at_ms = [](double seconds) { return uint32_t(std::clamp(std::llround(seconds * 1000), 0ll, 1800000ll)); };
        switch (c.action) {
        case A::playFilm: {
            require(!project.clips.empty(), "The project has no clips yet.");
            autosave();
            closeMovie();
            desk.wait(project);
            refresh_film();
            double from = c.value;
            if (from < 0) from = s.film.seconds >= s.film.length - .05 ? 0 : s.film.seconds;
            go_to(from);
            s.playbackPercent = 100;
            s.film.playing = s.playing = true;
            s.film.waiting = c.choice != 0;
            rebase = true;
            break;
        }
        case A::stopFilm: end_film(); break;
        case A::holdFilm:
            if (s.film.playing && s.film.waiting != (c.value != 0)) { s.film.waiting = c.value != 0; rebase = true; }
            break;
        case A::seekFilm: go_to(c.value); if (s.playing) rebase = true; break;
        case A::setJoin: {
            require(c.choice >= 0 && c.choice < film::join_count, "Unknown transition.");
            const size_t after = c.segment ? index(c.segment) + 1 : c.marker ? project.clips.size() : 0;
            remember_film();
            auto cues = all_cues();
            film::set_join(project, cues, after, film::Join(c.choice), c.value);
            store_cues(cues);
            after_film_edit();
            break;
        }
        case A::setSegmentRange: case A::setFilmLength: {
            const auto i = index(c.segment);
            const auto& clip = project.clips[i];
            uint64_t in = clip.in_ms, out = clip.out_ms;
            if (c.action == A::setSegmentRange) {
                require(c.value >= 0 && c.value2 > c.value, "Invalid trim.");
                in = uint64_t(std::llround(c.value * 1000));
                out = std::min<uint64_t>(uint64_t(std::llround(c.value2 * 1000)), clip.raw_duration_ms);
            } else {
                require(std::isfinite(c.value), "Invalid trim.");
                if (c.choice) in = film::begin_for(clip, cuts[i], c.value);
                else out = film::end_for(clip, cuts[i], c.value);
            }
            remember_film();
            try { set_range(i, in, out); } catch (...) { filmUndo.pop_back(); throw; }
            after_film_edit();
            break;
        }
        case A::placeSegment: {
            const auto from = index(c.segment);
            const auto to = size_t(std::clamp<int>(c.choice, 0, int(segmentIds.size()) - 1));
            if (from == to) break;
            remember_film();
            require(projects::move(project, from, to, error), error);
            const auto begin = segmentIds.begin();
            if (from < to) std::rotate(begin + from, begin + from + 1, begin + to + 1);
            else std::rotate(begin + to, begin + from, begin + from + 1);
            after_film_edit();
            break;
        }
        case A::splitFilm: {
            require(!cuts.empty(), "The project has no clips yet.");
            const auto i = film::cut_at(cuts, c.value);
            const auto at = uint64_t(std::llround(cuts[i].timing.source(c.value - cuts[i].start) * 1000));
            auto cues = desk.cues(project.clips[i]);
            remember_film();
            if (!projects::split(project, i, at, error)) {
                filmUndo.pop_back();
                throw std::runtime_error("Too close to the end of the clip to cut it there.");
            }
            segmentIds.insert(segmentIds.begin() + i + 1, ++serial);
            // What faded the old end belongs to the second part now, and the beginning to the first.
            const auto part = [&](size_t which, bool first) {
                auto own = cues;
                own.erase(std::remove_if(own.begin(), own.end(), [&](const format::Cue& q) {
                    return q.kind != format::CueKind::title && (first ? q.end_ms > at : q.begin_ms < at);
                }), own.end());
                if (own.size() != cues.size()) format::store_cues(project.clips[which].edits, own);
            };
            part(i, true);
            part(i + 1, false);
            after_film_edit();
            break;
        }
        case A::cutsOnBeats: {
            desk.wait(project);
            refresh_film();
            const auto beats = film_beats();
            require(!beats.empty(), "No beat to cut on yet. Add music first, or wait until its beat was found.");
            const auto ends = film::ends_on_beats(project, cuts, beats, c.choice != 0);
            remember_film();
            unsigned moved = 0;
            for (size_t i = 0; i < ends.size(); ++i)
                if (ends[i] && ends[i] != project.clips[i].out_ms) { set_range(i, project.clips[i].in_ms, ends[i]); ++moved; }
            if (!moved) filmUndo.pop_back();
            after_film_edit();
            s.status = std::to_string(moved) + " cuts were moved to the beat.";
            break;
        }
        case A::addMusic: {
            auto next = project.audio;
            format::MusicTrack t;
            t.file = c.text;
            t.start_ms = at_ms(c.value);
            t.duration_ms = 1800000 - std::min(1799000u, t.start_ms);
            const auto* song = desk.song(t.file);
            if (song && song->seconds > 0) t.duration_ms = std::min(t.duration_ms, uint32_t(song->seconds * 1000));
            next.music.push_back(std::move(t));
            if (!next.score_lane.fade_out_ms) next.score_lane.fade_out_ms = 2000;
            format::validate_audio_mix(next);
            remember_film();
            project.audio = std::move(next);
            s.files = {};
            after_film_edit();
            break;
        }
        case A::changeMusic: {
            require(c.choice >= 0 && size_t(c.choice) < project.audio.music.size(), "Music selection expired.");
            auto next = project.audio;
            auto& t = next.music[size_t(c.choice)];
            const auto& m = c.music;
            t.start_ms = at_ms(m.start);
            t.source_ms = at_ms(m.source);
            t.duration_ms = std::max(100u, std::min(at_ms(m.length), 1800000 - std::min(1799000u, t.start_ms)));
            if (const auto* song = desk.song(t.file); song && song->seconds > 0) {
                const auto whole = uint32_t(song->seconds * 1000);
                t.source_ms = std::min(t.source_ms, whole > 100 ? whole - 100 : 0);
                t.duration_ms = std::min(t.duration_ms, std::max(1u, whole - t.source_ms));
            }
            t.fade_in_ms = std::min(at_ms(m.fadeIn), t.duration_ms);
            t.fade_out_ms = std::min(at_ms(m.fadeOut), t.duration_ms - t.fade_in_ms);
            t.gain_percent = uint32_t(std::clamp(m.gain, 0, 400));
            format::validate_audio_mix(next);
            remember_film();
            project.audio = std::move(next);
            auto kept = notes;
            film::BeatChoice choice{t.file, int32_t(std::llround(std::clamp(m.shift, -5., 5.) * 1000)), uint32_t(std::clamp(m.tempo, 0, 2))};
            kept.beats.erase(std::remove_if(kept.beats.begin(), kept.beats.end(), [&](const auto& b) { return b.file == choice.file; }), kept.beats.end());
            if ((choice.shift_ms || choice.tempo) && kept.beats.size() < 16) kept.beats.push_back(std::move(choice));
            film::write_notes(project, kept);
            after_film_edit();
            break;
        }
        case A::removeMusic:
            require(c.choice >= 0 && size_t(c.choice) < project.audio.music.size(), "Music selection expired.");
            remember_film();
            project.audio.music.erase(project.audio.music.begin() + c.choice);
            after_film_edit();
            break;
        case A::addMark: case A::removeMark: {
            auto kept = notes;
            const auto at = at_ms(c.value);
            const auto close_by = std::find_if(kept.marks.begin(), kept.marks.end(), [&](uint32_t m) { return m + 60 >= at && m <= at + 60; });
            if (c.action == A::removeMark) {
                require(close_by != kept.marks.end(), "There is no mark here.");
                kept.marks.erase(close_by);
            } else {
                if (close_by != kept.marks.end()) break;
                require(kept.marks.size() < 512, "Too many marks.");
                kept.marks.insert(std::lower_bound(kept.marks.begin(), kept.marks.end(), at), at);
            }
            remember_film();
            film::write_notes(project, kept);
            after_film_edit();
            break;
        }
        case A::setFilmSound: {
            remember_film();
            const auto gain = uint32_t(std::clamp(c.value, 0., 400.));
            project.audio.game_gain.clear();
            if (gain != 100) project.audio.game_gain.push_back({0, gain});
            project.audio.score_lane.fade_out_ms = at_ms(std::clamp(c.value2, 0., 60.));
            after_film_edit();
            break;
        }
        case A::undoFilm: {
            require(!filmUndo.empty(), "Nothing to undo.");
            filmRedo.push_back({project, segmentIds});
            auto state = std::move(filmUndo.back());
            filmUndo.pop_back();
            restore_film(std::move(state));
            break;
        }
        case A::redoFilm: {
            require(!filmRedo.empty(), "Nothing to redo.");
            filmUndo.push_back({project, segmentIds});
            auto state = std::move(filmRedo.back());
            filmRedo.pop_back();
            restore_film(std::move(state));
            break;
        }
        case A::deleteProject: {
            // Only the plan of the film. Its clips and finished films stay.
            const auto path = file(s.activeProject, gallery::Kind::project);
            std::error_code ec;
            const auto bin = root / "projects" / "archive";
            fs::create_directories(bin, ec);
            auto to = bin / path.filename();
            for (unsigned n = 2; fs::exists(to, ec); ++n)
                to = bin / (path.stem().wstring() + L" (" + std::to_wstring(n) + L")" + path.extension().wstring());
            fs::rename(path, to, ec);
            require(!ec, "The project could not be put away.");
            closeClip();
            projectDirty = false;
            s.activeProject = 0;
            project = {};
            segmentIds.clear();
            filmUndo.clear();
            filmRedo.clear();
            updateSegments();
            scan();
            break;
        }
        default: break;
        }
    }

    static uint64_t scene_us(double seconds) {
        return uint64_t(std::max<long long>(0, std::llround(seconds * 1e6)));
    }
    // A 3D recording lies in blocks of two seconds. Whoever comes first to a new one decodes it,
    // and that was Present, once every two seconds of a clip that plays.
    void read_scene_ahead() {
        if (!s.playing || !sceneTrack) return;
        const double ahead = 1.5 * std::max(1., s.playbackPercent * .01);
        sceneTrack->prefetch(scene_us(std::min(s.playheadSeconds + ahead, s.trimEndSeconds)));
    }

    // ---- the recorded picture, for clips without a 3D recording
    void forget_pictures() {
        pictures.reset();
        picturesRead=false;
        shownPicture=UINT64_MAX;
        s.flatPicture.reset();
    }
    void read_picture() {
        if (!showPictures || !s.activeClip) {
            if (s.flatPicture) forget_pictures();
            return;
        }
        if (!picturesRead) {
            picturesRead=true;
            for (const auto& t : source.tracks)
                if (t.tag==picture::Clip::tag && !pictures) pictures=picture::Clip::parse(t);
        }
        if (!pictures) return;
        const auto us=uint64_t(std::max<long long>(0,std::llround(s.playheadSeconds*1e6)));
        const auto time=pictures->frame_time(us);
        if (!time || *time==shownPicture) return; // the last one stays over a gap
        shownPicture=*time;
        const auto window=pictures->sample(us);
        const uint8_t* pixels=window ? window->sample(us) : nullptr;
        if (!pixels) return;
        movies::Frame frame{pictures->width(),pictures->height(),{}};
        frame.rgba.assign(pixels,pixels+size_t(frame.width)*frame.height*4);
        if (frame.width>movies::player_max_width || frame.height>movies::player_max_height)
            frame=movies::scale_fit(frame,movies::player_max_width,movies::player_max_height);
        auto out=std::make_shared<ui::MovieFrame>();
        out->width=frame.width; out->height=frame.height;
        out->rgba=std::move(frame.rgba);
        out->serial=++movieFrameSerial;
        s.flatPicture=std::move(out);
    }

    // ---- finished films with their sound
    void movie_voice() {
        if (movieSoundJob.valid() && movieSoundJob.wait_for(0s) == std::future_status::ready) {
            auto sound = movieSoundJob.get();
            if (movieJobFile == moviePlayer.path()) {
                movieSound = std::move(sound);
                movieSoundFile = movieJobFile;
                s.movieHasSound = movieSound && !movieSound->stereo.empty();
            }
        }
        movieVoice.stop();
        if (!s.moviePlaying || !moviePlayer.is_open()) return;
        if (movieSoundFile == moviePlayer.path()) {
            if (s.movieHasSound) movieVoice.play(movieSound, s.moviePlayheadSeconds, 1);
        } else if (!movieSoundJob.valid()) {
            // Read beside the picture: that begins at once, the sound joins it.
            movieJobFile = moviePlayer.path();
            movieSoundJob = std::async(std::launch::async, [target = movieJobFile]() -> std::shared_ptr<const audio::Clip> {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                auto sound = std::make_shared<audio::Clip>();
                std::string ignored;
                try { if (audio::decode_film_sound(target, *sound, ignored)) return sound; } catch (...) {}
                return {};
            });
        }
    }

    ui::Id id(const fs::path& path) {
        auto& value = paths[path];
        if (!value) value = ++serial;
        return value;
    }
    fs::path file(ui::Id key, gallery::Kind kind) const {
        for (auto& p : paths)
            if (p.second == key && p.first.parent_path() == root/(kind == gallery::Kind::clip ? "clips" : "projects"))
                return p.first;
        throw std::runtime_error("File selection expired.");
    }
    fs::path movieFile(ui::Id key) const {
        for (auto& p : paths)
            if (p.second == key && p.first.parent_path() == movies::exports_directory(root))
                return p.first;
        throw std::runtime_error("Finished export selection expired.");
    }
    void closeMovie() {
        moviePlayer.close();
        movieVoice.stop();
        movieSound.reset();
        movieSoundFile.clear();
        s.movieHasSound = false;
        s.activeMovie = 0;
        s.moviePlaying = false;
        s.moviePlayheadSeconds = 0.0;
        s.moviePreview.reset();
    }
    void publishMovieFrame(movies::Frame&& frame) {
        if (!frame.width || !frame.height || frame.rgba.empty()) return;
        auto out = std::make_shared<ui::MovieFrame>();
        out->width = frame.width;
        out->height = frame.height;
        out->rgba = std::move(frame.rgba);
        out->serial = ++movieFrameSerial;
        s.moviePreview = std::move(out);
    }
    size_t index(ui::Id key) const {
        auto i = std::find(segmentIds.begin(),segmentIds.end(),key);
        require(i!=segmentIds.end(),"Segment selection expired.");
        return size_t(i-segmentIds.begin());
    }
    void updateSegments(bool sound = true) {
        s.segments.clear();
        for (size_t i=0; i<project.clips.size(); ++i) {
            const auto& e=project.clips[i];
            const auto clipPath = root/"clips"/fs::u8path(e.file);
            const auto clipId = id(clipPath);
            bool has3d = false;
            if (auto covIt = coverages.find(clipId); covIt != coverages.end()) {
                has3d = covIt->second.hasSceneTrack;
            } else {
                has3d = tracks::SceneTrack::inspect_file_has_scene_track(clipPath);
            }
            const bool use3d = format::read_segment_scene_mode(e);
            s.segments.push_back({segmentIds[i], clipId, e.file, e.in_ms*.001, e.out_ms*.001, use3d, has3d});
        }
        s.projectAudio=project.audio;
        publishProject(sound);
    }
    // Two layouts that sound the same: where every clip lies, and how fast it runs.
    static bool same_pace(const std::vector<film::Cut>& a, const std::vector<film::Cut>& b) {
        return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const film::Cut& x, const film::Cut& y) {
            const auto& p = x.timing.markers;
            const auto& q = y.timing.markers;
            return x.start == y.start && x.length == y.length && x.timing.start == y.timing.start && x.timing.end == y.timing.end &&
                std::equal(p.begin(), p.end(), q.begin(), q.end(), [](const ui::Marker& m, const ui::Marker& n) {
                    return m.seconds == n.seconds && m.speedPercent == n.speedPercent && m.blend == n.blend &&
                        (m.film && m.film->rampSpeed) == (n.film && n.film->rampSpeed);
                });
        });
    }
    // Camera keys, titles and names change nothing one hears, unless they change the pace.
    void publishProject(bool sound = true) {
        const auto before = cuts;
        refresh_film();
        sound = sound || !same_pace(before, cuts);
        s.projectAudio=project.audio;
        s.projectDocument=s.activeProject ? std::make_shared<const format::Project>(project) : nullptr;
        if (sound) ++previewRevision;
    }
    void closeClip() {
        stop_preview();
        s.activeSegment=s.activeClip=0;
        s.playing=false;
        s.clipHasSceneTrack=false;
        s.markers.clear();
        s.cues.clear();
        s.clipWorld={};
        s.cameraTargets.clear();
        s.sceneActors.clear();
        s.selectedActor=0;
        s.recordedCamera.reset();
        clipDirty=false;
        targets={};
        sceneTrack.reset();
        s.sceneTrack.reset();
        s.film.playing=s.film.waiting=false;
        source={};
        forget_pictures();
        sourceTime={};
        clear_history();
        ++previewRevision;
    }
    void openClip(ui::Id key, ui::Id segment) {
        const auto path = file(key,gallery::Kind::clip);
        std::error_code ec;
        const auto modified = fs::last_write_time(path, ec);
        // Two parts of one recording: everything is here already.
        const bool same = segment && s.activeSegment && s.activeClip==key && !ec && modified==sourceTime;
        std::shared_ptr<Loaded> next;
        if (!same) {
            if (aheadJob.valid() && aheadFile==path) ahead=aheadJob.get();
            if (ahead && ahead->file==path && !ec && ahead->modified==modified) next=std::move(ahead);
            else next=load_clip(path);
            ahead.reset();
            if (aheadFile==path) aheadFile.clear();
            // Of several clips the player has to know which one. Archived ones are gone from the folder.
            require(next->error.empty(),segment ? "Could not open project clip "+path.filename().u8string()+": "+next->error : next->error);
        }
        const format::Clip& opened = same ? source : next->clip;
        format::ProjectClip base;
        // Only the marker track is needed to resolve project inheritance.
        for (const auto& t : opened.tracks) if (t.tag==format::marker_tag) base.edits.push_back(t);
        std::optional<format::MarkerPath> markers;
        double first=0, last=opened.duration_ms*.001;
        if (segment) {
            const auto& entry=project.clips[index(segment)];
            require(format::read_marker_path(entry,markers,error),error);
            first=entry.in_ms*.001;
            last=entry.out_ms*.001;
        } else {
            const auto range=clip_range(opened);
            first=range.first*.001;
            last=range.second*.001;
        }
        if (!markers) require(format::read_marker_path(base,markers,error),error);
        std::vector<format::Cue> cues;
        if (!segment || !format::read_cues(project.clips[index(segment)].edits,cues))
            format::read_cues(opened.tracks,cues);
        s.cues=std::move(cues);
        s.clipWorld={};
        // A newer version's choice is not understood here: the clip opens as it was recorded.
        try {
            if (!segment || !format::read_world(project.clips[index(segment)].edits,s.clipWorld))
                format::read_world(opened.tracks,s.clipWorld);
        } catch (const std::exception&) { s.clipWorld={}; }
        clipDirty=false;
        if (!segment) {
            projectDirty=false; s.activeProject=0; project={}; segmentIds.clear();
            filmUndo.clear(); filmRedo.clear();
            updateSegments();
        }
        if (!same) {
            source=std::move(next->clip);
            forget_pictures();
            sourceTime=modified;
            targets=std::move(next->targets);
            sceneTrack=std::move(next->scene);
        }
        s.sceneTrack=sceneTrack;
        s.clipHasSceneTrack = static_cast<bool>(sceneTrack);
        s.cameraTargets.clear();
        s.sceneActors.clear();
        s.selectedActor = 0;
        s.recordedCamera.reset();
        s.activeClip=key;
        s.activeSegment=segment;
        s.trimStartSeconds=s.playheadSeconds=first;
        s.trimEndSeconds=last;
        s.playing=false;
        s.splineDefaults=markers ? markers->defaults : ui::SplineSettings{};
        s.markers=markers ? std::move(markers->markers) : std::vector<ui::Marker>{};
        clear_history();
        targets.sample(source, s.playheadSeconds, s);
        // Another part of the same project sounds as before: the sound is that of the whole film.
        if (segment) {
            s.film.seconds=timeline_seconds();
            if (s.film.playing) return;
        } else ++previewRevision;
        stop_preview();
    }
    void saveClip() {
        if (s.activeSegment) {
            require(format::save(file(s.activeProject,gallery::Kind::project),project,error),error);
            return;
        }
        // Move tracks into the codec adapter to avoid copying recorded media.
        format::ProjectClip adapter;
        adapter.edits.swap(source.tracks);
        bool ok=false;
        try { ok=format::write_marker_path(adapter,{s.splineDefaults,s.markers},error); }
        catch (...) { source.tracks.swap(adapter.edits); throw; }
        source.tracks.swap(adapter.edits);
        require(ok,error);
        format::Track trim{trim_tag,1,{}};
        for (double seconds : {s.trimStartSeconds,s.trimEndSeconds}) {
            const auto value=uint32_t(std::llround(seconds*1000));
            for (unsigned i=0;i<4;++i) trim.payload.push_back(uint8_t(value>>(8*i)));
        }
        auto it=std::find_if(source.tracks.begin(),source.tracks.end(),[](auto& t){return t.tag==trim_tag;});
        if (it!=source.tracks.end()) *it=std::move(trim);
        else if (s.trimStartSeconds!=0 || std::llround(s.trimEndSeconds*1000)!=source.duration_ms)
            source.tracks.push_back(std::move(trim));
        // The list is sorted by date. A clip is as old as its recording, however
        // late its camera keys were set.
        const auto path=file(s.activeClip,gallery::Kind::clip);
        std::error_code ec;
        const auto recorded=fs::last_write_time(path,ec);
        require(format::save(path,source,error),error);
        if (!ec) fs::last_write_time(path,recorded,ec);
        desk.forget(path); // its date does not tell that it has changed
        if (aheadJob.valid()) aheadJob.wait();
        aheadJob={};
        ahead.reset();
        aheadFile.clear();
    }
    void marker(const ui::Command& c) {
        auto markers=c.action==A::setMarkers ? c.markers : s.markers;
        auto it=std::find_if(markers.begin(),markers.end(),[&](auto& m){return m.id==c.marker;});
        if (c.action==A::setMarkers) {
            ui::Id last=0;
            for (const auto& m : markers) last=std::max(last,m.id);
            for (const auto& m : s.markers) {
                last=std::max(last,m.id);
                require(!m.boundary || std::any_of(markers.begin(),markers.end(),[&](auto& kept) {
                    return kept.id==m.id && kept.seconds==m.seconds && kept.boundary; }),"Boundary marker is fixed.");
            }
            for (auto& m : markers) if (!m.id) m.id=++last;
        } else if (c.action==A::addMarker) {
            auto m=c.settings;
            m.id=1;
            while (std::any_of(markers.begin(),markers.end(),[&](auto& other){return other.id==m.id;})) ++m.id;
            m.seconds=c.value;
            markers.push_back(m);
        } else {
            require(it!=markers.end(),"Marker selection expired.");
            if (c.action==A::changeMarker) {
                auto m=c.settings;
                m.id=it->id; m.seconds=it->seconds; m.boundary=it->boundary;
                *it=m;
            } else {
                require(!it->boundary,"Boundary marker is fixed.");
                if (c.action==A::removeMarker) markers.erase(it);
                else it->seconds=c.value;
            }
        }
        for (auto& m : markers) require(m.seconds>=0 && m.seconds<=source.duration_ms*.001,"Marker outside clip.");
        std::stable_sort(markers.begin(),markers.end(),[](auto& a,auto& b){return a.seconds<b.seconds;});
        format::ProjectClip scratch;
        auto& destination=s.activeSegment ? project.clips[index(s.activeSegment)] : scratch;
        require(format::write_marker_path(destination,{s.splineDefaults,markers},error),error);
        s.markers.swap(markers);
        if (s.activeSegment) publishProject(false);
    }
public:
    ui::Snapshot s;
    std::shared_ptr<const tracks::SceneTrack> active_scene_track() const { return sceneTrack; }
    bool rebase{}; // reading held us up: the time that went by was not played
    bool unsaved() const { return clipDirty || projectDirty; }
    explicit Library(fs::path dir): root(std::move(dir)), desk(root / "clips") {}
    void after_work() { read_picture(); read_scene_ahead(); }
    void read_scene(double seconds, double reach) {
        if (!sceneTrack) return;
        const double most = sceneTrack->duration_us() * 1e-6;
        for (double t = std::max(0., seconds - reach); t < std::min(seconds + reach, most) + .5; t += .25)
            sceneTrack->prefetch(scene_us(std::min({t, seconds + reach + .25, most})));
    }
    bool wants_waking() const { return s.activeProject != 0 || movieSoundJob.valid() || aheadJob.valid(); }
    void stop_preview() {
        if (previewPlaying) {
            audioPreview.stop();
            previewPlaying = false;
        }
    }
    void advance(double elapsed) {
        if (movieSoundJob.valid() && movieSoundJob.wait_for(0s) == std::future_status::ready) movie_voice();
        if (s.activeProject && desk.poll()) {
            refresh_film();
            if (desk.new_sound()) ++previewRevision;
        }
        look_ahead();
        if (elapsed > 0 && s.moviePlaying && moviePlayer.is_open()) {
            const double dur = moviePlayer.duration_seconds();
            s.moviePlayheadSeconds += elapsed;
            if (dur > 0.0 && s.moviePlayheadSeconds >= dur) {
                s.moviePlayheadSeconds = dur;
                s.moviePlaying = false;
                movieVoice.stop();
            }
            movies::Frame frame;
            bool changed = false;
            std::string playErr;
            if (moviePlayer.read_at(s.moviePlayheadSeconds, frame, changed, playErr)) {
                if (changed) publishMovieFrame(std::move(frame));
            } else {
                s.moviePlaying = false;
                if (!playErr.empty()) s.status = playErr;
            }
        }
        bool jumped = false;
        while (elapsed>0 && s.playing && !s.film.waiting) {
            const double rate=s.playbackPercent*.01;
            const double interval=replay_editor::markers::retimed_duration(s.markers,s.playheadSeconds,s.trimEndSeconds)/rate;
            if (elapsed<interval) {
                s.playheadSeconds=replay_editor::markers::source_time_at_output(
                    s.markers,s.playheadSeconds,s.trimEndSeconds,elapsed*rate);
                if (s.activeSegment) s.film.seconds=timeline_seconds();
                sync_preview(jumped);
                return;
            }
            elapsed-=interval;
            s.playheadSeconds=std::max(s.playheadSeconds,s.trimEndSeconds);
            size_t following=s.activeSegment ? index(s.activeSegment)+1 : segmentIds.size();
            const bool wholeFilm=s.film.playing;
            s.playing=false;
            if (following<segmentIds.size()) {
                const auto began=std::chrono::steady_clock::now();
                openClip(s.segments[following].clip,segmentIds[following]);
                s.playing=true;
                jumped = !wholeFilm;
                if (std::chrono::steady_clock::now()-began > 60ms) { rebase=true; elapsed=0; }
            } else if (wholeFilm) {
                s.film.seconds=s.film.length;
                ++s.film.played;
                end_film();
            }
        }
        sync_preview(jumped);
    }
    std::optional<freecam::camera::Pose> camera() {
        if (!s.activeClip) return {};
        targets.sample(source,s.playheadSeconds,s);
        if (s.markers.empty()) return targets.camera();
        auto m=replay_editor::markers::evaluate(s.markers,s.playheadSeconds,targets.scene(),s.splineDefaults);
        return m ? std::optional<freecam::camera::Pose>(m->camera) : std::nullopt;
    }
    void scan() {
        std::vector<gallery::Entry> clips,projects;
        require(gallery::list(root/"clips",gallery::Kind::clip,clips,error),error);
        require(gallery::list(root/"projects",gallery::Kind::project,projects,error),error);
        s.clips.clear(); s.projects.clear();
        std::map<ui::Id,Preview> current;
        std::map<ui::Id,CoverageEntry> currentCov;
        for (const auto& e : clips) {
            auto key=id(e.file);
            ui::Clip clip{key,e.file.filename().u8string(),duration(e.file)*.001,0,e.favourite};
            auto prevCov = coverages.find(key);
            if (prevCov != coverages.end() && prevCov->second.modified == e.modified) {
                currentCov.emplace(key, prevCov->second);
            } else {
                CoverageEntry ce{e.modified, false, -1.f, false};
                // Just saved, or held by a virus scanner: what could not be read is asked again.
                // Remembered, the clip had neither picture nor 3D scene until the next start.
                if (!std::ifstream(e.file, std::ios::binary)) ce.modified = {};
                picture::inspect_file_coverage(e.file, ce.hasPicture, ce.percent);
                ce.hasSceneTrack = tracks::SceneTrack::inspect_file_has_scene_track(e.file);
                currentCov.emplace(key, ce);
            }
            const auto& cov = currentCov[key];
            clip.hasPicture = cov.hasPicture;
            clip.pictureCoveragePercent = cov.percent;
            clip.hasSceneTrack = cov.hasSceneTrack;
            if (e.has_thumbnail) {
                auto path=e.file;
                std::error_code ec;
                auto modified=fs::last_write_time(path.replace_extension(".bmp"),ec);
                auto prev=previews.find(key);
                if (!ec && prev!=previews.end() && prev->second.modified==modified)
                    current.emplace(key,prev->second);
                else if (!ec) {
                    std::vector<uint8_t> rgba;
                    std::string ignored;
                    Preview preview{modified,{}};
                    if (gallery::read_thumbnail(e.file,rgba,ignored)) {
                        preview.image=std::make_shared<ui::GalleryPreview>();
                        auto& image=*preview.image;
                        for (int y=0;y<image.height;++y) for (int x=0;x<image.width;++x) {
                            auto srcX=(2*x+1)*gallery::thumb_width/(2*image.width);
                            auto srcY=(2*y+1)*gallery::thumb_height/(2*image.height);
                            image.rgba[y*image.width+x]=read32(rgba.data()+4*(srcY*gallery::thumb_width+srcX));
                        }
                    }
                    current.emplace(key,std::move(preview));
                }
                auto found=current.find(key);
                if (found!=current.end()) clip.preview=found->second.image;
            }
            s.clips.push_back(std::move(clip));
        }
        previews.swap(current);
        coverages.swap(currentCov);
        for (const auto& e : projects) s.projects.push_back({id(e.file),e.file.stem().u8string()});

        // Films a crash or a power cut left behind.
        for (const auto& kept : exporting::recoverUnfinished(movies::exports_directory(root)))
            s.status = "An unfinished export was saved as \"" + kept.filename().u8string() + "\".";
        std::vector<movies::Entry> rawMovies;
        std::string movieErr;
        if (movies::list(movies::exports_directory(root), rawMovies, movieErr, false)) {
            s.movies.clear();
            std::map<fs::path, MovieCacheEntry> nextMovies;
            for (auto& e : rawMovies) {
                auto cached = movieCache.find(e.path);
                if (cached != movieCache.end() &&
                    cached->second.modified == e.modified &&
                    cached->second.bytes == e.bytes &&
                    cached->second.entry.kind == e.kind &&
                    cached->second.entry.frame_count == e.frame_count) {
                    auto entry = cached->second;
                    entry.entry.date_text = e.date_text;
                    nextMovies.emplace(e.path, std::move(entry));
                } else {
                    MovieCacheEntry item;
                    item.modified = e.modified;
                    item.bytes = e.bytes;
                    item.entry = e;
                    movies::Frame thumb;
                    movies::probe(e.path, item.entry, &thumb);
                    if (thumb.width && thumb.height && !thumb.rgba.empty()) {
                        item.mini = std::make_shared<ui::GalleryPreview>();
                        movies::make_mini_preview(thumb, item.mini->rgba.data(),
                                                  ui::GalleryPreview::width, ui::GalleryPreview::height);
                        item.thumb = std::make_shared<ui::MovieFrame>();
                        item.thumb->width = thumb.width;
                        item.thumb->height = thumb.height;
                        item.thumb->rgba = std::move(thumb.rgba);
                        item.thumb->serial = ++movieFrameSerial;
                    }
                    nextMovies.emplace(e.path, std::move(item));
                }
                const auto& m = nextMovies.at(e.path);
                ui::FinishedMovie row;
                row.id = id(e.path);
                row.name = m.entry.name;
                row.date = m.entry.date_text;
                row.unplayableReason = m.entry.unplayable_reason;
                row.durationSeconds = m.entry.duration_seconds;
                row.bytes = m.entry.bytes;
                row.width = m.entry.width;
                row.height = m.entry.height;
                row.frameCount = m.entry.frame_count;
                row.isPngSequence = m.entry.kind == movies::Kind::png_sequence;
                row.playable = m.entry.playable;
                row.preview = m.mini;
                s.movies.push_back(std::move(row));
            }
            movieCache.swap(nextMovies);
            if (s.activeMovie && std::none_of(s.movies.begin(), s.movies.end(),
                [&](const ui::FinishedMovie& m) { return m.id == s.activeMovie; })) {
                closeMovie();
            }
        }
    }
    std::vector<EditingService::StillEvent> takeStillEvents() {
        std::vector<EditingService::StillEvent> out;
        out.swap(stillEvents);
        return out;
    }
    EditingService::StillEvent saveStillNow(fx::Grade grade) {
        auto snap = s;
        snap.exportGrade = grade;
        stills::Result result;
        std::string err;
        if (stills::save_still(root/"clips", root/"stills", snap, result, err)) {
            s.status = "Still saved: " + result.path.filename().u8string();
            return {true, std::move(result.path), result.width, result.height, {}};
        }
        s.status = err;
        return {false, {}, 0, 0, std::move(err)};
    }
    void apply(const ui::Command& c) {
        require(std::isfinite(c.value),"Invalid edit value.");
        if (c.project && c.action!=A::openProject) require(c.project==s.activeProject,"Project selection changed.");
        switch(c.action) {
        case A::saveEdits: autosave(); break;
        case A::playFilm: case A::stopFilm: case A::holdFilm: case A::seekFilm: case A::setJoin: case A::setSegmentRange:
        case A::setFilmLength: case A::placeSegment: case A::splitFilm: case A::cutsOnBeats: case A::addMusic:
        case A::changeMusic: case A::removeMusic: case A::addMark: case A::removeMark: case A::setFilmSound:
        case A::undoFilm: case A::redoFilm: case A::deleteProject:
            film_command(c); break;
        case A::showPictures: showPictures=c.value!=0; break;
        case A::browseSounds: s.files=list_sounds(c.text); break;
        case A::closeBrowser: s.files={}; break;
        case A::newProject: case A::openProject: {
            autosave();
            filmUndo.clear(); filmRedo.clear();
            format::Project opened;
            ui::Id key=c.project;
            if (c.action==A::newProject) {
                auto dir=root/"projects";
                fs::create_directories(dir);
                fs::path path;
                for (unsigned n=1;;++n) {
                    opened.name="Project "+std::to_string(n);
                    path=dir/(opened.name+format::project_extension);
                    if (fs::exists(path)) continue;
                    if (format::create_project(path,opened,error)) break;
                    require(fs::exists(path),error);
                }
                key=id(path);
                scan();
            } else require(format::load(file(key,gallery::Kind::project),opened,error),error);
            closeClip();
            projectDirty=false;
            project=std::move(opened);
            segmentIds.clear();
            for (size_t i=0;i<project.clips.size();++i) segmentIds.push_back(++serial);
            s.film.seconds=0;
            s.activeProject=key; updateSegments(); break;
        }
        case A::openClip: autosave(); closeMovie(); s.film.playing=s.film.waiting=false; openClip(c.clip,0); break;
        case A::refreshMovies: autosave(); scan(); break;
        case A::openExportsFolder:
            require(movies::open_folder(c.choice==1 ? root/"stills" : movies::exports_directory(root), error), error);
            break;
        case A::showMovieInFolder: {
            // Without a selection: the film that was finished last.
            const auto target = c.clip ? movieFile(c.clip) : fs::u8path(c.text);
            require(movies::show_in_folder(target, error), error);
            break;
        }
        case A::openMovie: {
            const auto target = movieFile(c.clip);
            closeMovie();
            s.activeMovie = c.clip;
            s.moviePlayheadSeconds = 0.0;
            s.moviePlaying = false;
            if (auto it = movieCache.find(target); it != movieCache.end() && it->second.thumb) {
                auto frameCopy = std::make_shared<ui::MovieFrame>(*it->second.thumb);
                frameCopy->serial = ++movieFrameSerial;
                s.moviePreview = std::move(frameCopy);
            }
            std::string openErr;
            if (moviePlayer.open(target, openErr)) {
                movies::Frame first;
                bool changed = false;
                if (moviePlayer.read_at(0.0, first, changed, openErr) && changed)
                    publishMovieFrame(std::move(first));
                if (c.value != 0.0) s.moviePlaying = true;
                s.playing = s.film.playing = false;
                stop_preview();
                movie_voice();
            } else if (!openErr.empty()) s.status = openErr;
            break;
        }
        case A::toggleMoviePlayback:
            if (s.activeMovie && moviePlayer.is_open()) {
                const double dur = moviePlayer.duration_seconds();
                if (!s.moviePlaying && dur > 0.0 && s.moviePlayheadSeconds >= dur)
                    s.moviePlayheadSeconds = 0.0;
                s.moviePlaying = !s.moviePlaying;
                movie_voice();
            }
            break;
        case A::seekMovie:
            if (s.activeMovie && moviePlayer.is_open()) {
                const double dur = moviePlayer.duration_seconds();
                s.moviePlayheadSeconds = dur > 0.0 ? std::clamp(c.value, 0.0, dur) : 0.0;
                movies::Frame frame;
                bool changed = false;
                std::string seekErr;
                if (moviePlayer.read_at(s.moviePlayheadSeconds, frame, changed, seekErr) && changed)
                    publishMovieFrame(std::move(frame));
                movie_voice();
            }
            break;
        case A::closeMovie:
            closeMovie();
            break;
        case A::deleteMovie: {
            const auto target = movieFile(c.clip);
            if (moviePlayer.is_open() && moviePlayer.path() == target) closeMovie();
            else if (s.activeMovie == c.clip) closeMovie();
            require(movies::remove(movies::exports_directory(root), target, error), error);
            scan();
            s.status = "Finished export deleted.";
            break;
        }
        case A::saveStill:
            stillEvents.push_back(saveStillNow(c.exportGrade));
            break;
        case A::setFavourite:
            require(gallery::set_favourite(file(c.clip,gallery::Kind::clip),c.value!=0,error),error); scan(); break;
        case A::archiveClip: {
            fs::path trash;
            require(gallery::archive(file(c.clip,gallery::Kind::clip),trash,error),error);
            if (s.activeClip==c.clip) closeClip();
            scan(); break;
        }
        case A::saveProject:
            require(format::save(file(c.project,gallery::Kind::project),project,error),error);
            projectDirty=false; s.status="Project saved."; break;
        case A::renameProject: {
            require(s.activeProject != 0, "Select a project.");
            std::string name = c.text;
            while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
            while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
            require(!name.empty() && name.size() <= 80, "Enter a valid project name.");
            for (unsigned char ch : name) {
                require(ch >= 32 && ch != '/' && ch != '\\' && ch != ':' && ch != '*' &&
                        ch != '?' && ch != '"' && ch != '<' && ch != '>' && ch != '|',
                        "Project name contains invalid characters.");
            }
            const auto oldPath = file(s.activeProject, gallery::Kind::project);
            const auto newPath = oldPath.parent_path() / fs::u8path(name + format::project_extension);
            std::error_code same;
            const bool letters = newPath != oldPath && fs::equivalent(newPath, oldPath, same) && !same; // only capitals differ
            if (newPath != oldPath && !letters) {
                require(!fs::exists(newPath), "A project with that name already exists.");
            }
            project.name = name;
            if (letters) {
                require(format::save(oldPath, project, error), error);
                fs::rename(oldPath, newPath);
                const ui::Id id = s.activeProject;
                paths.erase(oldPath);
                paths[newPath] = id;
                publishProject(false);
                scan();
                s.status = "Project renamed to " + name + ".";
                break;
            }
            require(format::save(newPath, project, error), error);
            if (newPath != oldPath) {
                std::error_code ec;
                fs::remove(oldPath, ec);
                const ui::Id oldId = s.activeProject;
                paths.erase(oldPath);
                paths[newPath] = oldId;
            }
            publishProject(false);
            scan();
            s.status = "Project renamed to " + name + ".";
            break;
        }
        case A::setProjectAudio:
            require(s.activeProject!=0,"Select a project.");
            format::validate_audio_mix(c.projectAudio);
            remember_film();
            project.audio=s.projectAudio=c.projectAudio;
            projectDirty=true;
            publishProject(); break;
        case A::appendSegment: {
            require(s.activeProject!=0,"Select a project.");
            auto path=file(c.clip,gallery::Kind::clip);
            format::Clip loaded;
            require(format::load(path,loaded,error),error);
            const auto range=clip_range(loaded);
            remember_film();
            if (!projects::insert(project,segmentIds.size(),path.filename(),range.second-range.first,error)) { filmUndo.pop_back(); throw std::runtime_error(error); }
            auto& added=project.clips.back();
            added.raw_duration_ms=loaded.duration_ms;
            added.in_ms=range.first;
            added.out_ms=range.second;
            // What can be shown in 3D is shown in 3D, unless the player says otherwise.
            if (c.choice && tracks::SceneTrack::inspect_file_has_scene_track(path)) format::write_segment_scene_mode(added,true,error);
            projectDirty=true;
            segmentIds.push_back(++serial); updateSegments(); break;
        }
        case A::setSegmentMode: {
            require(s.activeProject != 0, "Select a project.");
            auto i = index(c.segment);
            const bool want3d = c.value != 0.0;
            if (want3d) {
                const auto clipPath = root / "clips" / fs::u8path(project.clips[i].file);
                require(tracks::SceneTrack::inspect_file_has_scene_track(clipPath),
                        "Clip has no 3D scene track (ETRK v2).");
            }
            require(format::write_segment_scene_mode(project.clips[i], want3d, error), error);
            projectDirty=true;
            updateSegments(false);
            break;
        }
        case A::selectActor:
        case A::focusActor: {
            require(s.activeClip != 0, "Open a clip first.");
            const ui::Id targetId = c.actor ? c.actor : s.selectedActor;
            if (!targetId) {
                if (c.action == A::selectActor) { s.selectedActor = 0; break; }
                throw std::runtime_error("Select an actor first.");
            }
            auto it = std::find_if(s.sceneActors.begin(), s.sceneActors.end(),
                [&](const ui::SceneActor& a) { return a.id == targetId; });
            require(it != s.sceneActors.end(), "Actor not found in clip scene track.");
            s.selectedActor = it->id;
            if (c.action == A::focusActor) {
                if (s.playheadSeconds < it->firstSeconds || s.playheadSeconds > it->lastSeconds) {
                    s.playheadSeconds = std::clamp(it->firstSeconds, s.trimStartSeconds, s.trimEndSeconds);
                }
            }
            break;
        }
        case A::openSegment: case A::moveSegment: case A::duplicateSegment: case A::splitSegment: case A::removeSegment: {
            auto i=index(c.segment);
            // A step that fails leaves nothing to undo behind.
            const size_t steps=filmUndo.size();
            auto undone=filmRedo;
            if (c.action!=A::openSegment) remember_film();
            try {
            if (c.action==A::openSegment) { s.film.playing=s.film.waiting=false; if (!s.activeSegment) autosave(); openClip(s.segments[i].clip,c.segment); }
            else if (c.action==A::moveSegment) {
                require(c.value==1 || c.value==-1,"Invalid segment move.");
                size_t to=c.value>0 ? i+1 : i-1;
                require(projects::move(project,i,to,error),error);
                std::swap(segmentIds[i],segmentIds[to]);
            } else if (c.action==A::removeSegment) {
                require(projects::erase(project,i,error),error);
                segmentIds.erase(segmentIds.begin()+i);
                if (s.activeSegment==c.segment) closeClip();
            } else {
                
                if (c.action==A::duplicateSegment) require(projects::duplicate(project,i,error),error);
                else {
                    require(c.value>=0 && c.value<=project.clips[i].raw_duration_ms*.001,"Split outside clip.");
                    require(projects::split(project,i,uint64_t(std::llround(c.value*1000)),error),error);
                    if (s.activeSegment==c.segment) {
                        s.trimEndSeconds=project.clips[i].out_ms*.001;
                        clear_history(); // a step back would give this half the other one's time again
                    }
                }
                segmentIds.insert(segmentIds.begin()+i+1,++serial);
            }
            } catch (...) {
                if (filmUndo.size()>steps) { filmUndo.pop_back(); filmRedo=std::move(undone); }
                throw;
            }
            updateSegments(); break;
        }
        default: {
            const bool transport = c.action == A::togglePlayback || c.action == A::stop ||
                c.action == A::playbackSpeed || c.action == A::stepSpeed;
            const bool sameProjectSegment = transport && s.activeProject && s.activeSegment &&
                (!c.segment || std::find(segmentIds.begin(), segmentIds.end(), c.segment) != segmentIds.end());
            require(s.activeClip && (sameProjectSegment ||
                    ((!c.clip || c.clip == s.activeClip) && (!c.segment || c.segment == s.activeSegment))),
                    "Select the clip again.");
            switch (c.action) {
            case A::seek: s.film.playing=s.film.waiting=false; s.playheadSeconds=c.value; if (s.playing) rebase=true; break;
            case A::stepFrame: s.playing=false; s.playheadSeconds=targets.step(s.playheadSeconds,c.value>0); break;
            case A::stop: s.film.playing=s.film.waiting=false; s.playing=false; s.playheadSeconds=s.trimStartSeconds; break;
            case A::togglePlayback: {
                const bool wasPlaying = s.playing;
                if (c.value < 0) s.playing = false;
                else if (c.value > 0) {
                    if (s.playheadSeconds >= s.trimEndSeconds) s.playheadSeconds = s.trimStartSeconds;
                    s.playing = true;
                } else {
                    if (!s.playing && s.playheadSeconds >= s.trimEndSeconds) s.playheadSeconds = s.trimStartSeconds;
                    s.playing = !s.playing;
                }
                if (!wasPlaying && s.playing) rebase = true;
                if (!s.playing) s.film.playing = s.film.waiting = false;
                break;
            }
            case A::stepSpeed: case A::playbackSpeed:
                s.playbackPercent=float(std::clamp(c.action==A::stepSpeed ? s.playbackPercent+c.value*5 : c.value,5.,200.)); break;
            case A::addMarker: case A::changeMarker: case A::moveMarker: case A::removeMarker: case A::setMarkers:
                push_undo();
                try { marker(c); }
                catch (...) {
                    undoStack.pop_back();
                    s.canUndo = !undoStack.empty();
                    throw;
                }
                break;
            case A::addCue: case A::removeCue: {
                auto next=s.cues;
                if (c.action==A::addCue) {
                    require(c.cue.end_ms<=source.duration_ms,"Overlay outside clip.");
                    require(c.cue.kind!=format::CueKind::dissolve ||
                        (s.activeSegment && index(s.activeSegment)+1<segmentIds.size()),"Dissolve requires a following segment.");
                    next.push_back(c.cue);
                } else {
                    require(c.value>=0 && c.value<next.size(),"Overlay selection changed.");
                    auto i=size_t(c.value);
                    const auto& old=next[i];
                    require(old.kind==c.cue.kind && old.begin_ms==c.cue.begin_ms && old.end_ms==c.cue.end_ms &&
                            old.text==c.cue.text,"Overlay selection changed.");
                    next.erase(next.begin()+i);
                }
                push_undo();
                // The film page undoes whole states of the project. A title it did not know of
                // vanished together with the step before it.
                const bool ofFilm=s.activeSegment!=0;
                if (ofFilm) remember_film();
                try {
                    auto& tracks=s.activeSegment ? project.clips[index(s.activeSegment)].edits : source.tracks;
                    format::store_cues(tracks,next);
                    s.cues.swap(next);
                    if (s.activeSegment) publishProject(false);
                } catch (...) {
                    undoStack.pop_back();
                    if (ofFilm) filmUndo.pop_back();
                    s.canUndo = !undoStack.empty();
                    throw;
                }
                break;
            }
            case A::setClipWorld: {
                if (!s.activeClip || c.world==s.clipWorld) break;
                // A slider being dragged is one step.
                const bool step = c.value == 0;
                if (step) push_undo();
                else (s.activeSegment ? projectDirty : clipDirty) = true;
                try {
                    format::store_world(s.activeSegment ? project.clips[index(s.activeSegment)].edits : source.tracks,c.world);
                    s.clipWorld=c.world;
                    if (s.activeSegment) publishProject();
                } catch (...) {
                    if (step) undoStack.pop_back();
                    s.canUndo = !undoStack.empty();
                    throw;
                }
                break;
            }
            case A::undoEdit:
                require(!undoStack.empty(), "Nothing to undo.");
                redoStack.push_back(capture_edit_state());
                {
                    auto prev = std::move(undoStack.back());
                    undoStack.pop_back();
                    restore_edit_state(std::move(prev));
                }
                s.status = "Undid last edit.";
                break;
            case A::redoEdit:
                require(!redoStack.empty(), "Nothing to redo.");
                undoStack.push_back(capture_edit_state());
                {
                    auto next = std::move(redoStack.back());
                    redoStack.pop_back();
                    restore_edit_state(std::move(next));
                }
                s.status = "Redid edit.";
                break;
            case A::setThumbnail: {
                const auto clipPath = file(s.activeClip, gallery::Kind::clip);
                const uint64_t sourceUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(s.playheadSeconds * 1e6)));
                bool wrote = false;
                for (const auto& tr : source.tracks) {
                    if (tr.tag != picture::Clip::tag) continue;
                    if (auto parsed = picture::Clip::parse(tr)) {
                        if (auto win = parsed->sample(sourceUs)) {
                            if (const uint8_t* px = win->sample(sourceUs)) {
                                const unsigned w = parsed->width(), h = parsed->height();
                                require(gallery::write_thumbnail(clipPath, px, size_t(w) * h * 4, w, h,
                                        size_t(w) * 4, false, error), error);
                                wrote = true;
                                break;
                            }
                        }
                    }
                }
                require(wrote, "No picture frame available at playhead for thumbnail.");
                previews.erase(s.activeClip);
                scan();
                s.status = "Thumbnail updated from current frame.";
                break;
            }
            case A::saveClip: saveClip(); (s.activeSegment ? projectDirty : clipDirty)=false; s.status="Clip edits saved."; break;
            case A::setTrimStart: case A::setTrimEnd: {
                double first=c.action==A::setTrimStart ? c.value : s.trimStartSeconds;
                double last=c.action==A::setTrimEnd ? c.value : s.trimEndSeconds;
                require(first>=0 && last<=source.duration_ms*.001 && std::llround(last*1000)>std::llround(first*1000),"Invalid trim.");
                bool pushed;
                {
                    // One pull at the slider is one step back, not sixty.
                    const auto now=std::chrono::steady_clock::now();
                    pushed=c.action!=lastTrim || now-lastTrimTime>700ms || undoStack.empty() ||
                        undoStack.size()!=lastTrimDepth || !redoStack.empty();
                    if (pushed) { push_undo(); if (s.activeSegment) remember_film(); }
                    else (s.activeSegment ? projectDirty : clipDirty)=true;
                    lastTrim=c.action; lastTrimTime=now; lastTrimDepth=undoStack.size();
                }
                try {
                    if (s.activeSegment) {
                        const auto i=index(s.activeSegment);
                        set_range(i,uint64_t(std::llround(first*1000)),uint64_t(std::llround(last*1000)));
                        std::vector<format::Cue> cues;
                        if (format::read_cues(project.clips[i].edits,cues)) s.cues=std::move(cues);
                        updateSegments();
                    }
                    s.trimStartSeconds=first; s.trimEndSeconds=last;
                } catch (...) {
                    if (pushed) { undoStack.pop_back(); if (s.activeSegment) filmUndo.pop_back(); }
                    s.canUndo = !undoStack.empty();
                    throw;
                }
                break;
            }
            default: throw std::runtime_error("Unknown editing command.");
            }
            break;
        }
        }
        if (s.activeClip) s.playheadSeconds=std::clamp(s.playheadSeconds,s.trimStartSeconds,s.trimEndSeconds);
        if (s.activeSegment && !cuts.empty()) s.film.seconds=timeline_seconds();
        const bool restartAudio = c.action==A::seek || c.action==A::playFilm || c.action==A::holdFilm || c.action==A::seekFilm || c.action==A::togglePlayback || c.action==A::stop ||
            c.action==A::stepFrame || c.action==A::stepSpeed || c.action==A::playbackSpeed ||
            c.action==A::setProjectAudio || c.action==A::openClip || c.action==A::openSegment ||
            c.action==A::setTrimStart || c.action==A::setTrimEnd;
        sync_preview(restartAudio);
    }
};
}

struct EditingService::Worker {
    std::mutex mutex;
    std::condition_variable signal;
    std::condition_variable done;
    bool stopping{};
    uint64_t queued{}, publishedEdits{};
    uint64_t scanRequested{}, scanCompleted{};
    std::vector<ui::Command> pending;
    std::optional<std::pair<double,double>> sceneWanted; // moment and reach, of the open clip
    bool sceneUnused{};
    std::optional<ui::Snapshot> published;
    std::vector<EditingService::StillEvent> stillEvents;
    std::optional<freecam::camera::Pose> pose;
    std::shared_ptr<const tracks::SceneTrack> publishedSceneTrack;
    Library library;
    std::thread thread;
    explicit Worker(fs::path root):library(std::move(root)),thread([this]{run();}) {}
    ~Worker() {
        { std::lock_guard lock(mutex); stopping=true; }
        signal.notify_one();
        done.notify_all();
        thread.join();
    }
    // What leaves this thread ends the game, and not all of serve() stands behind its own guard:
    // the lists of commands and pictures grow outside of it.
    void run() {
        if (safety::attempt([this] { serve(); })) return;
        safety::disable("the thread that opens and plays clips");
        done.notify_all();
    }
    void serve() {
        using Clock=std::chrono::steady_clock;
        auto last=Clock::now(), refresh=last;
        auto& s=library.s;
        // Whoever lets go of a recording last frees it, and that takes tens of milliseconds for a
        // full street. This thread keeps every one it gave away until nobody else has it, so that it
        // is never a picture of the game at a film's cut.
        std::vector<std::shared_ptr<const tracks::SceneTrack>> given;
        for (;;) {
            std::vector<ui::Command> work;
            uint64_t targetScan=0;
            bool forceScan=false;
            std::optional<std::pair<double,double>> scenePart;
            bool forget=false;
            {
                std::unique_lock lock(mutex);
                signal.wait_until(lock,(s.playing || s.moviePlaying) ? std::min(refresh,last+16ms)
                    : library.wants_waking() ? std::min(refresh,last+200ms) : refresh,[&]{
                    return stopping || !pending.empty() || sceneWanted || sceneUnused || scanRequested!=scanCompleted;
                });
                if (stopping && pending.empty()) { library.stop_preview(); return; }
                work.swap(pending);
                // A save writes the whole clip (0.4 s for 134 MB). What was asked before it is shown first:
                // closing the editor stops a clip and saves it, and until the stop is known the
                // clip holds the game's camera.
                const auto save=std::find_if(work.begin(),work.end(),[](const ui::Command& c){return c.action==A::saveEdits;});
                if (save!=work.begin() && save!=work.end()) {
                    pending.assign(std::make_move_iterator(save),std::make_move_iterator(work.end()));
                    work.erase(save,work.end());
                }
                scenePart.swap(sceneWanted);
                forget=std::exchange(sceneUnused,false);
                if (scanRequested!=scanCompleted) {
                    targetScan=scanRequested;
                    forceScan=true;
                }
            }
            auto now=Clock::now();
            std::optional<freecam::camera::Pose> camera;
            std::vector<EditingService::StillEvent> newStills;
            std::optional<ui::Snapshot> copy;
            // This is our own thread. Anything that leaves it ends the game.
            const bool sound=safety::attempt([&] {
            try { library.advance(std::chrono::duration<double>(now-last).count()); }
            catch (const std::exception& e) {
                // A film whose next clip cannot be read is over. It stood still, without a word, and without the editor.
                s.playing=s.film.playing=s.film.waiting=false;
                s.moviePlaying=false;
                s.status=e.what();
            }
            last=library.rebase ? Clock::now() : now;
            library.rebase=false;
            if (forceScan || now>=refresh) {
                try { library.scan(); } catch(const std::exception& e) { s.status=e.what(); }
                refresh=now+2s;
            }
            for (const auto& command : work) {
                try { library.apply(command); }
                catch(const std::exception& e) { s.status=e.what(); }
            }
            if (library.rebase) { last=Clock::now(); library.rebase=false; }
            // Freeing it takes 12 to 38 ms for a full street: here, not in a picture of the game.
            if (const auto track=forget ? library.active_scene_track() : nullptr) track->forget_decoded();
            try { library.after_work(); if (scenePart) library.read_scene(scenePart->first,scenePart->second); }
            catch(const std::exception& e) { s.status=e.what(); }
            try {
                camera=library.camera();
                newStills=library.takeStillEvents();
                s.unsavedEdits=library.unsaved();
                s.playedFrom=s.playheadSeconds;
                s.playedAt=last;
                for (const auto& track : {library.active_scene_track(),s.nextSceneTrack})
                    if (track && std::find(given.begin(),given.end(),track)==given.end()) given.push_back(track);
                copy.emplace(s);
            } catch(const std::exception& e) {
                s.playing=false;
                s.status=e.what();
            }
            });
            if (!sound) safety::disable("the thread that opens and plays clips");
            {
                std::lock_guard lock(mutex);
                if (copy && copy->status.empty() && published) copy->status=std::move(published->status);
                publishedEdits += work.size();
                if (forceScan && targetScan>scanCompleted) scanCompleted=targetScan;
                if (sound && copy) published=std::move(copy);
                for (auto& ev : newStills) stillEvents.push_back(std::move(ev));
                if (sound && copy) {
                    pose=camera;
                    publishedSceneTrack=library.active_scene_track();
                    s.status.clear();
                }
            }
            done.notify_all();
            if (!sound) return;
            given.erase(std::remove_if(given.begin(),given.end(),[](const auto& track){return track.use_count()==1;}),given.end());
        }
    }
};
fs::path default_edit_root() {
    wchar_t location[32768];
    auto count=GetEnvironmentVariableW(L"LOCALAPPDATA",location,_countof(location));
    return count && count<_countof(location) ? fs::path(location)/"ReplayEditor" : fs::path{};
}
EditingService::EditingService(fs::path root):root_(root),worker_(std::make_unique<Worker>(std::move(root))) {}
EditingService::~EditingService()=default;
void EditingService::edit(const ui::Command& command, ui::Snapshot& s) {
    std::lock_guard lock(worker_->mutex);
    if (worker_->pending.size()>=512) { s.status="Editing queue full."; return; }
    worker_->pending.push_back(command);
    ++worker_->queued;
    worker_->signal.notify_one();
}
void EditingService::request_scan() {
    std::lock_guard lock(worker_->mutex);
    ++worker_->scanRequested;
    worker_->signal.notify_one();
}
bool EditingService::refresh_sync(ui::Snapshot& s, unsigned timeoutMs) {
    {
        std::unique_lock lock(worker_->mutex);
        const auto target = ++worker_->scanRequested;
        worker_->signal.notify_one();
        worker_->done.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            return worker_->stopping ||
                (worker_->scanCompleted >= target && worker_->publishedEdits == worker_->queued);
        });
    }
    return snapshot(s);
}
bool EditingService::flush_sync(ui::Snapshot& s, unsigned timeoutMs) {
    {
        std::unique_lock lock(worker_->mutex);
        worker_->done.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            return worker_->stopping || worker_->publishedEdits == worker_->queued;
        });
    }
    return snapshot(s);
}
bool EditingService::snapshot(ui::Snapshot& s) {
    bool current;
    std::optional<ui::Snapshot> update;
    {
        std::lock_guard lock(worker_->mutex);
        update.swap(worker_->published);
        current = worker_->publishedEdits == worker_->queued;
    }
    if (!update) return current;
    auto& m=*update;
    s.projects=std::move(m.projects);
    s.segments=std::move(m.segments);
    s.clips=std::move(m.clips);
    s.markers=std::move(m.markers);
    s.cameraTargets=std::move(m.cameraTargets);
    s.recordedCamera=m.recordedCamera;
    s.cues=std::move(m.cues);
    s.clipWorld=m.clipWorld;
    s.projectAudio=std::move(m.projectAudio);
    s.projectDocument=std::move(m.projectDocument);
    s.splineDefaults=m.splineDefaults;
    s.activeProject=m.activeProject;
    s.activeSegment=m.activeSegment;
    s.activeClip=m.activeClip;
    s.playheadSeconds=m.playheadSeconds;
    s.playedFrom=m.playedFrom;
    s.playedAt=m.playedAt;
    s.playbackPercent=m.playbackPercent;
    s.trimStartSeconds=m.trimStartSeconds;
    s.trimEndSeconds=m.trimEndSeconds;
    s.playing=m.playing;
    s.movies=std::move(m.movies);
    s.activeMovie=m.activeMovie;
    s.moviePlayheadSeconds=m.moviePlayheadSeconds;
    s.moviePlaying=m.moviePlaying;
    s.moviePreview=std::move(m.moviePreview);
    s.canUndo=m.canUndo; // left out, both buttons and keys stayed dead
    s.canRedo=m.canRedo;
    s.unsavedEdits=m.unsavedEdits;
    s.clipHasSceneTrack=m.clipHasSceneTrack;
    s.sceneActors=std::move(m.sceneActors);
    s.film=std::move(m.film);
    s.files=std::move(m.files);
    s.sceneTrack=std::move(m.sceneTrack);
    s.nextSceneTrack=std::move(m.nextSceneTrack);
    s.nextSceneSeconds=m.nextSceneSeconds;
    s.nextMarkers=std::move(m.nextMarkers);
    s.nextSpline=m.nextSpline;
    s.movieHasSound=m.movieHasSound;
    s.flatPicture=std::move(m.flatPicture);
    s.selectedActor=m.selectedActor;
    if (!m.status.empty()) s.status=std::move(m.status);
    return current;
}
std::vector<EditingService::StillEvent> EditingService::take_still_events() {
    std::lock_guard lock(worker_->mutex);
    std::vector<StillEvent> out;
    out.swap(worker_->stillEvents);
    return out;
}
bool EditingService::save_still_sync(ui::Snapshot& s, fx::Grade grade, stills::Result& out,
                                     std::string& error, unsigned timeoutMs) {
    ui::Command cmd{ui::Action::saveStill};
    cmd.exportGrade = grade;
    {
        std::unique_lock lock(worker_->mutex);
        const auto prevCount = worker_->stillEvents.size();
        worker_->pending.push_back(cmd);
        const auto target = ++worker_->queued;
        worker_->signal.notify_one();
        worker_->done.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            return worker_->stopping || worker_->publishedEdits >= target;
        });
        if (worker_->stillEvents.size() > prevCount) {
            auto ev = std::move(worker_->stillEvents.back());
            worker_->stillEvents.pop_back();
            lock.unlock();
            snapshot(s);
            if (ev.ok) {
                out = {std::move(ev.path), ev.width, ev.height};
                error.clear();
                return true;
            }
            error = std::move(ev.error);
            return false;
        }
    }
    snapshot(s);
    error = "Still save timed out.";
    return false;
}
std::optional<freecam::camera::Pose> EditingService::view_pose() {
    std::unique_lock lock(worker_->mutex,std::try_to_lock);
    return lock ? worker_->pose : std::nullopt;
}
void EditingService::forget_scene() {
    std::lock_guard lock(worker_->mutex);
    worker_->sceneUnused=true;
    worker_->signal.notify_one();
}
void EditingService::read_scene(double seconds, double reach) {
    std::unique_lock lock(worker_->mutex,std::try_to_lock);
    if (!lock || worker_->sceneWanted) return; // asked again with the next picture
    worker_->sceneWanted.emplace(seconds,reach);
    worker_->signal.notify_one();
}
std::shared_ptr<const tracks::SceneTrack> EditingService::active_scene_track() {
    std::lock_guard lock(worker_->mutex);
    return worker_->publishedSceneTrack;
}
}
