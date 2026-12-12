// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/freecam/free_cam.h"
#include "replay_editor/camera.hpp"
#include "replay_editor/editor_ui.hpp"

namespace replay_editor::markers {

// Both transforms use freecam world axes (+Y forward, +Z up) and degrees.
// The resolver samples the clip's entity or bone at the supplied playhead.
using Transform = replay::freecam::TargetFrame;
using ResolveTarget = std::optional<Transform> (*)(void*, ui::TargetBinding, double);
struct Scene {
    std::optional<Transform> recorded;
    ResolveTarget target{};
    void* context{};
};
struct Sample {
    camera::Pose camera;
    float speedPercent, focusMeters, blurPercent, shakePercent;
};

// Markers must be in nondecreasing, finite clip-time order. A marker owns
// the transition to its successor. At tied timestamps the last marker wins.
// A missing required scene transform yields no override for that frame.
std::optional<Sample> evaluate(const std::vector<ui::Marker>& markers, double seconds,
                               const Scene& scene, const ui::SplineSettings& defaults = {},
                               std::optional<ui::DollyPreview>* preview = nullptr);
}
