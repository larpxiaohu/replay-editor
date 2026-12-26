// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// A project seen as one film: where each clip lies in it, what joins two clips, how a cut
// moves when it is dragged, and which moments of the music it may snap to.
#include "export_timing.hpp"
#include "replay/beats.hpp"
#include "replay/clip_format.hpp"
#include "replay/overlay_track.hpp"
#include "replay/projects.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace replay::film {
using controller::ExportTiming;
inline constexpr double shortest_clip = .1; // seconds of the film

struct Cut {
    ExportTiming timing;
    double start{}, length{}; // seconds of the film
};

inline double raw_seconds(const format::ProjectClip& c) { return c.raw_duration_ms * .001; }

inline std::vector<Cut> layout(const format::Project& project,
                               const std::vector<std::vector<replay_editor::ui::Marker>>& markers) {
    std::vector<Cut> cuts;
    cuts.reserve(project.clips.size());
    double at = 0;
    for (size_t i = 0; i < project.clips.size(); ++i) {
        const auto& c = project.clips[i];
        Cut cut;
        cut.timing = {c.in_ms * .001, c.out_ms * .001, 1, i < markers.size() ? markers[i] : std::vector<replay_editor::ui::Marker>{}};
        // Markers that leave the speed alone need no map.
        if (std::abs(cut.timing.duration() - (cut.timing.end - cut.timing.start)) < 1e-9) cut.timing.markers.clear();
        cut.start = at;
        cut.length = std::max(0., cut.timing.duration());
        at += cut.length;
        cuts.push_back(std::move(cut));
    }
    return cuts;
}
inline double length(const std::vector<Cut>& cuts) { return cuts.empty() ? 0 : cuts.back().start + cuts.back().length; }
inline size_t cut_at(const std::vector<Cut>& cuts, double film) {
    for (size_t i = 0; i + 1 < cuts.size(); ++i)
        if (film < cuts[i].start + cuts[i].length - 1e-6) return i;
    return cuts.empty() ? 0 : cuts.size() - 1;
}

// New end of a clip so that it lasts `wanted` seconds of the film. Never past the recording.
inline uint64_t end_for(const format::ProjectClip& c, const Cut& cut, double wanted) {
    ExportTiming open = cut.timing;
    open.end = raw_seconds(c);
    const double source = open.source(std::max(shortest_clip, wanted));
    return std::clamp<uint64_t>(uint64_t(std::llround(source * 1000)), c.in_ms + 34, c.raw_duration_ms);
}
// New beginning so that it lasts `wanted` seconds and still ends at the same picture.
inline uint64_t begin_for(const format::ProjectClip& c, const Cut& cut, double wanted) {
    ExportTiming open = cut.timing;
    double low = 0, high = cut.timing.end;
    for (int i = 0; i < 48; ++i) {
        open.start = (low + high) / 2;
        (open.duration() > wanted ? low : high) = open.start;
    }
    const uint64_t last = c.out_ms > 34 ? c.out_ms - 34 : 0;
    return std::min<uint64_t>(uint64_t(std::llround(high * 1000)), last);
}

// What stands between two clips. Kept as overlay cues at their ends, so the preview, the
// picture export and the 3D export show it without knowing about it.
enum class Join { cut = 0, black, white, dissolve, wipeLeft, wipeRight, wipeUp, wipeDown, iris };
inline constexpr int join_count = 9;

inline bool is_leaving(format::CueKind k) {
    using K = format::CueKind;
    return k == K::toBlack || k == K::toWhite || k == K::dissolve || k == K::irisOut;
}
inline bool is_entering(format::CueKind k) {
    using K = format::CueKind;
    return k == K::fromBlack || k == K::fromWhite || k == K::wipeLeft || k == K::wipeRight ||
        k == K::wipeUp || k == K::wipeDown || k == K::irisIn;
}
inline bool leaves_here(const format::Cue& c, uint64_t out) {
    return is_leaving(c.kind) && c.end_ms + 2 >= out && c.end_ms <= out + 2;
}
inline bool enters_here(const format::Cue& c, uint64_t in) {
    return is_entering(c.kind) && c.begin_ms + 2 >= in && c.begin_ms <= in + 2;
}

struct JoinView { Join kind{Join::cut}; double seconds{}; };
// `after` 0: how the film begins. `after` clips.size(): how it ends. Else what follows clip after-1.
inline JoinView join_at(const format::Project& p, const std::vector<std::vector<format::Cue>>& cues, size_t after) {
    using K = format::CueKind;
    JoinView v;
    if (after > 0 && after <= p.clips.size())
        for (const auto& c : cues[after - 1]) if (leaves_here(c, p.clips[after - 1].out_ms)) {
            v.seconds += (c.end_ms - c.begin_ms) * .001;
            v.kind = c.kind == K::toWhite ? Join::white : c.kind == K::dissolve ? Join::dissolve
                : c.kind == K::irisOut ? Join::iris : Join::black;
        }
    if (after < p.clips.size())
        for (const auto& c : cues[after]) if (enters_here(c, p.clips[after].in_ms)) {
            v.seconds += (c.end_ms - c.begin_ms) * .001;
            if (v.kind == Join::cut)
                v.kind = c.kind == K::fromWhite ? Join::white : c.kind == K::fromBlack ? Join::black
                    : c.kind == K::wipeLeft ? Join::wipeLeft : c.kind == K::wipeRight ? Join::wipeRight
                    : c.kind == K::wipeUp ? Join::wipeUp : c.kind == K::wipeDown ? Join::wipeDown : Join::iris;
        }
    return v;
}
// Transitions of one clip never overlap: the newer one takes the room.
inline void put(std::vector<format::Cue>& cues, format::Cue cue) {
    cues.erase(std::remove_if(cues.begin(), cues.end(), [&](const format::Cue& c) {
        return c.kind != format::CueKind::title && c.begin_ms < cue.end_ms && c.end_ms > cue.begin_ms;
    }), cues.end());
    cues.push_back(std::move(cue));
}
inline void set_join(const format::Project& p, std::vector<std::vector<format::Cue>>& cues, size_t after, Join kind, double seconds) {
    using K = format::CueKind;
    auto* leaving = after > 0 && after <= p.clips.size() ? &p.clips[after - 1] : nullptr;
    auto* entering = after < p.clips.size() ? &p.clips[after] : nullptr;
    if (leaving) {
        auto& c = cues[after - 1];
        c.erase(std::remove_if(c.begin(), c.end(), [&](const auto& x) { return leaves_here(x, leaving->out_ms); }), c.end());
    }
    if (entering) {
        auto& c = cues[after];
        c.erase(std::remove_if(c.begin(), c.end(), [&](const auto& x) { return enters_here(x, entering->in_ms); }), c.end());
    }
    if (kind == Join::cut) return;
    seconds = std::clamp(seconds, .1, 10.);
    const bool both = (kind == Join::black || kind == Join::white || kind == Join::iris) && leaving && entering;
    const auto ms = [&](const format::ProjectClip& c) {
        // At most half of the clip, so that its two ends keep apart.
        return uint32_t(std::clamp<double>(std::llround(seconds * (both ? 500 : 1000)), 34, std::max<double>(34, double(c.out_ms - c.in_ms) / 2)));
    };
    if (leaving && (both || kind == Join::dissolve || !entering)) {
        const auto k = kind == Join::white ? K::toWhite : kind == Join::iris ? K::irisOut
            : kind == Join::dissolve && entering ? K::dissolve : K::toBlack;
        put(cues[after - 1], {k, uint32_t(leaving->out_ms - ms(*leaving)), uint32_t(leaving->out_ms), {}, {}});
    }
    if (entering && kind != Join::dissolve) {
        const auto k = kind == Join::black ? K::fromBlack : kind == Join::white ? K::fromWhite
            : kind == Join::wipeLeft ? K::wipeLeft : kind == Join::wipeRight ? K::wipeRight
            : kind == Join::wipeUp ? K::wipeUp : kind == Join::wipeDown ? K::wipeDown : K::irisIn;
        put(cues[after], {k, uint32_t(entering->in_ms), uint32_t(entering->in_ms + ms(*entering)), {}, {}});
    }
}
// The transitions at the ends of a clip go along when its ends move.
inline void move_ends(std::vector<format::Cue>& cues, uint64_t oldIn, uint64_t oldOut, uint64_t in, uint64_t out) {
    const uint64_t room = (out - in) / 2;
    std::vector<format::Cue> moved, kept;
    for (auto c : cues) {
        const uint64_t length = std::min<uint64_t>(c.end_ms - c.begin_ms, std::max<uint64_t>(1, room));
        if (leaves_here(c, oldOut)) {
            c.end_ms = uint32_t(out); c.begin_ms = uint32_t(out - length); moved.push_back(std::move(c));
        } else if (enters_here(c, oldIn)) {
            c.begin_ms = uint32_t(in); c.end_ms = uint32_t(in + length); moved.push_back(std::move(c));
        } else kept.push_back(std::move(c));
    }
    for (auto& c : moved) put(kept, std::move(c));
    cues.swap(kept);
}

// The player's own marks and what they changed about the beat, kept in the project.
inline constexpr auto film_tag = format::fourcc('F','I','L','M');
struct BeatChoice {
    std::string file;
    int32_t shift_ms{};
    uint32_t tempo{};  // 0 as found, 1 every second beat, 2 twice as many
};
struct Notes {
    std::vector<uint32_t> marks; // milliseconds of the film, rising
    std::vector<BeatChoice> beats;
    bool empty() const { return marks.empty() && beats.empty(); }
};
inline Notes read_notes(const format::Project& p) {
    Notes notes;
    for (const auto& t : p.tracks) if (t.tag == film_tag && t.version == 1) {
        size_t pos = 0;
        bool good = true;
        const auto get = [&]() -> uint32_t {
            if (t.payload.size() - pos < 4) { good = false; pos = t.payload.size(); return 0; }
            uint32_t v = 0;
            for (unsigned i = 0; i < 4; ++i) v |= uint32_t(t.payload[pos++]) << (8 * i);
            return v;
        };
        for (auto n = std::min(get(), 512u); n-- && good;) notes.marks.push_back(get());
        for (auto n = std::min(get(), 16u); n-- && good;) {
            const auto size = get();
            if (size > t.payload.size() - pos) { good = false; break; }
            BeatChoice b;
            b.file.assign(t.payload.begin() + pos, t.payload.begin() + pos + size);
            pos += size;
            b.shift_ms = std::clamp(int32_t(get()), -5000, 5000);
            b.tempo = std::min(get(), 2u);
            if (good) notes.beats.push_back(std::move(b));
        }
        if (!good) return {};
        std::sort(notes.marks.begin(), notes.marks.end());
    }
    return notes;
}
inline void write_notes(format::Project& p, const Notes& notes) {
    p.tracks.erase(std::remove_if(p.tracks.begin(), p.tracks.end(), [](const auto& t) { return t.tag == film_tag; }), p.tracks.end());
    if (notes.empty()) return;
    format::Track t{film_tag, 1, {}};
    const auto put32 = [&](uint32_t v) { for (unsigned i = 0; i < 4; ++i) t.payload.push_back(uint8_t(v >> (8 * i))); };
    put32(uint32_t(notes.marks.size()));
    for (auto m : notes.marks) put32(m);
    put32(uint32_t(notes.beats.size()));
    for (const auto& b : notes.beats) {
        put32(uint32_t(b.file.size()));
        t.payload.insert(t.payload.end(), b.file.begin(), b.file.end());
        put32(uint32_t(b.shift_ms));
        put32(b.tempo);
    }
    p.tracks.push_back(std::move(t));
}

struct Beat { double seconds; bool bar; };
// The beats of one piece of music as they fall in the film.
inline void add_beats(std::vector<Beat>& out, const format::MusicTrack& music, const audio::BeatGrid& grid, const BeatChoice& choice) {
    if (grid.beats.empty()) return;
    const double first = music.source_ms * .001, last = first + music.duration_ms * .001, to = music.start_ms * .001 - first;
    const auto add = [&](double t, bool bar) {
        if (t >= first - 1e-6 && t <= last + 1e-6) out.push_back({t + to, bar});
    };
    for (size_t i = 0; i < grid.beats.size(); ++i) {
        const double t = grid.beats[i] + choice.shift_ms * .001;
        const size_t place = i + 4 - grid.bar % 4;
        if (choice.tempo == 1) { if (place % 2 == 0) add(t, place % 8 == 0); continue; }
        add(t, place % 4 == 0);
        if (choice.tempo == 2 && i + 1 < grid.beats.size()) add(t + (grid.beats[i + 1] - grid.beats[i]) / 2, false);
    }
}
inline void in_order(std::vector<Beat>& beats) {
    std::sort(beats.begin(), beats.end(), [](const Beat& a, const Beat& b) { return a.seconds < b.seconds; });
}

// Move every cut of the film to the beat nearest to it, from the first clip to the last. A clip
// that has too little recording left ends on an earlier beat. Returns the new ends, 0 where a
// clip stays as it is.
inline std::vector<uint64_t> ends_on_beats(const format::Project& p, const std::vector<Cut>& cuts,
                                           const std::vector<Beat>& beats, bool bars) {
    std::vector<uint64_t> ends(cuts.size(), 0);
    double at = 0;
    for (size_t i = 0; i < cuts.size(); ++i) {
        ExportTiming open = cuts[i].timing;
        open.end = raw_seconds(p.clips[i]);
        const double most = open.duration(), natural = at + cuts[i].length;
        const Beat* best = nullptr;
        for (const auto& b : beats) {
            if (bars && !b.bar) continue;
            if (b.seconds < at + .25 || b.seconds > at + most + .0005) continue;
            if (!best || std::abs(b.seconds - natural) < std::abs(best->seconds - natural)) best = &b;
        }
        if (!best) { at = natural; continue; }
        ends[i] = end_for(p.clips[i], cuts[i], best->seconds - at);
        ExportTiming now = cuts[i].timing;
        now.end = ends[i] * .001;
        at += now.duration(); // whole milliseconds: what is left over goes into the next clip
    }
    return ends;
}
}
