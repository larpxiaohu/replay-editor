// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/input.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

// What the player should do next, in plain words. No ImGui and no host types:
// the overlay draws it, the tests walk through it.
namespace replay_editor::first_run {

enum class Device : std::uint8_t { keyboard, pad };

enum class Step : std::uint8_t {
    loadGame,    // no single-player game is running yet
    record,      // nothing recorded so far
    stop,        // a recording runs
    saving,      // the recording is being written
    open,        // a clip exists, none is open
    flat,        // the open clip has no 3D part: play and export only
    enter,       // go into the clip with the camera
    loading,     // people and cars of the clip are being placed
    firstKey,    // fly somewhere, set the first camera key
    secondKey,   // move on in time, set the second
    play,        // look at the shot
    exportVideo, // write the video
    exporting,   // being written
    done
};

// One reading of the editor's state.
struct Facts {
    bool canRecord{}, recording{}, saving{};
    bool hasClips{}, clipOpen{}, clip3d{}, host3d{};
    bool in3d{}, loading3d{};
    std::size_t cameraKeys{};
    bool played{}, exporting{}, exported{};
};

Step next_step(const Facts&) noexcept;

// The six rows of the guide. Rows [0, rows_done) lie behind the player,
// row rows_done is the current one, row_count means all are done.
inline constexpr std::size_t row_count = 6;
struct Text { const char* key; const char* english; };
Text row(std::size_t index) noexcept;
std::size_t rows_done(Step) noexcept;

// The line at the bottom of the screen; fill() puts in the {names}.
Text line(Step, bool editorOpen) noexcept;

std::string chord_name(const replay::input::Binding&);
// {record} {open} {save} {fly} {key} {undo} {time} {play} {back} {still} {help}
// {export} as they are called on the device in use.
std::string fill(const char* text, Device, const replay::input::Bindings&);

// The editor's messages are worded for its log. This is the same one for a
// player, or no key when the message is plain enough already.
Text plain_status(std::string_view status) noexcept;
// The whole message as the player reads it: plain, in their language, with the names of files
// put in. Empty when it says nothing a player needs.
using Label = std::function<const char*(const char* key, const char* english)>;
std::string spoken(std::string_view status, const Label&);

// "Clip-<100 ns since 1970>-<process>-<n>.vclip" -> "26 Dec, 14:52:07" in
// local time. Other names lose only their file ending.
std::string clip_title(std::string_view file);

// A label without its last bracket when that still holds an unfilled {name}:
// "Shake ({summary})" -> "Shake". Full-width brackets, too.
std::string without_group(std::string_view text);

// A jump in time that stays inside the clip.
double step_time(double now, double delta, double start, double end) noexcept;
// A key this close to the playhead is replaced, not doubled.
inline constexpr double same_key_seconds = 0.05;
}
