// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/first_run.hpp"
#include "replay/settings.hpp"
#include <cassert>
#include <chrono>
#include <cmath>
#include <set>
#include <string>
using namespace replay_editor::first_run;

namespace {
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}

int main() {
    // A player who has never seen the editor, step by step.
    Facts f;
    f.host3d = true;
    assert(next_step(f) == Step::loadGame);
    f.canRecord = true;
    assert(next_step(f) == Step::record && rows_done(next_step(f)) == 0);
    f.recording = true;
    assert(next_step(f) == Step::stop);
    f.recording = false; f.saving = true;
    assert(next_step(f) == Step::saving);
    f.saving = false; f.hasClips = true;
    assert(next_step(f) == Step::open && rows_done(next_step(f)) == 1);
    f.clipOpen = f.clip3d = true;
    assert(next_step(f) == Step::enter && rows_done(next_step(f)) == 2);
    f.in3d = f.loading3d = true;
    assert(next_step(f) == Step::loading);
    f.loading3d = false;
    assert(next_step(f) == Step::firstKey && rows_done(next_step(f)) == 3);
    f.cameraKeys = 1;
    assert(next_step(f) == Step::secondKey);
    f.cameraKeys = 2;
    assert(next_step(f) == Step::play && rows_done(next_step(f)) == 4);
    f.played = true;
    assert(next_step(f) == Step::exportVideo && rows_done(next_step(f)) == 5);
    f.in3d = false; // back in the editor's window the step stays
    assert(next_step(f) == Step::exportVideo);
    f.exporting = true;
    assert(next_step(f) == Step::exporting);
    f.exporting = false; f.exported = true;
    assert(next_step(f) == Step::done && rows_done(next_step(f)) == row_count);
    f.recording = true; // a new recording starts over
    assert(next_step(f) == Step::stop);

    // Undoing a key goes one step back.
    f = {}; f.canRecord = f.hasClips = f.clipOpen = f.clip3d = f.host3d = f.in3d = true; f.cameraKeys = 1; f.played = true;
    assert(next_step(f) == Step::secondKey);
    // Neither an old host nor a clip without its 3D part leads into a dead end.
    f.host3d = false;
    assert(next_step(f) == Step::flat);
    f.host3d = true; f.clip3d = false;
    assert(next_step(f) == Step::flat);

    // Every step has a line for both situations, and no name stays unfilled.
    replay::input::Bindings keys = replay::input::default_bindings;
    for (int i = 0; i <= static_cast<int>(Step::done); ++i) {
        for (bool open : {false, true}) {
            const auto text = line(static_cast<Step>(i), open);
            assert(text.key && text.english && *text.english);
            for (auto device : {Device::keyboard, Device::pad}) {
                const auto shown = fill(text.english, device, keys);
                assert(!shown.empty() && shown.find('{') == std::string::npos);
            }
        }
    }
    // The keys shown are those in use, on the device in use.
    assert(fill("{record}/{open}/{save}/{fly}", Device::keyboard, keys) == "F4/F2/Shift+F4/Ctrl+F2");
    assert(fill("{record}/{open}/{key}", Device::pad, keys) == "View + X/View + Y/A");
    keys[2].vk = 'R'; keys[2].modifiers = 6;
    assert(fill("{record}", Device::keyboard, keys) == "Ctrl+Alt+R");
    keys[2].vk = keys[2].modifiers = 0;
    assert(fill("{record}", Device::keyboard, keys) == "-");
    assert(chord_name({replay::input::Command::stop, 0x2d, 0, true, true}) == "Insert");

    // None of the default keys is one of the host's own.
    std::set<unsigned> used;
    for (const auto& b : replay::input::default_bindings) {
        assert(used.insert(b.vk | b.modifiers << 8).second);
        if (b.editor_only || b.modifiers) continue;
        assert(b.vk == 0x71 || b.vk == 0x73);
    }

    // The log's wording never reaches the player for the common refusals.
    for (const char* status : {"Recording requires a verified local session.", "3D Replay requires a verified local session.",
             "Host refused clock pause.", "3D Replay unavailable: clip has no ETRK v2 scene track (falling back to picture playback).",
             "Export requires a verified local session and host submission notifications.", "3D Replay lease lost; falling back to picture playback.",
             "Clip has no 3D scene track (ETRK v2); using picture playback."}) {
        const auto text = plain_status(status);
        assert(text.key);
        const std::string plain = text.english;
        for (const char* term : {"session", "host", "Host", "ETRK", "lease", "track", "verified"}) assert(!has(plain, term));
    }
    assert(!plain_status("Something new.").key && !plain_status("").key);
    // The end of a film: plain, with the name of what was kept, and nothing of what only the log needs.
    const Label english = [](const char*, const char* text) { return text; };
    const auto full = spoken("Drive D: is almost full, so the export ended early. The first 0:12 min were kept as \"Trip_unfinished.mp4\".", english);
    assert(has(full, "room on the drive") && has(full, "Trip_unfinished.mp4") && !has(full, "0:12"));
    assert(has(spoken("FFmpeg, the program that writes the film, is not installed. (x)", english), "launcher"));
    const auto other = spoken("Export complete. This PC could not encode with NVIDIA AV1. The film was made with H.264 on the processor.", english);
    assert(has(other, "ready") && has(other, "H.264 on the processor") && !has(other, "NVIDIA"));
    assert(has(spoken("Export complete. Warning: Selected range has picture gaps (64.0% covered; missing intervals render black).", english), "black"));
    assert(has(spoken("3 cuts were moved to the beat.", english), "3") && spoken("Frozen free camera active.", english).empty());
    assert(spoken("Something new.", english) == "Something new." && spoken("", english).empty());

    // File names as times, everything else as it is.
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() / 100;
    const auto title = clip_title("Clip-" + std::to_string(ticks) + "-1234-0.vclip");
    assert(!has(title, "Clip") && has(title, ":") && title.size() < 20);
    assert(clip_title("Zebra") == "Zebra" && clip_title("My jump.vclip") == "My jump");
    assert(clip_title("Clip-latest.vclip") == "Clip-latest" && clip_title("Clip-12.vclip") == "Clip-12");
    assert(clip_title("Clip-99999999999999999999999-1-0.vclip") == "Clip-99999999999999999999999-1-0");
    assert(clip_title("").empty() && clip_title("apple##raw") == "apple##raw");

    assert(without_group("Export video ({key_export})") == "Export video" && without_group("Shake") == "Shake");
    assert(without_group("\xE6\x8F\xBA\xE3\x82\x8C\xEF\xBC\x88{summary}\xEF\xBC\x89") == "\xE6\x8F\xBA\xE3\x82\x8C");
    assert(without_group("{n} clips") == "{n} clips");

    assert(step_time(3, 1, 0, 10) == 4 && step_time(9.5, 1, 0, 10) == 10 && step_time(.5, -5, .25, 10) == .25);
    assert(step_time(NAN, 1, 2, 10) == 2 && step_time(1, 1, 3, 2) == 3);

    using replay::settings::choose_language;
    assert(choose_language("de-AT") == "de" && choose_language("en-GB") == "en" && choose_language("nl-NL") == "en");
    assert(choose_language("pt-PT") == "pt-BR" && choose_language("es-ES") == "es" && choose_language("es-AR") == "es-MX");
    assert(choose_language("zh-Hant-HK") == "zh-TW" && choose_language("zh-CN") == "zh-CN" && choose_language("") == "en");
    replay::settings::Values a, b;
    assert(a.exportPreset == 1 && a.fps == 60 && a.codec == 0 && !a.guideDone && same(a, b));
    b.bindings[3].vk = 0x74;
    assert(!same(a, b));
    b = a; b.guideDone = true;
    assert(!same(a, b));
}
