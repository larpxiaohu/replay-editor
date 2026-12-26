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
    // Cheap look at the same target away from the playhead (film moves average over time).
    // Unlike `target` it reports a missing actor. Null: `target` answers for every time.
    ResolveTarget path{};
    // How far a ball gets from `from` (at the subject) towards `to` before it meets something
    // that is not the subject, 0..1. Null: nothing is known to be in the way.
    float (*sweep)(void*, ui::Id subject, double seconds, const camera::Vec3& from,
                   const camera::Vec3& to, float radius){};
    // Metres from the subject's origin down to the ground it stands on.
    std::optional<float> (*feet)(void*, ui::Id subject, double seconds){};
};
struct ShakeLayer {
    float percent{};
    ui::ShakePreset preset{ui::ShakePreset::handheld};
    float frequencyHz{6.f};
    std::uint32_t seed{};
    double elapsedSeconds{};
};
struct Sample {
    camera::Pose camera;
    float speedPercent, focusMeters, blurPercent, shakePercent;
    ui::ShakePreset shakePreset{ui::ShakePreset::handheld};
    float shakeFrequencyHz{6.f};
    std::uint32_t shakeSeed{0};
    double shakeElapsedSeconds{0.0};
    std::optional<ShakeLayer> nextShake{}; // fading in while a film move changes shakes
};

// Markers must be in nondecreasing, finite clip-time order. A marker owns
// the transition to its successor. At tied timestamps the last marker wins.
// A missing required scene transform yields no override for that frame.
// When Marker::focusMeters <= 0, auto-focus computes the distance from the
// camera to the marker's lookAt (or attach) target actor at `seconds`.
std::optional<Sample> evaluate(const std::vector<ui::Marker>& markers, double seconds,
                               const Scene& scene, const ui::SplineSettings& defaults = {},
                               std::optional<ui::DollyPreview>* preview = nullptr);

// Give a marker the view of a free camera: world position, angles and lens. A marker that rides
// on an actor keeps riding, so the view is turned into the actor's own space at `seconds`.
// False when that actor is not there.
bool take_view(ui::Marker& marker, const float (&position)[3], const float (&rotationDegrees)[3],
               float fieldOfView, const Scene& scene, double seconds);

// Deterministic seeded 3D camera shake for 3D Replay preview and export parity.
camera::Pose apply_shake(const camera::Pose& pose, double seconds, float shakePercent,
                         std::uint32_t seed = 0);
camera::Pose apply_shake(const camera::Pose& pose, double seconds, float shakePercent,
                         ui::ShakePreset preset, float frequencyHz, std::uint32_t seed,
                         double elapsedSinceMarker);
// The sampled camera with every shake it carries.
camera::Pose apply_shake(const Sample& sample, double seconds);

// Output duration and source-time mapping honoring per-marker speed (5-200%),
// matching interactive playback retiming. A film key with rampSpeed slides from its own speed
// to the next marker's; every other marker holds its speed until the next one.
double retimed_duration(const std::vector<ui::Marker>& markers,
                        double startSeconds, double endSeconds);
double source_time_at_output(const std::vector<ui::Marker>& markers,
                             double startSeconds, double endSeconds,
                             double outputSeconds);
double replay_rate(const std::vector<ui::Marker>& markers, double seconds); // 1 = 100 %
}
