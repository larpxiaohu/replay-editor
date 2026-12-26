// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/look.hpp"
#include "replay/overlay_track.hpp"
#include "replay/visible_part.hpp"
#include "replay_editor/editor_ui.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replay::stills {

struct Result {
    std::filesystem::path path;
    unsigned width{};
    unsigned height{};
};

// Apply active fades, dissolves, and title cues at clip-relative source_us onto an SDR RGBA8 frame.
// Shared between recorded export and single-frame still capture so both compose identically.
void compose_cues(std::vector<std::uint8_t>& rgba, unsigned width, unsigned height,
                  const std::vector<format::Cue>& cues, std::uint64_t source_us,
                  const std::vector<std::uint8_t>* incoming_rgba = nullptr,
                  const overlay::Visible& visible = {});

// Apply the selected SDR colour look in-place to tightly packed RGBA8 pixels.
void apply_grade(std::vector<std::uint8_t>& rgba, fx::Grade grade);
// The same before titles and fades are drawn: a look colours the picture, not them. Returns
// what is still to be done to the finished frame (the vignette).
fx::Grade grade_picture(std::vector<std::uint8_t>& rgba, fx::Grade grade);

// Apply the selected SDR colour look to tightly packed RGBA8 pixels and write a lossless
// PNG into stills_dir (atomic publish). Shared by clip/project and frozen-shot stills.
bool save_rgba_still(const std::filesystem::path& stills_dir, const std::string& label_name,
                     std::vector<std::uint8_t>& rgba, unsigned width, unsigned height,
                     fx::Grade grade, Result& out, std::string& error);

// Render the current playhead frame of the open clip or project at full picture-track
// resolution with composition and selected SDR filter applied, and write it as a PNG
// into stills_dir.
bool save_still(const std::filesystem::path& clips_dir, const std::filesystem::path& stills_dir,
                const replay_editor::ui::Snapshot& snapshot, Result& out, std::string& error);

} // namespace replay::stills
