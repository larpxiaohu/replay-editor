// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/marker_format.hpp"

namespace replay::format {
inline constexpr auto shot_list_tag = fourcc('S','H','O','T');
struct PlannedShot {
    std::string name;
    replay_editor::ui::Marker camera;
};
struct ShotList {
    std::string scene, requested_actor, requested_weather, location_bookmark;
    std::optional<unsigned> requested_minute_of_day;
    std::vector<PlannedShot> shots;
};
bool write_shot_list(ProjectClip&, const ShotList&, std::string& error);
bool read_shot_list(const ProjectClip&, std::optional<ShotList>&, std::string& error);
// Use the source clip's inherited camera path if the segment has no override.
// Only shots inside the segment trim are applied. Conflicting IDs fail atomically.
bool apply_shot_list(ProjectClip&, const MarkerPath& inherited, std::string& error);
}
