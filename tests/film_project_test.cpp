// SPDX-License-Identifier: GPL-3.0-only
// The project as one film: lengths with slow motion, transitions that go along with a trim,
// notes kept in the file, the beat of made-up music, and cuts that land on it.
#include "controller/film.hpp"
#include "replay/marker_format.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>

using namespace replay;
namespace ui = replay_editor::ui;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string(#expr) + " line " + std::to_string(__LINE__)); } while (false)

static format::ProjectClip clip(const char* file, uint64_t raw, uint64_t in, uint64_t out) { return {file, raw, in, out, {}}; }

// Drum machine: a low drum on one and three, a clap on two and four, a hat on every eighth, and noise under it.
static audio::Clip drums(double bpm, double seconds, double first, unsigned barOffset, bool noise = true) {
    audio::Clip c;
    const size_t frames = size_t(seconds * audio::rate);
    std::vector<float> x(frames, 0.f);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> white(-1.f, 1.f);
    const double beat = 60 / bpm;
    for (int i = 0; first + i * beat < seconds; ++i) {
        const auto at = size_t((first + i * beat) * audio::rate);
        const unsigned place = (unsigned(i) + 4 - barOffset) % 4;
        for (size_t k = 0; k < 9600 && at + k < frames; ++k) {
            const double t = double(k) / audio::rate;
            if (place == 0 || place == 2) x[at + k] += float((place ? .45 : .8) * std::exp(-t * 18) * std::sin(2 * 3.14159265 * (55 + 60 * std::exp(-t * 40)) * t));
            else x[at + k] += float(.35 * std::exp(-t * 30)) * white(random);
        }
        for (int half = 0; half < 2; ++half) {
            const auto hat = at + size_t(half * beat / 2 * audio::rate);
            for (size_t k = 0; k < 1500 && hat + k < frames; ++k) x[hat + k] += float(.12 * std::exp(-double(k) / 300)) * white(random);
        }
    }
    c.stereo.resize(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float v = std::clamp(x[i] + (noise ? .01f * white(random) : 0.f), -1.f, 1.f);
        c.stereo[i * 2] = c.stereo[i * 2 + 1] = int16_t(v * 30000);
    }
    return c;
}

int main() try {
    std::string error;
    // ---- lengths
    format::Project p{"Trailer", {clip("a.vclip", 10000, 1000, 5000), clip("b.vclip", 8000, 0, 3000), clip("c.vclip", 6000, 500, 2500)}};
    ui::Marker slow{};
    slow.seconds = 0; slow.speedPercent = 50;
    std::vector<std::vector<ui::Marker>> markers(3);
    markers[1] = {slow};
    auto cuts = film::layout(p, markers);
    CHECK(cuts[0].start == 0 && std::abs(cuts[0].length - 4) < 1e-9);
    CHECK(std::abs(cuts[1].length - 6) < .01 && std::abs(cuts[2].start - 10) < .01);
    CHECK(film::cut_at(cuts, 0) == 0 && film::cut_at(cuts, 4.0) == 1 && film::cut_at(cuts, 99) == 2);
    // Trim by film seconds: slow motion counted, the recording is the limit.
    CHECK(film::end_for(p.clips[0], cuts[0], 2.5) == 3500);
    CHECK(film::end_for(p.clips[0], cuts[0], 100) == 10000);
    CHECK(std::llabs(int64_t(film::end_for(p.clips[1], cuts[1], 4)) - 2000) <= 2);
    CHECK(std::llabs(int64_t(film::begin_for(p.clips[0], cuts[0], 1.5)) - 3500) <= 1);
    CHECK(film::begin_for(p.clips[0], cuts[0], 100) == 0);
    CHECK(std::llabs(int64_t(film::begin_for(p.clips[1], cuts[1], 2)) - 2000) <= 3);

    // ---- transitions
    std::vector<std::vector<format::Cue>> cues(3);
    cues[0].push_back({format::CueKind::title, 1200, 4900, "Hello", {}});
    for (int kind = 0; kind < film::join_count; ++kind) {
        film::set_join(p, cues, 1, film::Join(kind), 1.);
        const auto now = film::join_at(p, cues, 1);
        CHECK(now.kind == film::Join(kind));
        CHECK(kind == 0 || std::abs(now.seconds - 1.) < .01);
        for (const auto& c : cues) format::validate_cues(c);
    }
    film::set_join(p, cues, 0, film::Join::black, .5);
    film::set_join(p, cues, 3, film::Join::black, 1.5);
    CHECK(film::join_at(p, cues, 0).kind == film::Join::black && film::join_at(p, cues, 3).kind == film::Join::black);
    CHECK(cues[2].back().kind == format::CueKind::toBlack && cues[2].back().end_ms == 2500);
    // They go along with the ends, the title stays with its picture.
    film::set_join(p, cues, 1, film::Join::black, 1.);
    film::move_ends(cues[0], 1000, 5000, 1300, 4000);
    p.clips[0].in_ms = 1300; p.clips[0].out_ms = 4000;
    CHECK(film::join_at(p, cues, 1).kind == film::Join::black && film::join_at(p, cues, 0).kind == film::Join::black);
    CHECK(cues[0].front().kind == format::CueKind::title && cues[0].front().begin_ms == 1200);
    format::validate_cues(cues[0]);
    // A very short clip: both of its ends still fit.
    film::move_ends(cues[0], 1300, 4000, 1300, 1400);
    format::validate_cues(cues[0]);

    // ---- notes, and the file that holds them
    film::Notes notes;
    notes.marks = {250, 1500};
    notes.beats.push_back({"C:\\Music\\\xc3\xa4.mp3", -35, 2});
    film::write_notes(p, notes);
    format::Bytes bytes;
    CHECK(format::encode(p, bytes, error));
    format::Project back;
    CHECK(format::decode(bytes, back, error));
    const auto read = film::read_notes(back);
    CHECK(read.marks == notes.marks && read.beats.size() == 1 && read.beats[0].shift_ms == -35 && read.beats[0].tempo == 2 &&
          read.beats[0].file == notes.beats[0].file);
    back.tracks[0].payload.resize(back.tracks[0].payload.size() - 3);
    CHECK(film::read_notes(back).empty());
    film::write_notes(p, {});
    CHECK(p.tracks.empty() && format::encode(p, bytes, error) && bytes[4] == 1); // old files stay old files

    // ---- the beat
    double worst = 0;
    for (const auto& [bpm, first, bar] : {std::tuple{120., .5, 0u}, {93., .21, 2u}, {140., .1, 1u}, {76.5, .9, 3u}, {174., .3, 0u}}) {
        const auto song = drums(bpm, 40, first, bar);
        const auto grid = audio::find_beats(song);
        const double factor = grid.bpm / bpm;
        const bool octave = std::abs(factor - 1) < .01 || std::abs(factor - .5) < .005 || std::abs(factor - 2) < .02;
        double off = 0;
        size_t counted = 0;
        for (float t : grid.beats) {
            if (t < 1 || t > 39) continue;
            const double k = (t - first) / (60 / bpm / (factor > 1.5 ? 2 : 1));
            off = std::max(off, std::abs(k - std::round(k)) * 60 / bpm);
            ++counted;
        }
        std::printf("beat %.1f: found %.2f, strength %.2f, %zu beats, worst %.1f ms, bar %u\n", bpm, grid.bpm, grid.strength, counted, off * 1000, grid.bar);
        CHECK(octave && counted > 20);
        worst = std::max(worst, off);
        if (std::abs(factor - 1) < .01) {
            const double k = (grid.beats[grid.bar] - first) / (60 / bpm);
            CHECK((int(std::lround(k)) % 4 + 8 - int(bar)) % 4 == 0);
        }
    }
    CHECK(worst < .02); // less than one picture at 50 a second
    {
        audio::Clip hush;
        hush.stereo.assign(audio::rate * 2 * 10, 0);
        CHECK(audio::find_beats(hush).beats.empty());
        std::mt19937 random(3);
        for (auto& v : hush.stereo) v = int16_t(int(random() % 6000) - 3000);
        const auto rain = audio::find_beats(hush);
        std::printf("rain: strength %.3f\n", rain.strength);
        CHECK(rain.beats.empty());
    }
    CHECK(audio::waveform(drums(120, 2, 0, 0)).peaks.size() == 100);

    // ---- cuts on the beat
    const auto grid = audio::find_beats(drums(120, 60, .5, 0));
    format::Project t{"T", {clip("a.vclip", 20000, 2000, 5300), clip("b.vclip", 9000, 0, 2140), clip("c.vclip", 2300, 0, 2200), clip("d.vclip", 30000, 0, 4333)}};
    cuts = film::layout(t, {});
    std::vector<film::Beat> beats;
    film::add_beats(beats, {"C:\\a.mp3", 0, 0, 60000, 0, 0, 100}, grid, {});
    film::in_order(beats);
    const auto ends = film::ends_on_beats(t, cuts, beats, false);
    for (size_t i = 0; i < ends.size(); ++i) { CHECK(ends[i]); t.clips[i].out_ms = ends[i]; CHECK(ends[i] <= t.clips[i].raw_duration_ms); }
    cuts = film::layout(t, {});
    for (const auto& c : cuts) {
        double closest = 1;
        for (const auto& b : beats) closest = std::min(closest, std::abs(b.seconds - (c.start + c.length)));
        CHECK(closest < .0015);
    }
    CHECK(std::abs(cuts[0].length - 3.5) < .02 || std::abs(cuts[0].length - 3.) < .02);
    std::vector<film::Beat> half;
    film::add_beats(half, {"C:\\a.mp3", 1000, 5000, 10000, 0, 0, 100}, grid, {{}, 0, 1});
    CHECK(!half.empty() && half.front().seconds >= 1 && half.back().seconds <= 11 && half.size() <= 11);
    std::puts("film_project_test passed");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "film_project_test: %s\n", e.what());
    return 1;
}
