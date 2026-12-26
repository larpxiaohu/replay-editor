// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/first_run.hpp"
#include "replay_editor/i18n.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace replay_editor::first_run {

Step next_step(const Facts& f) noexcept {
    if (f.exporting) return Step::exporting;
    if (f.recording) return Step::stop;
    if (f.saving) return Step::saving;
    if (f.exported) return Step::done;
    if (!f.clipOpen) {
        if (f.hasClips) return Step::open;
        return f.canRecord ? Step::record : Step::loadGame;
    }
    if (!f.clip3d || !f.host3d) return Step::flat;
    if (f.cameraKeys >= 2) return f.played ? Step::exportVideo : Step::play;
    if (!f.in3d) return Step::enter;
    if (f.loading3d) return Step::loading;
    return f.cameraKeys ? Step::secondKey : Step::firstKey;
}

Text row(std::size_t index) noexcept {
    static constexpr Text rows[row_count] = {
        {"guide.row.record", "Record a moment of play"},
        {"guide.row.open", "Open the clip"},
        {"guide.row.fly", "Go into the clip and fly the camera"},
        {"guide.row.keys", "Set two camera keys at two moments"},
        {"guide.row.play", "Play your shot"},
        {"guide.row.export", "Export the video"},
    };
    return rows[std::min(index, row_count - 1)];
}

std::size_t rows_done(Step step) noexcept {
    switch (step) {
    case Step::loadGame: case Step::record: case Step::stop: case Step::saving: return 0;
    case Step::open: return 1;
    case Step::enter: case Step::loading: return 2;
    case Step::firstKey: case Step::secondKey: return 3;
    case Step::play: return 4;
    case Step::flat: case Step::exportVideo: case Step::exporting: return 5;
    case Step::done: break;
    }
    return row_count;
}

Text line(Step step, bool editorOpen) noexcept {
    constexpr Text enter{"now.enter", "Choose Fly the camera to go into the clip."};
    switch (step) {
    case Step::loadGame: return {"now.load", "Load a story save first. Then you can record."};
    case Step::record: return {"now.record", "Press {record} and play. Press it again to stop."};
    case Step::stop: return {"now.stop", "Recording. {record} stops and saves the clip."};
    case Step::saving: return {"now.saving", "Saving the clip..."};
    case Step::open:
        return editorOpen ? Text{"now.open", "Open your clip. The newest one is on top."}
                          : Text{"now.open_editor", "Your clip is saved. {open} opens the editor."};
    case Step::flat:
        return {"now.flat", "This clip has only its picture: play it, trim it, then choose Export video."};
    case Step::enter: return enter;
    case Step::loading: return {"now.loading", "Placing the people and cars of the clip..."};
    case Step::firstKey:
        return editorOpen ? enter
                          : Text{"now.first_key", "Fly to where the shot begins, then press {key}."};
    case Step::secondKey:
        return editorOpen ? enter
                          : Text{"now.second_key", "Go on in time with {time}, fly to the next place, press {key}."};
    case Step::play:
        return editorOpen ? Text{"now.play_editor", "Choose Play to see your shot."}
                          : Text{"now.play", "{play} plays your shot. {key} sets more camera keys."};
    case Step::exportVideo:
        return editorOpen ? Text{"now.export_editor", "Happy with it? Choose Export video."}
                          : Text{"now.export", "Happy with it? {back} goes back to the editor. Choose Export video there."};
    case Step::exporting:
        return {"now.exporting", "Writing the video. Keep the game window in front until it is done."};
    case Step::done: break;
    }
    return {"now.done", "Your video is ready. You find it under Finished Movies."};
}

std::string chord_name(const replay::input::Binding& chord) {
    if (!chord.vk) return "-";
    std::string out;
    if (chord.modifiers & 2u) out += "Ctrl+";
    if (chord.modifiers & 1u) out += "Shift+";
    if (chord.modifiers & 4u) out += "Alt+";
    if (chord.modifiers & 8u) out += "Win+";
    const unsigned vk = chord.vk;
    if (vk >= 0x70 && vk <= 0x87) return out + "F" + std::to_string(vk - 0x6F);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return out + static_cast<char>(vk);
    if (vk >= 0x60 && vk <= 0x69) return out + "Num " + std::to_string(vk - 0x60);
    static constexpr struct { unsigned vk; const char* name; } names[] = {
        {0x08, "Backspace"}, {0x09, "Tab"}, {0x0d, "Enter"}, {0x13, "Pause"}, {0x14, "Caps Lock"},
        {0x1b, "Esc"}, {0x20, "Space"}, {0x21, "Page Up"}, {0x22, "Page Down"}, {0x23, "End"},
        {0x24, "Home"}, {0x25, "Left"}, {0x26, "Up"}, {0x27, "Right"}, {0x28, "Down"},
        {0x2c, "Print"}, {0x2d, "Insert"}, {0x2e, "Delete"}, {0x6a, "Num *"}, {0x6b, "Num +"},
        {0x6d, "Num -"}, {0x6e, "Num ."}, {0x6f, "Num /"}, {0x91, "Scroll Lock"}, {0xba, ";"},
        {0xbb, "="}, {0xbc, ","}, {0xbd, "-"}, {0xbe, "."}, {0xbf, "/"}, {0xc0, "`"},
        {0xdb, "["}, {0xdc, "\\"}, {0xdd, "]"}, {0xde, "'"},
    };
    for (const auto& known : names)
        if (known.vk == vk) return out + known.name;
    char code[16];
    std::snprintf(code, sizeof(code), "(%02X)", vk);
    return out + code;
}

std::string fill(const char* text, Device device, const replay::input::Bindings& bindings) {
    using replay::input::Command;
    const auto key = [&](Command command) -> std::string {
        for (const auto& binding : bindings)
            if (binding.command == command) return chord_name(binding);
        return "-";
    };
    const bool pad = device == Device::pad;
    return replay::i18n::Format(text, {
        {"record", pad ? "View + X" : key(Command::toggle_recording)},
        {"open", pad ? "View + Y" : key(Command::toggle_editor)},
        {"save", key(Command::save_buffer)},
        {"fly", key(Command::toggle_freecam)},
        {"key", pad ? "A" : "M"},
        {"undo", pad ? "B" : "Ctrl+Z"},
        {"time", pad ? "D-pad <- ->" : "<- ->"},
        {"play", pad ? "X" : "V"},
        {"back", pad ? "View" : key(Command::toggle_editor)},
        {"still", pad ? "Y" : key(Command::save_still)},
        {"export", key(Command::export_project)},
        {"help", key(Command::toggle_help)},
    });
}

namespace {
constexpr Text load_first{"say.load_first", "Load a story save first. Recording works in story mode only."};
constexpr Text other_save{"say.other_save", "Another save was loaded, so this recording ended."};
constexpr Text nothing{"say.nothing_recorded", "Nothing is recorded yet. Play for a few seconds first."};
constexpr Text save_failed{"say.save_failed", "The clip could not be saved. Is there room on the disk?"};
constexpr Text not_now{"say.not_now", "That does not work here (a menu, a cutscene or loading). Go back to play and try again."};
constexpr Text no_3d_here{"say.no_3d_here", "This version of the game layer can only play the picture of a clip."};
constexpr Text no_3d_clip{"say.no_3d_clip", "This clip has only its picture. Record a new one to move the camera in it."};
constexpr Text missing{"say.people_missing", "The people and cars of this clip could not be placed. Its picture still plays."};
constexpr Text busy{"say.export_busy", "A video is being written already."};
constexpr Text again{"say.again", "Not ready yet. Press it once more."};
constexpr struct { std::string_view begins; Text text; } plain[] = {
    {"Recording requires a verified local session", load_first},
    {"3D Replay requires a verified local session", load_first},
    {"Export requires a verified local session", load_first},
    {"Entity capture unavailable", not_now},
    {"Local recording session changed", other_save},
    {"Clip discarded after session change", other_save},
    {"No recorded frames", nothing},
    {"No completed media samples", nothing},
    {"Clip writer unavailable", save_failed},
    {"Recording write failed", save_failed},
    {"Clip save failed", save_failed},
    {"Clip publication failed", save_failed},
    {"Freeze requires", not_now},
    {"Host refused clock pause", not_now},
    {"3D Replay free camera requires", not_now},
    {"Director free camera requires", not_now},
    {"World is still loading", not_now},
    {"Host refused 3D Replay", not_now},
    {"3D Replay lease lost", not_now},
    {"Host lacks 3D", no_3d_here},
    {"3D Replay unavailable: host", no_3d_here},
    {"3D Replay unavailable: clip", no_3d_clip},
    {"Clip has no 3D", no_3d_clip},
    {"3D Replay puppets failed", missing},
    {"Timed out waiting for 3D Replay puppets", missing},
    {"Export worker is busy", busy},
    {"Export already running", busy},
    {"Waiting for the free", again},
    {"Waiting for the frozen", again},
};
}

Text plain_status(std::string_view status) noexcept {
    for (const auto& entry : plain)
        if (status.substr(0, entry.begins.size()) == entry.begins) return entry.text;
    return {};
}

std::string clip_title(std::string_view file) {
    const auto dot = file.rfind('.');
    const std::string stem(file.substr(0, dot == std::string_view::npos ? file.size() : dot));
    constexpr std::string_view prefix = "Clip-";
    if (stem.compare(0, prefix.size(), prefix) != 0) return stem;
    std::uint64_t ticks = 0;
    std::size_t digits = 0;
    for (std::size_t i = prefix.size(); i < stem.size() && stem[i] >= '0' && stem[i] <= '9' && digits < 18; ++i, ++digits)
        ticks = ticks * 10 + static_cast<unsigned>(stem[i] - '0');
    // The recorder's clock counts 100 ns since 1970: 17 digits until 2286.
    if (digits != 17 || prefix.size() + digits >= stem.size() || stem[prefix.size() + digits] != '-') return stem;
    const auto when = static_cast<std::time_t>(ticks / 10000000);
    std::tm local{};
    if (localtime_s(&local, &when)) return stem;
    static constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                             "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char text[48];
    std::snprintf(text, sizeof(text), "%d %s, %02d:%02d:%02d", local.tm_mday, months[local.tm_mon % 12],
                  local.tm_hour, local.tm_min, local.tm_sec);
    return text;
}

std::string without_group(std::string_view text) {
    const auto brace = text.rfind('{');
    if (brace == std::string_view::npos) return std::string(text);
    const auto plainOpen = text.rfind('(', brace);
    const auto wideOpen = text.rfind("\xEF\xBC\x88", brace); // U+FF08
    auto open = plainOpen == std::string_view::npos ? wideOpen
        : wideOpen == std::string_view::npos ? plainOpen : std::max(plainOpen, wideOpen);
    if (open == std::string_view::npos) return std::string(text);
    while (open && text[open - 1] == ' ') --open;
    return std::string(text.substr(0, open));
}

double step_time(double now, double delta, double start, double end) noexcept {
    if (!std::isfinite(start)) start = 0;
    if (!std::isfinite(now) || !std::isfinite(delta) || !std::isfinite(end) || end < start) return start;
    return std::clamp(now + delta, start, end);
}
}
