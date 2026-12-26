// SPDX-License-Identifier: GPL-3.0-only
// Ready-made camera moves: pick whom to film, pick the move. Each is a short list of ordinary
// film keys, so everything about it can be changed afterwards.
#pragma once
#include "replay_editor/editor_ui.hpp"
#include <algorithm>
#include <cmath>

namespace replay_editor::film {
enum class Move { orbit, flyBy, craneUp, chase, side, bumper, shoulder, whipPan, dollyZoom, pushIn, handheld };
inline constexpr int moveCount = 11;

struct Subject {
    ui::TargetBinding target{};             // empty: film a place instead of somebody
    bool vehicle{};
    std::array<float, 3> position{};        // where it stands (used when there is no target)
    float heading{};                        // degrees, where it faces when the move starts
};
struct Options {
    float distance{1}, height{1};           // scale of the ready-made distances and heights
    bool keepClear{true};
};

// Language key ("film.move." + name) and test name.
inline const char* name(Move move) {
    constexpr const char* names[]{"orbit", "fly_by", "crane_up", "chase", "side", "bumper", "shoulder",
                                  "whip_pan", "dolly_zoom", "push_in", "handheld"};
    return names[std::clamp(int(move), 0, moveCount-1)];
}

inline std::vector<ui::Marker> make(Move move, const Subject& subject, double start, double end, const Options& options) {
    constexpr double degrees = 57.29577951308232;
    const bool car = subject.vehicle;
    const double apart = std::clamp(double(options.distance), .2, 8.), high = std::clamp(double(options.height), .1, 8.);
    const float aimHeight = car ? .3f : .45f;
    std::vector<ui::Marker> keys;
    // `x` to the right of the subject, `y` ahead of it, `z` above its middle, in metres.
    const auto add = [&](double at, double x, double y, double z, ui::FollowTurn turn, bool look, float fov) -> ui::Marker& {
        ui::Marker m;
        m.seconds = at >= 1 ? end : std::min(end, start + (end-start)*at);
        m.camera = ui::Camera::free;
        m.blend = ui::Blend::film;
        m.fieldOfView = fov;
        m.focusMeters = 0;
        auto& f = m.film.emplace();
        f.turn = turn;
        f.followSmooth = turn == ui::FollowTurn::full ? 0.f : .35f;
        f.aimHeight = aimHeight;
        f.keepClear = options.keepClear;
        const double dx = -x, dy = -y, dz = aimHeight - z;
        const double pitch = degrees*std::atan2(dz, std::hypot(dx, dy)), yaw = degrees*std::atan2(-dx, dy);
        // A camera that does not turn with its subject still starts out from the way it faces.
        const bool fixed = turn == ui::FollowTurn::none || !subject.target.entity;
        const double h = fixed ? subject.heading/degrees : 0, c = std::cos(h), s = std::sin(h);
        m.position[0] = float(c*x - s*y);
        m.position[1] = float(s*x + c*y);
        m.position[2] = float(z);
        if (look) {
            m.rotationDegrees[0] = float(pitch);
            m.rotationDegrees[2] = float(std::remainder(yaw + h*degrees, 360.));
        } else m.rotationDegrees[2] = float(h*degrees);
        if (subject.target.entity) {
            m.attach = {subject.target.entity, 0};
            if (look) m.lookAt = subject.target;
            if (subject.target.bone && look) f.aimHeight = 0;
        } else {
            for (int i = 0; i < 3; ++i) m.position[i] += subject.position[i];
            m.focusMeters = float(std::max(.1, std::sqrt(dx*dx + dy*dy + dz*dz)));
        }
        keys.push_back(m);
        return keys.back();
    };
    using ui::FollowTurn;
    constexpr auto none = FollowTurn::none, heading = FollowTurn::heading, full = FollowTurn::full;
    switch (move) {
    case Move::orbit: {
        constexpr int legs = 8;
        const double radius = (car ? 7.5 : 3.6)*apart, z = (car ? 1.3 : .7)*high;
        const double step = 2*3.14159265358979323846/legs, reach = 4./3*std::tan(step/4)*radius;
        const double h = subject.heading/degrees;
        for (int i = 0; i <= legs; ++i) {
            const double a = i*step;
            auto& m = add(double(i)/legs, std::sin(a)*radius, -std::cos(a)*radius, z, none, true, 45);
            auto& f = *m.film;
            f.constantSpeed = true;
            f.handles = ui::HandleMode::aligned;
            // Handles along the circle, turned like the key itself.
            const double tx = std::cos(a)*reach, ty = std::sin(a)*reach;
            f.handleOut[0] = float(std::cos(h)*tx - std::sin(h)*ty);
            f.handleOut[1] = float(std::sin(h)*tx + std::cos(h)*ty);
            for (int axis = 0; axis < 2; ++axis) f.handleIn[axis] = -f.handleOut[axis];
        }
        break;
    }
    case Move::flyBy:
        add(0, -5*apart, (car ? 26 : 16)*apart, 6*high, none, true, 55);
        add(.5, -(car ? 3.4 : 2.2)*apart, 1, (car ? 1.6 : 1)*high, none, true, 65);
        add(1, 4*apart, -(car ? 20 : 13)*apart, 7*high, none, true, 55);
        for (auto& m : keys) m.film->aimLag = .15f;
        break;
    case Move::craneUp:
        add(0, 0, (car ? 6.5 : 3)*apart, car ? .2 : -.1, none, true, 45);
        add(1, 0, (car ? 9 : 5)*apart, (car ? 9 : 6.5)*high, none, true, 55);
        break;
    case Move::chase:
        add(0, .4, -(car ? 7.5 : 4)*apart, (car ? .7 : .5)*high, heading, true, 60);
        add(1, -.4, -(car ? 5.8 : 3)*apart, (car ? .5 : .3)*high, heading, true, 66);
        for (auto& m : keys) {
            m.film->aimLead = .3f;
            m.shakePreset = car ? ui::ShakePreset::vehicle : ui::ShakePreset::steadicam;
            m.shakePercent = 20;
        }
        break;
    case Move::side:
        add(0, -(car ? 4.2 : 2.4)*apart, -(car ? 3 : 1), (car ? .4 : .5)*high, heading, true, 50);
        add(1, -(car ? 3.6 : 2)*apart, car ? 2.4 : 1, (car ? .3 : .5)*high, heading, true, 50);
        for (auto& m : keys) m.film->aimLead = .1f;
        break;
    case Move::bumper:
        // Bolted on: a vehicle's nose, or a person's forehead.
        add(0, 0, car ? 2.7 : .3, car ? -.05 : .7, full, false, 78);
        add(1, 0, car ? 2.7 : .3, car ? -.05 : .7, full, false, 78);
        for (auto& m : keys) {
            m.film->keepClear = false;
            m.focusMeters = 25;
            m.shakePreset = ui::ShakePreset::vehicle;
            m.shakePercent = 15;
        }
        break;
    case Move::shoulder:
        for (int i : {0, 1}) {
            auto& m = add(i, (car ? 1 : .45), -(car ? 5.4 : 1.25)*apart, (car ? 1.7 : .72)*high, heading, false, 52);
            m.rotationDegrees[0] = car ? -8.f : -3.f;
            m.rotationDegrees[2] += car ? 5.f : 6.f;
            m.film->followSmooth = .5f;
            m.focusMeters = 12;
            m.shakePreset = ui::ShakePreset::steadicam;
            m.shakePercent = 30;
        }
        break;
    case Move::whipPan: {
        const double whip = std::min(.28, (end-start)*.2)/(end-start);
        const double x = (car ? 4.5 : 1.8)*apart, y = (car ? 6.5 : 3)*apart, z = (car ? .8 : .6)*high;
        for (double at : {0., .45, .45+whip, 1.}) {
            const bool look = at > .45;
            const float to = keys.empty() ? 0 : keys.front().rotationDegrees[2];
            auto& m = add(at, x, y, z, none, true, 45);
            if (look) continue;
            m.rotationDegrees[2] = keys.size() == 1 ? float(std::remainder(m.rotationDegrees[2] + 110, 360.)) : to;
            m.rotationDegrees[0] = 0;
            m.focusMeters = 12;
            if (subject.target.entity) m.film->focusOn = {};
            m.lookAt = {};
        }
        break;
    }
    case Move::dollyZoom: {
        const double from = (car ? 14 : 7)*apart, to = (car ? 6.5 : 2)*apart, z = (car ? .9 : .6)*high;
        const auto reach = [&](double d) { return std::hypot(d, z - aimHeight); };
        constexpr double fov = 26;
        const double wide = 2*degrees*std::atan(reach(from)/reach(to)*std::tan(fov/2/degrees));
        add(0, 0, from, z, heading, true, float(fov));
        add(1, 0, to, z, heading, true, float(std::min(110., wide)));
        for (auto& m : keys) m.film->dollyZoom = true;
        break;
    }
    case Move::pushIn:
        add(0, (car ? 1.8 : .8)*apart, (car ? 9 : 5)*apart, (car ? .9 : .6)*high, heading, true, 40);
        add(1, (car ? .8 : .2)*apart, (car ? 5.2 : 1.6)*apart, (car ? .6 : .6)*high, heading, true, 40);
        break;
    case Move::handheld:
        add(0, (car ? 4 : 1.3)*apart, (car ? 5.5 : 2.4)*apart, .65*high, heading, true, 48);
        add(.55, (car ? 3.2 : .9)*apart, (car ? 5.9 : 2.5)*apart, .55*high, heading, true, 46);
        add(1, (car ? 3.6 : 1.1)*apart, (car ? 5.2 : 2.2)*apart, .6*high, heading, true, 44);
        for (auto& m : keys) {
            m.film->aimLag = .2f;
            m.shakePreset = ui::ShakePreset::handheld;
            m.shakePercent = 35;
        }
        break;
    }
    keys.back().blend = ui::Blend::cut;
    return keys;
}

// The whole camera path with `move` in it. Keys the move covers give way, fixed ones stay.
inline std::vector<ui::Marker> place(std::vector<ui::Marker> path, std::vector<ui::Marker> move) {
    if (move.empty()) return path;
    const double first = move.front().seconds, last = move.back().seconds;
    path.erase(std::remove_if(path.begin(), path.end(), [&](const ui::Marker& m) {
        return !m.boundary && m.seconds >= first && m.seconds <= last;
    }), path.end());
    for (std::size_t i = 0; i < path.size(); ++i) {
        // The key before the move holds until the move cuts in; it must not glide into it.
        if (path[i].seconds < first && (i+1 == path.size() || path[i+1].seconds >= first))
            path[i].blend = ui::Blend::cut;
        // Two keys at one instant: the last wins, so end just before a fixed one.
        if (path[i].seconds == last) move.back().seconds = std::max(first, last - .001);
    }
    for (auto& m : move) { m.id = 0; path.push_back(m); }
    std::stable_sort(path.begin(), path.end(), [](const auto& a, const auto& b) { return a.seconds < b.seconds; });
    return path;
}
}
