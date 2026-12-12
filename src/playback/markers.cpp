// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/markers.hpp"
#include "replay_editor/dolly.hpp"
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
    Sample result{{{r.x,r.y,r.z},{u.x,u.y,u.z},{-f.x,-f.y,-f.z},
        {mix(p.x,q.x),mix(p.y,q.y),mix(p.z,q.z)}, std::clamp(dollySegment ? sampled.fieldOfView : mix(a.fieldOfView,b.fieldOfView),1.f,177.6f)},
        std::clamp(mix(a.speedPercent,b.speedPercent),5.f,200.f), mix(a.focusMeters,b.focusMeters),
        mix(a.blurPercent,b.blurPercent), mix(a.shakePercent,b.shakePercent)};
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
}
