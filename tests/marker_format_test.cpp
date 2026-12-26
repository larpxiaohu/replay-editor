// SPDX-License-Identifier: GPL-3.0-only
#include "replay/marker_format.hpp"
#include <cassert>
#include <chrono>
#include <limits>

using namespace replay::format;
namespace ui = replay_editor::ui;

void same_settings(const ui::SplineSettings& a, const ui::SplineSettings& b) {
    assert(a.profile == b.profile && a.curveShape == b.curveShape && a.easeIn == b.easeIn);
    assert(a.easeOut == b.easeOut && a.weight == b.weight);
}

int main() {
    Project project{"marker test", {{"a.vclip", 4000, 100, 3000, {{123, 4, {1,2}}}}}};
    auto& clip = project.clips.front();
    std::string error;
    MarkerPath path{{ui::SplineProfile::continuous, .75f, .3f, .6f, .4f}, {}};
    std::optional<MarkerPath> loaded = path;
    assert(read_marker_path(clip, loaded, error) && !loaded);
    assert(write_marker_path(clip, path, error));
    assert(read_marker_path(clip, loaded, error) && loaded && loaded->markers.empty());
    for (unsigned i = 0; i < 8; ++i) {
        ui::Marker m;
        m.id = (1ull << 60) + i;
        m.seconds = (i / 2) + .123456789; // tied markers retain their order
        m.camera = static_cast<ui::Camera>(i);
        m.blend = i < 6 ? static_cast<ui::Blend>(i) : ui::Blend::dolly;
        m.boundary = i == 0 || i == 7;
        m.attach = {m.id + 50, 66};
        m.lookAt = {47, m.id + 200};
        for (int j = 0; j < 3; ++j) {
            m.position[j] = float(i + j);
            m.rotationDegrees[j] = -float(10*i + j);
        }
        m.presetDistanceMeters = 12.34f;
        m.focusMeters = 4.5f; m.blurPercent = 32; m.shakePercent = 3;
        m.fieldOfView = 85; m.speedPercent = 57;
        if (i % 2) m.spline = ui::SplineSettings{ui::SplineProfile::perSegment, .5f, .4f, .7f, .25f};
        path.markers.push_back(m);
    }
    assert(write_marker_path(clip, path, error) && clip.edits.size() == 2);
    Project decoded;
    const auto dir = std::filesystem::current_path() / ("marker-path-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(std::filesystem::create_directory(dir));
    const auto file = dir / "markers.vproj";
    assert(save(file, project, error) && load(file, decoded, error));
    std::filesystem::remove(file);
    std::filesystem::remove(dir);
    assert(decoded.clips[0].edits[0].payload == Bytes({1,2}));
    assert(read_marker_path(decoded.clips[0], loaded, error) && loaded);
    same_settings(path.defaults, loaded->defaults);
    assert(path.markers.size() == loaded->markers.size());
    for (unsigned i = 0; i < path.markers.size(); ++i) {
        auto& a = path.markers[i]; auto& b = loaded->markers[i];
        assert(a.id == b.id && a.seconds == b.seconds && a.boundary == b.boundary);
        assert(a.camera == b.camera && a.blend == b.blend && a.presetDistanceMeters == b.presetDistanceMeters);
        assert(a.speedPercent == b.speedPercent && a.fieldOfView == b.fieldOfView && a.focusMeters == b.focusMeters);
        assert(a.blurPercent == b.blurPercent && a.shakePercent == b.shakePercent);
        assert(a.attach.entity == b.attach.entity && a.attach.bone == b.attach.bone);
        assert(a.lookAt.entity == b.lookAt.entity && a.lookAt.bone == b.lookAt.bone);
        for (int j = 0; j < 3; ++j) {
            assert(a.position[j] == b.position[j] && a.rotationDegrees[j] == b.rotationDegrees[j]);
        }
        assert(bool(a.spline) == bool(b.spline));
        if (a.spline) same_settings(*a.spline, *b.spline);
    }
    auto& track = clip.edits.back();
    const auto saved = track.payload;
    track.version = 4;
    assert(!read_marker_path(clip, loaded, error) && !write_marker_path(clip, path, error));
    assert(track.payload == saved && track.version == 4);
    track.version = 1;
    for (auto offset : {0, 19+16, 19+17, 19+18}) {
        track.payload = saved;
        track.payload[offset] = 255;
        assert(!read_marker_path(clip, loaded, error));
    }
    track.payload = saved;
    track.payload.pop_back();
    assert(!read_marker_path(clip, loaded, error));
    track.payload = saved;
    track.payload.push_back(0);
    assert(!read_marker_path(clip, loaded, error));
    assert(loaded->markers.back().id == path.markers.back().id);
    track.payload = saved;
    path.markers.back().speedPercent = std::numeric_limits<float>::quiet_NaN();
    assert(!write_marker_path(clip, path, error) && track.payload == saved);
    // Film keys need v3. Every field survives; paths without one keep the old version.
    path.markers.back().speedPercent = 57;
    path.markers.back().shakeSeed = 9;
    auto& third = path.markers[2];
    third.blend = ui::Blend::film;
    ui::FilmKey key;
    key.slow = .25f; key.constantSpeed = key.dollyZoom = key.keepClear = true; key.rampSpeed = false;
    key.handles = ui::HandleMode::broken; key.turn = ui::FollowTurn::heading;
    key.handleIn[1] = -2; key.handleOut[2] = 3.5f;
    key.followSmooth = .2f; key.aimLead = .3f; key.aimLag = .4f; key.aimHeight = .5f;
    key.focusOn = {77, 88};
    third.film = key;
    assert(write_marker_path(clip, path, error) && clip.edits.back().version == 3);
    assert(read_marker_path(clip, loaded, error) && loaded);
    assert(loaded->markers[2].blend == ui::Blend::film && !loaded->markers[1].film);
    assert(loaded->markers.back().shakeSeed == 9);
    const auto& back = *loaded->markers[2].film;
    assert(back.slow == key.slow && back.constantSpeed && !back.realTime && back.dollyZoom && !back.rampSpeed);
    assert(back.keepClear && back.handles == key.handles && back.turn == key.turn);
    assert(back.handleIn[1] == -2 && back.handleOut[2] == 3.5f && back.followSmooth == .2f);
    assert(back.aimLead == .3f && back.aimLag == .4f && back.aimHeight == .5f);
    assert(back.focusOn.entity == 77 && back.focusOn.bone == 88);
    clip.edits.back().payload.pop_back();
    assert(!read_marker_path(clip, loaded, error));
}
