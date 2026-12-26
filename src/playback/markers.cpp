// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/markers.hpp"
#include "replay_editor/dolly.hpp"
#include "film.hpp"
#include <algorithm>
#include <cmath>

namespace replay_editor::markers {
namespace {
namespace fc = replay::freecam;
using fc::Quat;
using fc::Vec3;

struct View { Vec3 position; Quat rotation; };

bool finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

std::optional<View> view(const ui::Marker& marker, const Scene& scene, double seconds) {
    const auto target = [&](ui::TargetBinding binding) -> std::optional<Transform> {
        if (!binding.entity || !scene.target) return {};
        auto frame = scene.target(scene.context, binding, seconds);
        if (!frame || !finite(frame->position) || !finite(frame->rotation)) return {};
        return frame;
    };
    if (marker.camera == ui::Camera::recorded) {
        if (!scene.recorded || !finite(scene.recorded->position) || !finite(scene.recorded->rotation))
            return {};
        return View{scene.recorded->position, fc::FromRotation(scene.recorded->rotation)};
    }
    Vec3 pos{marker.position[0], marker.position[1], marker.position[2]};
    Vec3 angles{marker.rotationDegrees[0], marker.rotationDegrees[1], marker.rotationDegrees[2]};
    if (!finite(pos) || !finite(angles)) return {};
    Quat orientation = fc::FromRotation(angles);
    const bool preset = marker.camera >= ui::Camera::front && marker.camera <= ui::Camera::top;
    if (marker.camera == ui::Camera::attached || ((marker.camera == ui::Camera::free || marker.camera == ui::Camera::lookAt) && marker.attach.entity)) {
        auto anchor = target(marker.attach);
        if (!anchor) return {};
        const auto basis = fc::FromRotation(anchor->rotation);
        const auto offset = fc::Rotate(basis, pos);
        pos = {anchor->position.x + offset.x, anchor->position.y + offset.y, anchor->position.z + offset.z};
        orientation = fc::Multiply(basis, orientation);
    }
    if (preset || marker.camera == ui::Camera::lookAt || marker.lookAt.entity) {
        auto aim = target(marker.lookAt);
        if (!aim) return {};
        if (preset) {
            const float distance = marker.presetDistanceMeters;
            if (!std::isfinite(distance) || distance <= 0) return {};
            Vec3 offset{};
            switch (marker.camera) {
            case ui::Camera::front: offset.y = distance; break;
            case ui::Camera::back: offset.y = -distance; break;
            case ui::Camera::side: offset.x = distance; break;
            default: offset.z = distance; break;
            }
            if (angles.x != 0.f || angles.z != 0.f) {
                offset = fc::Rotate(fc::FromRotation({angles.x, 0.f, angles.z}), offset);
            }
            offset = fc::Rotate(fc::FromRotation(aim->rotation), offset);
            pos = {aim->position.x + offset.x, aim->position.y + offset.y, aim->position.z + offset.z};
        }
        const auto p = aim->position;
        const float dx = p.x-pos.x, dy = p.y-pos.y, dz = p.z-pos.z;
        const float horizontal = std::hypot(dx, dy);
        constexpr float degrees = 57.295779513f;
        if (horizontal > 1e-6f || std::abs(dz) > 1e-6f) {
            const float yaw = horizontal > 1e-6f ? std::atan2(-dx, dy)*degrees : aim->rotation.z;
            orientation = fc::FromRotation({std::atan2(dz, horizontal)*degrees, angles.y, yaw});
        }
    }
    return View{pos, orientation};
}

std::optional<ui::Marker> worldMarker(const ui::Marker& marker, const Scene& scene, double seconds) {
    auto pose = view(marker, scene, seconds);
    if (!pose) return {};
    auto world = marker;
    const auto angles = fc::ToRotation(pose->rotation, marker.rotationDegrees[1]);
    world.position[0] = pose->position.x;
    world.position[1] = pose->position.y;
    world.position[2] = pose->position.z;
    world.rotationDegrees[0] = angles.x;
    world.rotationDegrees[1] = angles.y;
    world.rotationDegrees[2] = angles.z;
    return world;
}

Quat slerp(Quat a, Quat b, float t) {
    float dot = a.w*b.w + a.x*b.x + a.y*b.y + a.z*b.z;
    if (dot < 0) {
        b = {-b.w,-b.x,-b.y,-b.z};
        dot = -dot;
    }
    float left = 1-t, right = t;
    if (dot < .9995f) {
        const float angle = std::acos(dot), divisor = std::sin(angle);
        left = std::sin(left*angle)/divisor;
        right = std::sin(right*angle)/divisor;
    }
    return fc::Normalize({left*a.w+right*b.w, left*a.x+right*b.x,
                          left*a.y+right*b.y, left*a.z+right*b.z});
}

float weight(ui::Blend blend, float t) {
    switch (blend) {
    case ui::Blend::dolly:
    case ui::Blend::linear: return t;
    case ui::Blend::spline: return t;
    case ui::Blend::smooth: return t*t*(3-2*t);
    case ui::Blend::ease: return t < .5f ? 4*t*t*t : 1-4*(1-t)*(1-t)*(1-t);
    default: return 0;
    }
}
}

std::optional<Sample> evaluate(const std::vector<ui::Marker>& markers, double seconds,
                               const Scene& scene, const ui::SplineSettings& defaults,
                               std::optional<ui::DollyPreview>* preview) {
    if (preview) preview->reset();
    if (markers.empty() || !std::isfinite(seconds)) return {};
    if (const auto run = film::runAt(markers, seconds)) {
        film::Trace trace;
        auto sample = film::camera(markers, *run, seconds, scene, trace);
        if (!sample || !camera::valid(sample->camera) || !std::isfinite(sample->focusMeters) ||
            !std::isfinite(sample->blurPercent) || !std::isfinite(sample->shakePercent)) return {};
        sample->speedPercent = float(replay_rate(markers, seconds)*100);
        if (preview && run->last > run->first) {
            auto& p = preview->emplace();
            for (size_t i = 0; i < p.path.size(); ++i) p.path[i] = trace.leg.curve(double(i)/(p.path.size()-1));
            const auto& c = sample->camera;
            p.eye = {c.position[0], c.position[1], c.position[2]};
            p.headingRadians = std::atan2(c.back[0], -c.back[1]);
        }
        return sample;
    }
    auto next = std::upper_bound(markers.begin(), markers.end(), seconds,
        [](double t, const ui::Marker& m){ return t < m.seconds; });
    if (next == markers.end() && markers.size() >= 2 && seconds == markers.back().seconds &&
        (next-2)->blend == ui::Blend::dolly && (next-2)->seconds < markers.back().seconds) --next;
    const auto& a = next == markers.begin() ? markers.front() : *std::prev(next);
    float t = 0;
    if (next != markers.begin() && next != markers.end())
        t = weight(a.blend, static_cast<float>((seconds-a.seconds)/(next->seconds-a.seconds)));
    const auto tuning = a.spline.value_or(defaults);
    if (a.blend == ui::Blend::spline && t > 0) {
        const float easeIn = std::clamp(tuning.easeIn, 0.f, 1.f);
        const float easeOut = std::clamp(tuning.easeOut, 0.f, 1.f);
        t += t*(1-t)*(easeOut*t - easeIn*(1-t));
    }
    const auto& b = t > 0 ? *next : a;
    std::optional<ui::DollyPreview> geometry;
    ui::Marker sampled;
    bool dollySegment = a.blend == ui::Blend::dolly && next != markers.begin() && next != markers.end();
    if (dollySegment) {
        const auto start = worldMarker(a, scene, seconds);
        const auto end = worldMarker(*next, scene, seconds);
        if (!start || !end) return {};
        const auto before = next-markers.begin() >= 2 && (next-2)->blend == ui::Blend::dolly
            ? worldMarker(*(next-2), scene, seconds) : std::nullopt;
        const auto after = next+1 != markers.end() && next->blend == ui::Blend::dolly
            ? worldMarker(*(next+1), scene, seconds) : std::nullopt;
        const auto shot = dolly::makeShot(before ? &*before : nullptr, *start, *end,
            after ? &*after : nullptr, defaults);
        if (!shot) return {};
        const auto pose = shot->sample(seconds);
        sampled.camera = ui::Camera::free;
        if (seconds < next->seconds) sampled.lookAt = a.lookAt;
        for (int axis = 0; axis < 3; ++axis) {
            sampled.position[axis] = float(pose.position[axis]);
            sampled.rotationDegrees[axis] = float(pose.rotationDegrees[axis]);
        }
        sampled.fieldOfView = float(pose.fieldOfView);
        if (preview) {
            auto& path = geometry.emplace().path;
            for (size_t i=0; i<path.size(); ++i)
                path[i] = shot->path.curve(double(i)/(path.size()-1));
        }
    }
    auto from = view(dollySegment ? sampled : a, scene, seconds);
    if (!from) return {};
    auto to = !dollySegment && t > 0 ? view(b, scene, seconds) : from;
    if (!to) return {};
    const auto mix = [t](float x, float y){ return (1-t)*x+t*y; };
    const auto orientation = slerp(from->rotation, to->rotation, t);
    const auto r = fc::Right(orientation), u = fc::Up(orientation), f = fc::Forward(orientation);
    const auto p = from->position, q = to->position;
    const auto resolveFocus = [&](const ui::Marker& m, const camera::Vec3& camPos) -> float {
        if (m.focusMeters > 0.f) return m.focusMeters;
        ui::TargetBinding tb = m.lookAt.entity ? m.lookAt : m.attach;
        if (tb.entity && scene.target) {
            if (auto aim = scene.target(scene.context, tb, seconds); aim && finite(aim->position)) {
                const float dx = aim->position.x - camPos[0];
                const float dy = aim->position.y - camPos[1];
                const float dz = aim->position.z - camPos[2];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (std::isfinite(dist)) return std::clamp(dist, 0.1f, 1000.f);
            }
        }
        return 5.f;
    };
    const camera::Vec3 evalPos{mix(p.x, q.x), mix(p.y, q.y), mix(p.z, q.z)};
    Sample result{{{r.x,r.y,r.z},{u.x,u.y,u.z},{-f.x,-f.y,-f.z},
        evalPos, std::clamp(dollySegment ? sampled.fieldOfView : mix(a.fieldOfView,b.fieldOfView),1.f,177.6f)},
        float(replay_rate(markers, seconds)*100), // what playback and export really do
        mix(resolveFocus(a, evalPos), resolveFocus(b, evalPos)),
        mix(a.blurPercent,b.blurPercent), mix(a.shakePercent,b.shakePercent),
        a.shakePreset,
        // Not blended: the noise runs on clip time times frequency, so late in a clip a sliding
        // frequency would race through it many times too fast.
        std::clamp(a.shakeFrequencyHz > 0.f ? a.shakeFrequencyHz : 6.f, 0.25f, 30.f),
        a.shakeSeed,
        std::max(0.0, seconds - a.seconds)};
    if (a.blend == ui::Blend::spline && t > 0) {
        const auto left = std::prev(next);
        const auto before = left != markers.begin() ? std::prev(left) : left;
        const auto after = std::next(next) != markers.end() ? std::next(next) : next;
        const auto prevPose = view(*before, scene, seconds).value_or(*from);
        const auto nextPose = view(*after, scene, seconds).value_or(*to);
        const float span = float(b.seconds - a.seconds);
        const float leftScale = span / float(b.seconds - before->seconds);
        const float rightScale = span / float(after->seconds - a.seconds);
        const float shape = tuning.profile == ui::SplineProfile::natural ? 1.f :
            std::clamp(tuning.curveShape, 0.f, 1.f);
        const float tension = 1.f - std::clamp(tuning.weight, 0.f, 1.f);
        auto component = [&](float prev, float start, float end, float afterEnd) {
            const float chord = end - start;
            float enter = (end - prev) * leftScale;
            float leave = (afterEnd - start) * rightScale;
            if (tuning.profile == ui::SplineProfile::perSegment) {
                enter = .5f * (end - prev);
                leave = .5f * (afterEnd - start);
            }
            const float m0 = tension * (chord + shape*(enter-chord));
            const float m1 = tension * (chord + shape*(leave-chord));
            const float u = 1-t;
            return start + chord*t*t*(3-2*t) + t*u*(u*m0-t*m1);
        };
        const auto l = prevPose.position, h = nextPose.position;
        result.camera.position = {component(l.x,p.x,q.x,h.x), component(l.y,p.y,q.y,h.y),
                                  component(l.z,p.z,q.z,h.z)};
        if (a.focusMeters <= 0.f || b.focusMeters <= 0.f) {
            result.focusMeters = mix(resolveFocus(a, result.camera.position),
                                     resolveFocus(b, result.camera.position));
        }
    }
    if (!camera::valid(result.camera) || !std::isfinite(result.speedPercent) ||
        !std::isfinite(result.focusMeters) || !std::isfinite(result.blurPercent) ||
        !std::isfinite(result.shakePercent)) return {};
    if (geometry) {
        geometry->eye = {p.x,p.y,p.z};
        geometry->headingRadians = std::atan2(-f.x,f.y);
        *preview = std::move(geometry);
    }
    return result;
}

namespace {
float shake_noise(std::uint32_t i) {
    i ^= i >> 16;
    i *= 0x7feb352du;
    i ^= i >> 15;
    i *= 0x846ca68bu;
    i ^= i >> 16;
    return (i >> 8) * (2.0f / 16777215.0f) - 1.0f;
}
float shake_disp(double phase, std::uint32_t seed) {
    const double whole = std::floor(phase);
    const auto index = static_cast<std::uint32_t>(
        static_cast<std::int64_t>(std::fmod(whole, 4294967296.0)));
    float t = static_cast<float>(phase - whole);
    t = t * t * (3.0f - 2.0f * t);
    const float a = shake_noise(index + seed);
    return a + t * (shake_noise(index + seed + 1u) - a);
}
} // namespace

camera::Pose apply_shake(const camera::Pose& pose, double seconds, float shakePercent,
                         std::uint32_t seed) {
    return apply_shake(pose, seconds, shakePercent, ui::ShakePreset::handheld, 6.f, seed, seconds);
}

camera::Pose apply_shake(const camera::Pose& pose, double seconds, float shakePercent,
                         ui::ShakePreset preset, float frequencyHz, std::uint32_t seed,
                         double elapsedSinceMarker) {
    if (!camera::valid(pose) || !std::isfinite(seconds) || !std::isfinite(shakePercent) ||
        shakePercent <= 0.f || preset == ui::ShakePreset::none)
        return pose;
    float strength = std::clamp(shakePercent, 0.f, 100.f) * 0.01f;
    const double elapsed = std::isfinite(elapsedSinceMarker) ? std::max(0.0, elapsedSinceMarker) : 0.0;

    // Preset motion profile: frequency (Hz), rotation weights (yaw/pitch/roll deg), translation (right/up m).
    float hz = (std::isfinite(frequencyHz) && frequencyHz >= 0.25f) ? std::clamp(frequencyHz, 0.25f, 30.f) : 6.f;
    float yawW = 1.4f, pitchW = 1.0f, rollW = 0.8f, rightW = 0.05f, upW = 0.05f;
    double clockSec = seconds;
    switch (preset) {
    case ui::ShakePreset::subtle:
        hz = 2.2f; yawW = 0.45f; pitchW = 0.35f; rollW = 0.25f; rightW = 0.015f; upW = 0.015f;
        break;
    case ui::ShakePreset::handheld:
        hz = 6.0f; yawW = 1.4f; pitchW = 1.0f; rollW = 0.8f; rightW = 0.05f; upW = 0.05f;
        break;
    case ui::ShakePreset::walking:
        hz = 2.0f; yawW = 0.7f; pitchW = 1.1f; rollW = 1.0f; rightW = 0.04f; upW = 0.08f;
        break;
    case ui::ShakePreset::running:
        hz = 3.8f; yawW = 1.3f; pitchW = 2.1f; rollW = 1.9f; rightW = 0.08f; upW = 0.14f;
        break;
    case ui::ShakePreset::vehicle:
        hz = 9.0f; yawW = 0.6f; pitchW = 0.9f; rollW = 0.6f; rightW = 0.03f; upW = 0.06f;
        break;
    case ui::ShakePreset::roughRoad:
        hz = 12.0f; yawW = 1.3f; pitchW = 1.8f; rollW = 1.5f; rightW = 0.07f; upW = 0.12f;
        break;
    case ui::ShakePreset::airTurbulence:
        hz = 4.5f; yawW = 1.6f; pitchW = 1.6f; rollW = 2.4f; rightW = 0.10f; upW = 0.12f;
        break;
    case ui::ShakePreset::drunk:
        hz = 0.9f; yawW = 2.8f; pitchW = 1.9f; rollW = 4.2f; rightW = 0.14f; upW = 0.09f;
        break;
    case ui::ShakePreset::earthquake:
        hz = 16.0f; yawW = 2.4f; pitchW = 2.2f; rollW = 2.0f; rightW = 0.16f; upW = 0.16f;
        break;
    case ui::ShakePreset::explosion: {
        // One-shot shockwave impulse decaying over ~1.4 s from marker start.
        const float env = static_cast<float>(std::exp(-elapsed * 2.8));
        if (env < 0.005f) return pose;
        strength *= env;
        clockSec = elapsed;
        hz = 20.0f; yawW = 3.8f; pitchW = 3.5f; rollW = 3.2f; rightW = 0.22f; upW = 0.24f;
        break;
    }
    case ui::ShakePreset::gunshot: {
        // Short sharp upward pitch recoil + micro-roll decaying over ~0.35 s from marker start.
        const float env = static_cast<float>(std::exp(-elapsed * 9.5));
        if (env < 0.005f) return pose;
        strength *= env;
        clockSec = elapsed;
        hz = 24.0f; yawW = 0.9f; pitchW = 2.6f; rollW = 1.4f; rightW = 0.03f; upW = 0.06f;
        break;
    }
    case ui::ShakePreset::steadicam:
        hz = 1.2f; yawW = 0.65f; pitchW = 0.45f; rollW = 0.35f; rightW = 0.03f; upW = 0.03f;
        break;
    case ui::ShakePreset::custom:
        // Custom honors user frequencyHz directly.
        yawW = 1.4f; pitchW = 1.0f; rollW = 0.8f; rightW = 0.05f; upW = 0.05f;
        break;
    default:
        break;
    }

    const double phase = clockSec * double(hz);
    float dYaw = strength * yawW * shake_disp(phase, seed ^ 0x13579bdfu);
    float dPitch = strength * pitchW * shake_disp(phase * 1.13, seed ^ 0x2468ace0u);
    float dRoll = strength * rollW * shake_disp(phase * 0.87, seed ^ 0xb5297a4du);
    float dRight = strength * rightW * shake_disp(phase * 0.95, seed ^ 0x51f23a91u);
    float dUp = strength * upW * shake_disp(phase * 1.07, seed ^ 0x9e3779b9u);
    if (preset == ui::ShakePreset::gunshot) {
        // Add directional upward muzzle-kick bias on the opening transient.
        dPitch += strength * 1.6f;
    } else if (preset == ui::ShakePreset::walking || preset == ui::ShakePreset::running) {
        // Add subtle periodic vertical gait cadence.
        const float stride = static_cast<float>(std::sin(phase * 3.14159265));
        dUp += strength * upW * 0.55f * stride;
        dRoll += strength * rollW * 0.35f * static_cast<float>(std::cos(phase * 1.5707963));
    }

    const auto& b = pose.back;
    const float h = std::hypot(b[0], b[1]);
    constexpr float deg = 57.295779513f;
    Vec3 baseAngles{deg * std::atan2(-b[2], h), 0.f, 0.f};
    if (h > 1e-5f) {
        baseAngles.z = deg * std::atan2(b[0], -b[1]);
        baseAngles.y = deg * std::atan2(-pose.right[2], pose.up[2]);
    } else {
        baseAngles.z = deg * std::atan2(pose.right[1], pose.right[0]);
    }
    const Quat baseQ = fc::FromRotation(baseAngles);
    const Quat deltaQ = fc::FromRotation({dPitch, dRoll, dYaw});
    const Quat q = fc::Normalize(fc::Multiply(baseQ, deltaQ));
    const auto r = fc::Right(q), u = fc::Up(q), f = fc::Forward(q);
    camera::Pose out{
        {r.x, r.y, r.z},
        {u.x, u.y, u.z},
        {-f.x, -f.y, -f.z},
        {
            pose.position[0] + pose.right[0] * dRight + pose.up[0] * dUp,
            pose.position[1] + pose.right[1] * dRight + pose.up[1] * dUp,
            pose.position[2] + pose.right[2] * dRight + pose.up[2] * dUp
        },
        pose.vertical_fov_degrees
    };
    return camera::valid(out) ? out : pose;
}

bool take_view(ui::Marker& marker, const float (&position)[3], const float (&rotationDegrees)[3],
               float fieldOfView, const Scene& scene, double seconds) {
    auto next = marker;
    const bool preset = marker.camera >= ui::Camera::front && marker.camera <= ui::Camera::top;
    if (preset) next.attach = marker.lookAt; // framed by hand now, but still with its subject
    next.camera = ui::Camera::free;
    next.fieldOfView = fieldOfView;
    film::V p{position[0], position[1], position[2]};
    auto r = film::angles(rotationDegrees[0], rotationDegrees[1], rotationDegrees[2]);
    if (next.attach.entity) {
        const bool smoothed = marker.film || marker.blend == ui::Blend::film;
        const auto key = marker.film.value_or(ui::FilmKey{});
        film::Subjects subjects(scene, seconds);
        const auto anchor = subjects.at(next.attach, smoothed ? std::max(film::least, double(key.followSmooth)) : 0, 0);
        if (!anchor) return false;
        const auto back = film::conj(film::ride(anchor->rotation, smoothed ? key.turn : ui::FollowTurn::full));
        p = film::rotate(back, film::operator-(p, anchor->position));
        r = film::operator*(back, r);
    }
    const auto angles = fc::ToRotation({float(r.w), float(r.x), float(r.y), float(r.z)}, rotationDegrees[1]);
    const float turned[]{angles.x, angles.y, angles.z};
    for (int i = 0; i < 3; ++i) {
        next.position[i] = float(p[i]);
        next.rotationDegrees[i] = turned[i];
    }
    // Looking at somebody levels the picture by itself. Only a roll set by hand stays.
    if (next.lookAt.entity) next.rotationDegrees[1] = rotationDegrees[1];
    marker = next;
    return true;
}

camera::Pose apply_shake(const Sample& s, double seconds) {
    auto pose = apply_shake(s.camera, seconds, s.shakePercent, s.shakePreset, s.shakeFrequencyHz,
                            s.shakeSeed, s.shakeElapsedSeconds);
    if (s.nextShake)
        pose = apply_shake(pose, seconds, s.nextShake->percent, s.nextShake->preset,
                           s.nextShake->frequencyHz, s.nextShake->seed, s.nextShake->elapsedSeconds);
    return pose;
}

namespace {
// Clip time against output time over [begin, end), where the speed goes from `from` to `to`
// along a smooth step of the output time. That choice makes the clip position a polynomial.
struct Retime {
    double begin, end, from, to;
    double output() const { return 2*(end-begin)/(from+to); }
    double source(double out) const {
        const double u = std::clamp(out/output(), 0., 1.);
        return begin + output()*(from*u + (to-from)*u*u*u*(1 - u/2));
    }
    double rate(double out) const {
        const double u = std::clamp(out/output(), 0., 1.);
        return from + (to-from)*u*u*(3-2*u);
    }
    double outputAt(double seconds) const {
        if (from == to) return (seconds-begin)/from;
        if (!(seconds > begin)) return 0;
        if (seconds >= end) return output();
        double lo = 0, hi = output(), out = hi*(seconds-begin)/(end-begin);
        for (int i = 0; i < 40; ++i) {
            const double error = source(out) - seconds;
            if (std::abs(error) < 1e-12) break;
            (error > 0 ? hi : lo) = out;
            const double next = out - error/rate(out);
            out = next > lo && next < hi ? next : (lo+hi)/2;
        }
        return out;
    }
};
Retime retime_at(const std::vector<ui::Marker>& markers, double seconds, double endSeconds) {
    const auto speed = [](const ui::Marker& m) { return std::clamp(double(m.speedPercent), 5., 200.)*.01; };
    const auto next = std::upper_bound(markers.begin(), markers.end(), seconds,
        [](double t, const ui::Marker& m) { return t < m.seconds; });
    if (next == markers.begin())
        return {seconds, next == markers.end() ? endSeconds : next->seconds, 1, 1};
    const auto& a = *std::prev(next);
    if (next == markers.end()) return {a.seconds, std::max(endSeconds, seconds), speed(a), speed(a)};
    const bool ramp = a.film ? a.film->rampSpeed : a.blend == ui::Blend::film;
    return {a.seconds, next->seconds, speed(a), ramp ? speed(*next) : speed(a)};
}
}

double replay_rate(const std::vector<ui::Marker>& markers, double seconds) {
    if (markers.empty() || !std::isfinite(seconds)) return 1;
    const auto leg = retime_at(markers, seconds, seconds+1);
    return leg.from == leg.to ? leg.from : leg.rate(leg.outputAt(seconds));
}

double retimed_duration(const std::vector<ui::Marker>& markers,
                        double startSeconds, double endSeconds) {
    if (!std::isfinite(startSeconds) || !std::isfinite(endSeconds) || endSeconds <= startSeconds)
        return 0.0;
    double total = 0;
    for (double at = startSeconds; at < endSeconds - 1e-9;) {
        const auto leg = retime_at(markers, at, endSeconds);
        const double stop = std::min(endSeconds, leg.end);
        if (stop <= at) break;
        total += leg.outputAt(stop) - leg.outputAt(at);
        at = stop;
    }
    return total;
}

double source_time_at_output(const std::vector<ui::Marker>& markers,
                             double startSeconds, double endSeconds,
                             double outputSeconds) {
    if (!std::isfinite(startSeconds) || !std::isfinite(endSeconds) || endSeconds <= startSeconds)
        return std::isfinite(startSeconds) ? startSeconds : 0.0;
    if (!std::isfinite(outputSeconds) || outputSeconds <= 0.0) return startSeconds;
    double remaining = outputSeconds;
    for (double at = startSeconds; at < endSeconds - 1e-9;) {
        const auto leg = retime_at(markers, at, endSeconds);
        const double stop = std::min(endSeconds, leg.end);
        if (stop <= at) break;
        const double begin = leg.outputAt(at), length = leg.outputAt(stop) - begin;
        if (remaining <= length) return std::min(endSeconds, leg.source(begin + remaining));
        remaining -= length;
        at = stop;
    }
    return endSeconds;
}
}
