// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include "replay_editor/editor_ui.hpp"

namespace replay::format {
inline constexpr auto marker_tag = fourcc('C','M','R','K');
inline constexpr auto segment_mode_tag = fourcc('S','M','O','D');
struct MarkerPath {
    replay_editor::ui::SplineSettings defaults;
    std::vector<replay_editor::ui::Marker> markers;
};
// A missing track clears the optional (inherit); an empty path is an explicit override.
// Both operations preserve their destination on failure, including newer track versions.
bool read_marker_path(const ProjectClip&, std::optional<MarkerPath>&, std::string& error);
bool write_marker_path(ProjectClip&, const MarkerPath&, std::string& error);
// Per-segment 3D Replay render mode (false = picture path, true = fixed-step 3D Replay).
// Missing track defaults to false (picture path).
bool read_segment_scene_mode(const ProjectClip&) noexcept;
bool write_segment_scene_mode(ProjectClip&, bool use_3d, std::string& error);
}
