// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/marker_format.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>
#include <vector>

namespace replay::controller {
// The line of the camera's path for the free camera to look at. Rebuilt after an edit, a few
// points each frame, so placing a key never costs a noticeable moment.
class CameraPathBuilder {
    using Marker = replay_editor::ui::Marker;
    struct Step { double seconds; bool key, cut; };
    replay_editor::ui::CameraPath path_;
    format::Bytes stamp_;
    const void* source_{};
    std::vector<Step> steps_;
    std::size_t done_{};
    bool broken_{};
    unsigned waited_{}; // pictures, for a part of the clip that does not come

    void plan(const std::vector<Marker>& markers) {
        path_ = {};
        steps_.clear();
        done_ = 0;
        broken_ = false;
        const double whole = markers.back().seconds - markers.front().seconds;
        const double spacing = std::max(1./15, whole/400);
        for (std::size_t i = 0; i < markers.size(); ++i) {
            const bool cut = i && markers[i-1].blend == replay_editor::ui::Blend::cut;
            steps_.push_back({markers[i].seconds, true, cut});
            if (i+1 == markers.size()) break;
            const double from = markers[i].seconds, span = markers[i+1].seconds - from;
            const int count = std::clamp(int(std::ceil(span/spacing)), 1, 400);
            for (int n = 1; n < count; ++n) steps_.push_back({from + span*n/count, false, false});
            // The last point of this stretch, so a cut does not swallow its end.
            if (span > 1e-3 && markers[i].blend == replay_editor::ui::Blend::cut)
                steps_.push_back({markers[i+1].seconds - 1e-4, false, false});
        }
    }
public:
    // False when every key stands by itself in the world: such a path needs nothing of the clip.
    static bool rides(const std::vector<Marker>& markers) {
        return std::any_of(markers.begin(), markers.end(), [](const Marker& m) {
            return m.camera != replay_editor::ui::Camera::free || m.attach.entity || m.lookAt.entity ||
                (m.film && m.film->focusOn.entity);
        });
    }
    // How far around a moment such a path looks: the averages of playback/film.hpp go twice their
    // width each way, and keeping clear looks .8 s ahead and back. Held under two seconds, so that
    // three blocks of the recording hold it.
    static double reach(const std::vector<Marker>& markers) {
        double most = .2;
        for (const auto& m : markers) {
            if (!m.film) continue;
            const auto& f = *m.film;
            const double wide = 2. * std::max({double(f.followSmooth), double(f.aimLag), 1./15});
            most = std::max(most, wide + std::abs(f.aimLead - f.aimLag) + (f.keepClear ? .8 : 0.));
        }
        return std::min(most, 1.8);
    }
    // `scene(seconds)` gives the markers::Scene of a clip time. `ready(seconds)` is false while that
    // part of the clip still has to be read: the line waits for it, not the picture.
    template<class SceneAt, class Ready>
    const replay_editor::ui::CameraPath* update(const std::vector<Marker>& markers,
                                                const replay_editor::ui::SplineSettings& spline,
                                                const void* source, SceneAt&& scene, Ready&& ready,
                                                std::chrono::microseconds budget = std::chrono::microseconds(300)) {
        if (markers.size() < 2) { stamp_.clear(); return nullptr; }
        format::ProjectClip bytes;
        std::string error;
        if (!format::write_marker_path(bytes, {spline, markers}, error)) return nullptr;
        if (source != source_ || bytes.edits.back().payload != stamp_) {
            stamp_ = std::move(bytes.edits.back().payload);
            source_ = source;
            plan(markers);
        }
        const auto until = std::chrono::steady_clock::now() + budget;
        while (done_ < steps_.size()) {
            if (!ready(steps_[done_].seconds) && ++waited_ < 240) break;
            waited_ = 0;
            const auto& step = steps_[done_++];
            const auto sample = replay_editor::markers::evaluate(markers, step.seconds, scene(step.seconds), spline);
            if (!sample) { broken_ = true; continue; }
            const auto& c = sample->camera;
            replay_editor::ui::CameraPath::Point point{step.seconds,
                {c.position[0], c.position[1], c.position[2]}, {-c.back[0], -c.back[1], -c.back[2]},
                step.cut || broken_ || path_.points.empty()};
            broken_ = false;
            path_.points.push_back(point);
            if (step.key) path_.keys.push_back(point);
            if (std::chrono::steady_clock::now() >= until) break;
        }
        return &path_;
    }
    bool complete() const { return done_ == steps_.size(); }
    replay_editor::ui::CameraPath& path() { return path_; }
};
}
