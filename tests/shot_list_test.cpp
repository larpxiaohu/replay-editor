// SPDX-License-Identifier: GPL-3.0-only
#include "replay/shot_list.hpp"
#include <cassert>
#include <chrono>

using namespace replay::format;
namespace ui = replay_editor::ui;

int main() {
    Project project{"Story", {{"a.vclip", 4000, 1000, 3000, {{123, 3, {42}}}},
                              {"a.vclip", 4000, 3000, 4000, {}}}};
    auto& clip = project.clips.front();
    ShotList draft{"Bridge", "Driver", "Rain", "North bank", 720, {}};
    for (unsigned i = 0; i <= 4; ++i) {
        ui::Marker camera;
        camera.id = 100+i;
        camera.seconds = i;
        camera.camera = ui::Camera::free;
        camera.position[2] = float(20+i);
        camera.rotationDegrees[0] = -30;
        camera.fieldOfView = 45;
        draft.shots.push_back({"Angle " + std::to_string(i), camera});
    }
    std::string error;
    std::optional<ShotList> list;
    assert(read_shot_list(clip, list, error) && !list);
    assert(write_shot_list(clip, draft, error));
    assert(clip.edits.size() == 2);
    Project loaded;
    const auto file = std::filesystem::current_path() / ("shot-list-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".vproj");
    assert(save(file, project, error) && load(file, loaded, error));
    std::filesystem::remove(file);
    assert(read_shot_list(loaded.clips[1], list, error) && !list);
    assert(read_shot_list(loaded.clips[0], list, error) && list);
    assert(list->scene == "Bridge" && list->requested_minute_of_day == 720u);
    assert(list->requested_actor == "Driver" && list->requested_weather == "Rain");
    assert(list->location_bookmark == "North bank" && list->shots[3].name == "Angle 3");

    MarkerPath inherited{};
    ui::Marker original;
    original.seconds = 1.5;
    original.id = 777;
    inherited.markers.push_back(original);
    assert(apply_shot_list(clip, inherited, error));
    std::optional<MarkerPath> path;
    assert(read_marker_path(clip, path, error) && path && path->markers.size() == 3);
    assert(path->markers[0].id == 101 && path->markers[1].id == 777 && path->markers[2].id == 102);
    assert(path->markers[0].fieldOfView == 45 && path->markers[0].position[2] == 21);
    const auto applied = clip.edits.back().payload;
    assert(!apply_shot_list(clip, {}, error) && applied == clip.edits.back().payload);
    assert(clip.edits[0].payload == Bytes{42});
    auto& tail = project.clips[1];
    assert(write_shot_list(tail, draft, error) && apply_shot_list(tail, {}, error));
    assert(read_marker_path(tail, path, error) && path->markers.size() == 2 && path->markers[0].seconds == 3);
    draft.shots.clear();
    assert(write_shot_list(tail, draft, error) && apply_shot_list(tail, {}, error));
    assert(read_marker_path(tail, path, error) && path->markers.size() == 2);

    const auto saved = clip.edits[1].payload;
    draft.requested_minute_of_day = 1440;
    assert(!write_shot_list(clip, draft, error));
    assert(clip.edits[1].payload == saved);
    clip.edits[1].version = 2;
    assert(!read_shot_list(clip, list, error) && !apply_shot_list(clip, {}, error));
    assert(!write_shot_list(clip, draft, error) && clip.edits[1].payload == saved);
    clip.edits[1].version = 1;
    clip.edits[1].payload.pop_back();
    assert(!read_shot_list(clip, list, error) && list->shots.size() == 5);
    assert(!apply_shot_list(clip, {}, error) && applied == clip.edits.back().payload);
}
