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
        {"hide", pad ? "View" : "H"},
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
constexpr Text saved{"project.message.saved", "Saved."};
constexpr Text keeping{"edit.status.saving", "Saving..."};
constexpr Text writing{"now.exporting", "Writing the video. Keep the game window in front until it is done."};
constexpr Text no_ffmpeg{"say.no_ffmpeg", "FFmpeg, the program that writes films, is missing. Let the launcher fetch it, then export again."};
constexpr Text disk_full{"say.disk_full", "There is too little room on the drive. Make some, then export again."};
constexpr Text no_encoder{"say.no_encoder", "No film can be written on this PC. Update the graphics driver and try again."};
constexpr Text folder{"say.folder_refused", "Windows does not let films be saved in the export folder."};
constexpr Text resized{"say.size_changed", "The size of the game window changed, so the film ended early."};
constexpr Text ended{"say.export_ended", "The scene was closed or another save was loaded, so the film ended early."};
constexpr Text hdr{"say.hdr", "An HDR film needs an HDR recording, and has no titles, transitions or colour look. Choose another size."};
constexpr Text encoder_stopped{"say.encoder_stopped", "The film could not be written to its end. Try once more, or choose another video format."};
constexpr Text no_picture{"say.no_picture", "There is no recorded picture here."};
constexpr Text buffer_off{"say.buffer_off", "The last seconds are not kept yet. Switch that on in the settings: Always keep the last (seconds)."};
constexpr Text mission{"say.mission", "Not during a mission. Finish it or leave it first."};
constexpr Text first_clip{"film.empty", "Add your first clip. Clips are laid one behind the other."};
constexpr Text open_clip{"export.note.open_clip", "Open a clip first"};
constexpr Text bad_clip{"alert.open_failed", "This clip could not be opened. The file may be damaged or from another version."};
constexpr Text cut_edge{"project.msg.cut_edge", "Too close to the clip's start or end to cut there."};
constexpr Text name_bad{"project.msg.name_chars", "Letters, numbers, spaces, - and _ only."};
constexpr Text name_used{"project.msg.name_exists", "A project with that name exists."};
constexpr Text too_long{"project.msg.too_long", "A project lasts 30 minutes at most."};
constexpr Text two_points{"frozen.dolly_need_two",
    "Set two or more points. The camera then moves from one to the next while the world stands still."};
constexpr Text song{"say.song_missing", "A song of the film cannot be read. Is it still in its place on this PC?"};
constexpr Text scene_full{"say.scene_full", "The scene is full. Take somebody or something out first."};
constexpr Text pick_actor{"say.pick_actor", "Choose something in the list first."};
constexpr Text no_prop{"say.no_prop", "There is nothing to take. Look straight at a prop, closer than 25 metres."};
constexpr Text no_photo{"frozen.save_still_unavailable", "Photos cannot be saved here."};
constexpr Text quiet{"", ""}; // true, and of no use to a player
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
    {"3D Replay sample failed", missing},
    {"Director staging lease lost", not_now},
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
    // The end of a film.
    {"FFmpeg, the program", no_ffmpeg},
    {"The drive is full", disk_full},
    {"Only ", disk_full},
    {"Drive ", disk_full},
    {"No film encoder works", no_encoder},
    {"Windows refused to", folder},
    {"Export output directory", folder},
    {"Export requires an absolute output", folder},
    {"The size of the game window", resized},
    {"Swapchain dimensions unavailable", not_now},
    {"The game loaded another session", ended},
    {"The 3D replay was closed", ended},
    {"The frozen shot was closed", ended},
    {"The game world was no longer", ended},
    {"Local replay session changed", ended},
    {"Fixed-step clock unavailable", ended},
    {"The game did not bring back", missing},
    {"3D Replay puppets unavailable", missing},
    {"3D Replay initialization failed", missing},
    {"An HDR film cannot", hdr},
    {"HDR10 export requires", hdr},
    {"HDR export requires", hdr},
    {"The selected SDR look", hdr},
    {"FFmpeg stopped", encoder_stopped},
    {"FFmpeg input write timed out", encoder_stopped},
    {"The encoder ", encoder_stopped},
    {"Could not launch FFmpeg", no_ffmpeg},
    {"Selected export range has no", no_picture},
    {"Selected clip has no readable", no_picture},
    {"Recorded pictures unavailable", no_picture},
    {"No recorded picture at", no_picture},
    {"Starting export", writing},
    {"Starting 3D export", writing},
    {"Starting mixed project export", writing},
    {"Starting frozen dolly export", writing},
    {"Reading the clips of the project", writing},
    {"A film is being written", busy},
    {"Export cancelled", {"export.state.cancelled", "Cancelled"}},
    {"Export requires a playback timeline", no_picture},
    {"Cannot export 3D Replay segment: host", no_3d_here},
    {"Cannot export 3D Replay segment: clip", no_3d_clip},
    // The project page.
    {"The project has no clips yet", first_clip},
    {"Open a project with segments", first_clip},
    {"Put clips into the project first", first_clip},
    {"No active project with segments", first_clip},
    {"Project has no frames", first_clip},
    {"Too close to the end of the clip", cut_edge},
    {"No beat to cut on yet", {"film.no_beats", "Add music first."}},
    {"Audio must be WAV", {"film.kinds", "MP3, WAV, FLAC or OGG"}},
    {"project exceeds 30 minutes", too_long},
    {"Project duration limit reached", too_long},
    {"Project clip limit reached", {"project.msg.full", "The project is full (512 clips)."}},
    {"Clip is too short", {"project.msg.too_short", "The clip would be too short."}},
    {"Invalid clip trim", {"project.msg.too_short", "The clip would be too short."}},
    {"Invalid trim", {"project.msg.too_short", "The clip would be too short."}},
    {"Both sides of split need", cut_edge},
    {"Audio ", song},
    {"music requires a local", song},
    {"ambience requires a local", song},
    {"effect requires a local", song},
    {"FFmpeg could not open audio", song},
    {"FFmpeg could not inspect audio", song},
    {"FFmpeg failed to decode audio", song},
    {"No readable audio stream", song},
    {"Invalid audio sample rate", song},
    {"Cannot open WAV file", song},
    {"Not a valid RIFF WAVE", song},
    {"Truncated WAV data", song},
    {"Unsupported WAV", song},
    {"The sound file could not be read", song},
    {"A sound file could not be read", song},
    {"clip duration too large", too_long},
    {"Enter a valid project name", name_bad},
    {"Project name contains", name_bad},
    {"A project with that name", name_used},
    {"Project renamed to", saved},
    {"Project saved", saved},
    // Clips, films and photos.
    {"cannot open file", bad_clip},
    {"wrong file type", bad_clip},
    {"truncated file", bad_clip},
    {"checksum mismatch", bad_clip},
    {"invalid file size", bad_clip},
    {"unsupported format version", bad_clip},
    {"Could not open project clip", bad_clip},
    {"Picture segment clip", bad_clip},
    {"Your last changes could not be saved", save_failed},
    {"Clip saved", saved},
    {"Settings saved", saved},
    {"Saving settings", keeping},
    {"Saving still", keeping},
    {"The replay buffer is off", buffer_off},
    {"The game loaded: the recording ended", other_save},
    {"Finished export deleted", {"say.film_deleted", "The film was deleted."}},
    {"Thumbnail updated", {"edit.message.thumbnail", "Thumbnail set"}},
    {"No picture frame available", {"edit.message.thumbnail_failed", "Could not take the thumbnail"}},
    {"Undid last edit", {"keys.undo", "Undo"}},
    {"Redid edit", {"keys.redo", "Redo"}},
    // 3D Replay and Frozen Shot.
    {"3D Replay is not available during a mission", mission},
    {"Open a clip before entering", open_clip},
    {"Open a clip first", open_clip},
    {"Place at least 2 dolly markers", two_points},
    {"Freeze camera must be active", not_now},
    {"Frozen dolly marker", quiet},
    {"Removed last frozen", quiet},
    {"Cleared frozen", quiet},
    {"Previewing frozen", quiet},
    {"Dolly preview stopped", quiet},
    {"Frozen free camera active", quiet},
    {"Game camera and clock released", quiet},
    {"3D Replay active", quiet},
    {"3D Replay free camera active", quiet},
    {"3D Replay camera restored", quiet},
    {"Waiting for 3D Replay puppets", quiet},
    {"Exited 3D Replay", quiet},
    {"Director free camera active", quiet},
    {"Director free camera restored", quiet},
    {"Applied free camera pose", quiet},
    // The Director.
    {"Director rehearsal requires", load_first},
    {"Action requires recording", load_first},
    {"Director rehearsal unavailable", no_3d_here},
    {"Director scene actor limit", scene_full},
    {"No room for another prop", scene_full},
    {"Select a Director actor", pick_actor},
    {"Choose a prop first", pick_actor},
    {"No prop in the middle", no_prop},
    {"Nothing to take", no_prop},
    {"No ground within", {"say.no_ground", "There is no ground within 10 metres below."}},
    {"Open a clip with an ETRK", no_3d_clip},
    {"Could not sample active clip", again},
    {"Free camera pose unavailable", again},
    {"Saved Director scene", saved},
    {"Cut ", saved},
    {"ACTION ", quiet},
    {"Director Action is not recording", quiet},
    {"Director rehearsing", quiet},
    {"Director staging torn down", quiet},
    {"New Director scene", quiet},
    {"Loaded Director scene", quiet},
    {"Deleted Director scene", quiet},
    {"Placed ", quiet},
    {"Removed actor", quiet},
    {"Captured pose", quiet},
    {"Cleared pose", quiet},
    {"Added custom model", quiet},
    {"Validating model", quiet},
    {"Taken out of your list", quiet},
    {"Kept in your list", saved},
    {"Animation of", quiet},
    {"Recording.", quiet}, // the red sign and the line at the bottom say it
    {"Nothing to undo", quiet},
    {"Nothing to redo", quiet},
    {"Host refused clock release", again},
    {"Editing queue full", again},
    {"Still save already", again},
    {"Still save timed out", again},
    {"Still capture is not", no_photo},
    {"No back buffer", no_photo},
    {"Could not start still", no_photo},
    {"The clip could not be read", bad_clip},
    {"The 3D recording could not", bad_clip},
    {"A clip of this film has no 3D", no_3d_clip},
};
}

Text plain_status(std::string_view status) noexcept {
    for (const auto& entry : plain)
        if (status.substr(0, entry.begins.size()) == entry.begins) return entry.text;
    return {};
}

std::string spoken(std::string_view status, const Label& label) {
    if (status.empty()) return {};
    const auto begins = [&](std::string_view part) { return status.substr(0, part.size()) == part; };
    const auto has = [&](std::string_view part) { return status.find(part) != std::string_view::npos; };
    // What stands between two pieces of the message.
    const auto between = [&](std::string_view before, std::string_view after) -> std::string {
        const auto from = status.find(before);
        if (from == std::string_view::npos) return {};
        const auto start = from + before.size(), to = status.find(after, start);
        return std::string(status.substr(start, to == std::string_view::npos ? to : to - start));
    };
    const auto say = [&](const char* key, const char* english, const char* name, const std::string& value) {
        return replay::i18n::Format(label(key, english), {{name, value}});
    };
    const auto kept = [&](const std::string& file) {
        return say("say.part_kept", "What was written so far is kept: {file}", "file", file);
    };
    const auto gaps = [&] { return std::string(label("say.gaps", "Where the recording has no picture, the film is black.")); };
    if (begins("Export complete")) {
        std::string out = label("now.done", "Your video is ready. You find it under Finished Movies.");
        if (has("picture gaps")) out += " " + gaps();
        // "NVIDIA H.264. " or "H.264 on the processor.": the point inside the name is no end.
        auto encoder = between("made with ", ". ");
        while (!encoder.empty() && encoder.back() == '.') encoder.pop_back();
        if (!encoder.empty())
            out += " " + say("say.other_encoder", "This PC cannot write the chosen video format. The film was made with: {encoder}", "encoder", encoder);
        return out;
    }
    if (begins("Export warning") && has("picture gaps")) return gaps();
    if (begins("An unfinished export")) return kept(between("\"", "\""));
    if (begins("Still saved:"))
        return std::string(label("edit.message.photo", "Photo saved")) + ":" + std::string(status.substr(12));
    if (const auto at = status.find(" cuts were moved to the beat"); at != std::string_view::npos)
        return say("say.cuts_moved", "Cuts moved to the beat: {n}", "n", std::string(status.substr(0, at)));
    const auto text = plain_status(status);
    if (!text.key) return std::string(status);
    std::string out = *text.key ? label(text.key, text.english) : "";
    // Of several clips, which one?
    for (const std::string_view before : {"project clip ", "segment clip ", "segment: clip "})
        if (const auto file = between(before, ".vclip"); !file.empty()) out = clip_title(file + ".vclip") + ": " + out;
    if (has("were kept as \"")) out += " " + kept(between("were kept as \"", "\""));
    return out;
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
