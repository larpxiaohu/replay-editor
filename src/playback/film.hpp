// SPDX-License-Identifier: GPL-3.0-only
// Film moves: the evaluator behind Blend::film and ui::FilmKey. Included by markers.cpp only.
//
// A move is a run of markers joined by Blend::film. Every frame it is rebuilt from the keys as
// they stand in the world at that instant (keys can ride on actors), so scrubbing, playing and
// exporting give the same picture. Why nothing jumps at a key:
//  - space: a cubic through the keys whose tangent has one direction at each key;
//  - time: distance along that curve is a separate monotone function of time with one speed at
//    each key, solved against the true arc length. Where the path has a corner, the speed is 0;
//  - turning: a quaternion curve with one angular velocity at each key, horizon held level;
//  - look-at, focus, lens and shake cross over with weights that are flat at the keys.
#pragma once
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace replay_editor::markers::film {
using V = std::array<double, 3>;
struct Q { double w{1}, x{}, y{}, z{}; };

inline constexpr double degrees = 57.29577951308232;
inline V operator+(const V& a, const V& b) { return {a[0]+b[0], a[1]+b[1], a[2]+b[2]}; }
inline V operator-(const V& a, const V& b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline V operator*(double s, const V& a) { return {s*a[0], s*a[1], s*a[2]}; }
inline double dot(const V& a, const V& b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
inline double length(const V& a) { return std::sqrt(dot(a, a)); }
inline V lerp(const V& a, const V& b, double t) { return (1-t)*a + t*b; }
inline double smooth(double x) { x = std::clamp(x, 0., 1.); return x*x*(3-2*x); }
inline bool finite(const V& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

inline Q operator*(const Q& a, const Q& b) {
    return {a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z, a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
            a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x, a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w};
}
inline Q conj(const Q& q) { return {q.w, -q.x, -q.y, -q.z}; }
inline double dot(const Q& a, const Q& b) { return a.w*b.w + a.x*b.x + a.y*b.y + a.z*b.z; }
inline Q unit(const Q& q) {
    const double n = std::sqrt(dot(q, q));
    return n > 1e-12 ? Q{q.w/n, q.x/n, q.y/n, q.z/n} : Q{};
}
inline V rotate(const Q& q, const V& v) {
    const Q r = q * Q{0, v[0], v[1], v[2]} * conj(q);
    return {r.x, r.y, r.z};
}
// Rotation vectors in radians. log takes the short way round.
inline Q exp(const V& r) {
    const double a = length(r);
    const double s = a > 1e-9 ? std::sin(a/2)/a : .5;
    return unit({std::cos(a/2), s*r[0], s*r[1], s*r[2]});
}
inline V log(Q q) {
    if (q.w < 0) q = {-q.w, -q.x, -q.y, -q.z};
    const V v{q.x, q.y, q.z};
    const double s = length(v);
    return (s > 1e-9 ? 2*std::atan2(s, q.w)/s : 2.) * v;
}
inline Q slerp(const Q& a, const Q& b, double t) { return unit(a * exp(t*log(conj(a)*b))); }
inline Q turn(int axis, double deg) {
    V r{};
    r[axis] = deg/degrees;
    return exp(r);
}
// Pitch, roll, heading in degrees, as everywhere in the editor.
inline Q angles(double pitch, double roll, double heading) {
    return unit(turn(2, heading) * turn(0, pitch) * turn(1, roll));
}
inline V forward(const Q& q) { return rotate(q, {0, 1, 0}); }
inline double level(const Q& q) { const V f = forward(q); return std::hypot(f[0], f[1]); }
inline double rollOf(const Q& q) {
    return degrees*std::atan2(-rotate(q, {1, 0, 0})[2], rotate(q, {0, 0, 1})[2]);
}
inline double headingOf(const Q& q) { const V f = forward(q); return degrees*std::atan2(-f[0], f[1]); }
inline Q lookAlong(const V& d, double roll, double fallbackHeading) {
    const double flat = std::hypot(d[0], d[1]);
    return angles(degrees*std::atan2(d[2], flat), roll,
                  flat > 1e-7 ? degrees*std::atan2(-d[0], d[1]) : fallbackHeading);
}
inline Q fromFloat(const replay::freecam::Vec3& r) { return angles(r.x, r.y, r.z); }

// ---- The subject over time.
struct Frame { V position{}; Q rotation{}; };

class Subjects {
    struct Entry { ui::TargetBinding id; int width; double shift; std::optional<Frame> frame; };
    std::vector<Entry> memo_;
    const Scene& scene_;
    double seconds_;

    std::optional<Frame> raw(ui::TargetBinding id, double t) const {
        const auto source = scene_.path && t != seconds_ ? scene_.path : scene_.target;
        if (!source) return {};
        const auto f = source(scene_.context, id, std::max(0., t));
        if (!f) return {};
        Frame out{{f->position.x, f->position.y, f->position.z}, fromFloat(f->rotation)};
        if (!finite(out.position) || !std::isfinite(out.rotation.w)) return {};
        return out;
    }
public:
    Subjects(const Scene& scene, double seconds) : scene_(scene), seconds_(seconds) {}
    // The subject `shift` seconds from now, averaged over +-`spread` seconds by a cubic B-spline.
    // The weights sit on a fixed time grid, so the result moves as smoothly as the B-spline does,
    // follows steady motion exactly, and depends on nothing but the time asked for.
    std::optional<Frame> at(ui::TargetBinding id, double spread, double shift) {
        if (!id.entity) return {};
        constexpr double tick = 1./30;
        const int width = spread > 0 ? std::clamp(int(std::lround(spread*15)), 1, 45) : 0;
        for (const auto& e : memo_)
            if (e.id.entity == id.entity && e.id.bone == id.bone && e.width == width && e.shift == shift)
                return e.frame;
        std::optional<Frame> out;
        if (!width) out = raw(id, seconds_ + shift);
        else {
            const int stride = std::max(1, width/4);
            const double step = stride*tick, scale = std::max(1, int(std::lround(double(width)/stride)))*step;
            const double centre = std::max(0., seconds_ + shift)/step;
            const auto pivotIndex = std::llround(centre);
            const auto pivot = raw(id, pivotIndex*step);
            if (pivot) {
                Frame sum{{}, {0,0,0,0}};
                double total = 0;
                const auto add = [&](long long i, const Frame& f) {
                    const double x = std::abs(centre - double(i))*step/scale;
                    const double w = x < 1 ? 2./3 - x*x + x*x*x/2 : x < 2 ? (2-x)*(2-x)*(2-x)/6 : 0;
                    total += w;
                    sum.position = sum.position + w*f.position;
                    const double s = dot(pivot->rotation, f.rotation) < 0 ? -w : w;
                    sum.rotation = {sum.rotation.w + s*f.rotation.w, sum.rotation.x + s*f.rotation.x,
                                    sum.rotation.y + s*f.rotation.y, sum.rotation.z + s*f.rotation.z};
                };
                add(pivotIndex, *pivot);
                for (int direction : {-1, 1}) {
                    Frame last = *pivot;
                    bool held = false;
                    for (long long i = pivotIndex + direction; std::abs(centre - double(i))*step < 2*scale; i += direction) {
                        if (!held && i >= 0) {
                            const auto f = raw(id, i*step);
                            // Gone, or teleported: do not smear the picture across the jump.
                            if (!f || length(f->position - last.position) > 240*step) held = true;
                            else last = *f;
                        }
                        add(i, last);
                    }
                }
                out = Frame{(1/total)*sum.position, unit(sum.rotation)};
            }
        }
        if (!out) out = raw(id, seconds_);
        memo_.push_back({id, width, shift, out});
        return out;
    }
};

// ---- Space: one leg of the path, addressed by distance.
class Leg {
    V a_{}, b_{}, c_{}, d_{}; // a + u(b + u(c + ud))
    static constexpr int pieces = 16;
    std::array<double, pieces+1> length_{};

    double speed(double u) const { return film::length(b_ + u*(2.*c_ + 3*u*d_)); }
    double arc(double u0, double u1) const {
        constexpr double x[]{0, .5384693101056831, .9061798459386640};
        constexpr double w[]{.5688888888888889, .4786286704993665, .2369268850561891};
        const double mid = (u0+u1)/2, half = (u1-u0)/2;
        double sum = w[0]*speed(mid);
        for (int i : {1, 2}) sum += w[i]*(speed(mid - half*x[i]) + speed(mid + half*x[i]));
        return sum*half;
    }
public:
    Leg() = default;
    Leg(const V& p, const V& q, const V& m, const V& n) : a_(p), b_(m) {
        const V chord = q - p;
        c_ = 3.*chord - 2.*m - n;
        d_ = m + n - 2.*chord;
        for (int i = 0; i < pieces; ++i)
            length_[i+1] = length_[i] + arc(double(i)/pieces, double(i+1)/pieces);
    }
    double total() const { return length_.back(); }
    V curve(double u) const { return a_ + u*(b_ + u*(c_ + u*d_)); }
    V at(double distance) const {
        if (!(distance > 0) || total() <= 0) return a_;
        if (distance >= total()) return curve(1);
        const int i = std::clamp(int(std::upper_bound(length_.begin(), length_.end(), distance) - length_.begin()) - 1, 0, pieces-1);
        double lo = double(i)/pieces, hi = double(i+1)/pieces;
        const double base = lo, wanted = distance - length_[i];
        double u = lo + (hi-lo)*wanted/std::max(1e-300, length_[i+1]-length_[i]);
        for (int n = 0; n < 24; ++n) {
            const double error = arc(base, u) - wanted;
            if (std::abs(error) < 1e-10*(1 + total())) break;
            (error > 0 ? hi : lo) = u;
            const double v = speed(u);
            const double next = v > 1e-12 ? u - error/v : lo - 1;
            u = next > lo && next < hi ? next : (lo+hi)/2;
        }
        return curve(u);
    }
};

// ---- Time: values with one slope at each key (no overshoot between keys).
inline double flow(double left, double right, double h0, double h1) {
    if (left*right <= 0) return 0;
    return 3*(h0+h1)/((2*h1+h0)/left + (h1+2*h0)/right);
}
inline double freeEnd(double slope, double inner) {
    const double v = (3*slope - inner)/2;
    if (v*slope <= 0) return 0;
    return std::abs(v) > 3*std::abs(slope) ? 3*slope : v;
}
inline double hermite(double y0, double y1, double m0, double m1, double h, double u) {
    const double v = 1-u;
    return y0 + (y1-y0)*u*u*(3-2*u) + h*u*v*(v*m0 - u*m1);
}

// Even speed with short soft starts and stops: distance after `t` of `whole` seconds.
struct Cruise {
    double distance{}, whole{1}, start{}, stop{};
    double at(double t) const {
        const double v = distance/(whole - (start+stop)/2);
        t = std::clamp(t, 0., whole);
        const auto ramp = [](double x) { return x*x*x*(1 - x/2); };
        if (t < start) return v*start*ramp(t/start);
        if (whole - t < stop) return distance - v*stop*ramp((whole-t)/stop);
        return v*(t - start/2);
    }
    double when(double s) const {
        double lo = 0, hi = whole;
        for (int i = 0; i < 50; ++i) (at((lo+hi)/2) < s ? lo : hi) = (lo+hi)/2;
        return (lo+hi)/2;
    }
};

// Recordings are 30 straight steps a second. Even a bolted-on camera runs through a short
// average, a few millimetres from the raw path, or it would tremble 30 times a second.
inline constexpr double least = 1./15;
inline Q ride(const Q& subject, ui::FollowTurn turning) {
    if (turning == ui::FollowTurn::none) return {};
    return turning == ui::FollowTurn::heading ? angles(0, 0, headingOf(subject)) : subject;
}

struct Key {
    const ui::Marker* marker{};
    ui::FilmKey film;
    V position{};
    Q rotation{};
    double roll{}, time{};
    V handleIn{}, handleOut{};
    std::optional<V> aim, subject; // the look-at point; what focus and dolly zoom measure to
    ui::Id subjectId{};
    V in{}, out{};                 // curve tangents
    double corner{1}, flow{1};     // 0: the path breaks here; 0: the user wants a stop here
};

inline std::optional<Key> resolve(const ui::Marker& m, const Scene& scene, Subjects& subjects) {
    Key k;
    k.marker = &m;
    k.film = m.film.value_or(ui::FilmKey{});
    const auto& f = k.film;
    const auto point = [&](ui::TargetBinding id) -> std::optional<V> {
        const auto frame = subjects.at(id, std::max(least, double(f.aimLag)), f.aimLead - f.aimLag);
        if (!frame) return {};
        return frame->position + V{0, 0, f.aimHeight};
    };
    if (m.camera == ui::Camera::recorded) {
        if (!scene.recorded) return {};
        const auto& p = scene.recorded->position;
        k.position = {p.x, p.y, p.z};
        k.rotation = fromFloat(scene.recorded->rotation);
    } else {
        k.position = {m.position[0], m.position[1], m.position[2]};
        k.rotation = angles(m.rotationDegrees[0], m.rotationDegrees[1], m.rotationDegrees[2]);
        k.roll = m.rotationDegrees[1];
        const bool preset = m.camera >= ui::Camera::front && m.camera <= ui::Camera::top;
        const auto rider = preset ? m.lookAt : m.attach;
        Q basis;
        if (preset || m.camera == ui::Camera::attached || rider.entity) {
            const auto anchor = subjects.at(rider, std::max(least, double(f.followSmooth)), 0);
            if (!anchor) return {};
            basis = ride(anchor->rotation, f.turn);
            if (preset) {
                const double d = m.presetDistanceMeters;
                if (!(d > 0)) return {};
                V offset{};
                if (m.camera == ui::Camera::side) offset[0] = d;
                else if (m.camera == ui::Camera::top) offset[2] = d;
                else offset[1] = m.camera == ui::Camera::front ? d : -d;
                k.position = rotate(angles(m.rotationDegrees[0], 0, m.rotationDegrees[2]), offset);
            }
            k.position = anchor->position + rotate(basis, k.position);
            k.rotation = unit(basis * k.rotation);
        }
        k.handleIn = rotate(basis, {f.handleIn[0], f.handleIn[1], f.handleIn[2]});
        k.handleOut = rotate(basis, {f.handleOut[0], f.handleOut[1], f.handleOut[2]});
        if (preset || m.camera == ui::Camera::lookAt || m.lookAt.entity) {
            k.aim = point(m.lookAt);
            if (!k.aim) return {};
            k.rotation = lookAlong(*k.aim - k.position, k.roll, headingOf(k.rotation));
        } else if (level(k.rotation) > .15) k.roll = rollOf(k.rotation);
    }
    if (m.camera == ui::Camera::recorded && level(k.rotation) > .15) k.roll = rollOf(k.rotation);
    const auto subject = f.focusOn.entity ? f.focusOn : m.lookAt.entity ? m.lookAt : m.attach;
    if (subject.entity) k.subject = point(subject);
    k.subjectId = subject.entity;
    if (!finite(k.position) || !std::isfinite(k.rotation.w)) return {};
    return k;
}

// The tangents of key j. The run's first and last key bend towards their neighbour.
inline void tangents(std::vector<Key>& keys, size_t first, size_t last) {
    const auto chord = [&](size_t j) { return keys[j+1].position - keys[j].position; };
    const auto direction = [](const V& v) { const double n = length(v); return n > 1e-9 ? (1/n)*v : V{}; };
    for (size_t j = first+1; j < last; ++j) {
        const V l = chord(j-1), r = chord(j);
        const double left = length(l), right = length(r);
        if (left < 1e-9 || right < 1e-9) { keys[j].in = l; keys[j].out = r; continue; }
        const double ratio = std::sqrt(left/right); // centripetal: no loops between uneven keys
        const V sum = (1/ratio)*l + ratio*r;
        keys[j].out = (1/(1+ratio))*sum;
        keys[j].in = (ratio/(1+ratio))*sum;
        // A path that doubles back comes to rest at the turning point.
        keys[j].corner = smooth((1 + dot(l, r)/(left*right))/.6);
    }
    if (last > first) {
        const V l = chord(first), r = chord(last-1);
        if (last == first+1) keys[first].out = keys[last].in = l;
        else {
            keys[first].out = 1.5*l - .5*keys[first+1].in;
            keys[last].in = 1.5*r - .5*keys[last-1].out;
        }
    }
    for (size_t j = first; j <= last; ++j) {
        auto& k = keys[j];
        if (k.film.handles == ui::HandleMode::automatic) continue;
        const double in = length(k.handleIn), out = length(k.handleOut);
        if (in < 1e-6 && out < 1e-6) continue; // not pulled out yet
        if (k.film.handles == ui::HandleMode::aligned) {
            const V d = out > 1e-6 ? direction(k.handleOut) : -1.*direction(k.handleIn);
            k.in = 3*in*d;
            k.out = 3*out*d;
            k.corner = 1;
        } else {
            k.in = -3.*k.handleIn;
            k.out = 3.*k.handleOut;
            k.corner = smooth((dot(direction(k.in), direction(k.out)) - .9999)/.00009);
        }
    }
}

// Is marker j joined to marker j+1?
inline bool joined(const std::vector<ui::Marker>& m, size_t j) {
    return m[j].blend == ui::Blend::film && j+1 < m.size() && m[j+1].seconds > m[j].seconds;
}
// The move that owns the camera at `seconds`, or nothing when another kind of blend does.
struct Run { size_t first, last, leg; };
inline std::optional<Run> runAt(const std::vector<ui::Marker>& m, double seconds) {
    size_t at = 0;
    while (at+1 < m.size() && m[at+1].seconds <= seconds) ++at;
    Run r{at, at, at};
    while (r.first && joined(m, r.first-1)) --r.first;
    while (joined(m, r.last)) ++r.last;
    if (r.first == r.last && (!m[at].film || (m[at].blend != ui::Blend::cut && m[at].blend != ui::Blend::film)))
        return {};
    if (at == r.last && at+1 < m.size() && m[at].blend != ui::Blend::cut && m[at].blend != ui::Blend::film)
        return {}; // the last key hands over to an older kind of blend
    return r;
}

struct Trace {
    Leg leg;                 // the leg under the playhead, for the preview
    V position{};            // where the path itself goes, before keeping clear
    std::optional<V> pivot;  // the subject the camera is pulled towards
    ui::Id subject{};
    double clear{};          // 0..1, how much this part of the move keeps clear
};

// The camera moved towards its subject until nothing stands between, and above the ground.
struct Clearance { double pull{1}; };

inline void keepClear(V& position, const Trace& trace, const Clearance& clearance, const Scene& scene,
                      Subjects& subjects, double seconds) {
    if (!(trace.clear > 0) || !trace.pivot) return;
    position = lerp(position, lerp(*trace.pivot, position, clearance.pull), trace.clear);
    if (!scene.feet) return;
    const auto root = subjects.at({trace.subject, 0}, .2, 0);
    const auto feet = root ? scene.feet(scene.context, trace.subject, seconds) : std::nullopt;
    if (!feet) return;
    // Known only where the subject stands, so it stops counting some metres away. The maximum is rounded.
    constexpr double margin = .3, soft = .15;
    const double lowest = root->position[2] - *feet + margin, over = position[2] - lowest;
    const double away = std::hypot(position[0]-root->position[0], position[1]-root->position[1]);
    const double lift = (std::sqrt(over*over + 4*soft*soft) - over)/2;
    position[2] += lift*trace.clear*(1 - smooth((away-8)/8));
}

inline std::optional<Sample> evaluate(const std::vector<ui::Marker>& markers, const Run& run,
                                      double seconds, const Scene& scene, const Clearance& clearance, Trace& trace) {
    Subjects subjects(scene, seconds);
    bool constant = false, realTime = false, zoom = false;
    for (size_t j = run.first; j <= run.last; ++j) {
        const auto& f = markers[j].film;
        if (!f) continue;
        constant |= f->constantSpeed; realTime |= f->realTime; zoom |= f->dollyZoom;
    }
    // The lens can only hold a subject that every key of the move has.
    for (size_t j = run.first; j <= run.last; ++j)
        zoom = zoom && (markers[j].lookAt.entity || markers[j].attach.entity ||
                        (markers[j].film && markers[j].film->focusOn.entity));
    // Two keys either side of the leg settle its shape and speed. Even speed needs the whole run.
    size_t lo = run.first, hi = run.last;
    const size_t legAt = std::min(run.leg, run.last > run.first ? run.last-1 : run.last);
    if (!constant) {
        lo = std::max(lo, legAt >= 2 ? legAt-2 : 0);
        hi = std::min(hi, legAt+3);
    }
    std::vector<Key> keys;
    keys.reserve(hi-lo+1);
    const auto clock = [&](double t) {
        return realTime ? retimed_duration(markers, markers[run.first].seconds, t) : t - markers[run.first].seconds;
    };
    for (size_t j = lo; j <= hi; ++j) {
        auto k = resolve(markers[j], scene, subjects);
        if (!k) return {};
        const bool end = j == run.first || j == run.last;
        k->time = clock(markers[j].seconds);
        k->flow = 1 - (k->film.slow < 0 ? (end ? 1. : 0.) : std::min(1., double(k->film.slow)));
        keys.push_back(std::move(*k));
    }
    const size_t n = keys.size();
    tangents(keys, 0, n-1);
    double now = clock(std::clamp(seconds, markers[run.first].seconds, markers[run.last].seconds));

    size_t i = legAt - lo;      // the leg under the playhead: keys[i] .. keys[i+1]
    double u = 0;               // time inside it, 0..1
    V position = keys[i].position;
    if (n > 1) {
        std::vector<Leg> legs(n-1);
        // Outermost window legs have half-known tangents. Nothing below reads them.
        for (size_t j = 0; j+1 < n; ++j)
            legs[j] = Leg(keys[j].position, keys[j+1].position, keys[j].out, keys[j+1].in);
        const auto span = [&](size_t j) { return keys[j+1].time - keys[j].time; };
        double travelled = 0;
        if (constant) {
            // Even speed between stops; the keys between are passed when the camera gets there.
            const auto stop = [&](size_t j) {
                return j == 0 || j == n-1 || keys[j].flow < .001 || keys[j].corner < .5 ||
                    legs[j-1].total() < 1e-6 || legs[j].total() < 1e-6;
            };
            const auto ramp = [&](size_t j, double soft) {
                return keys[j].flow*keys[j].corner > .999 && (j == 0 || j == n-1) ? 0. : soft;
            };
            // Every stretch gets its new key times: the slopes at a stop look at both sides of it.
            const size_t under = i;
            for (size_t from = 0, to = 0; from+1 < n; from = to) {
                for (to = from+1; !stop(to);) ++to;
                Cruise cruise;
                for (size_t j = from; j < to; ++j) cruise.distance += legs[j].total();
                cruise.whole = keys[to].time - keys[from].time;
                const double soft = std::min(.6, cruise.whole/4);
                cruise.start = ramp(from, soft);
                cruise.stop = ramp(to, soft);
                const double begin = keys[from].time;
                double passed = 0;
                for (size_t j = from+1; j < to; ++j) {
                    passed += legs[j-1].total();
                    keys[j].time = begin + cruise.when(passed);
                }
                if (under < from || under >= to) continue;
                i = from;
                while (i+1 < to && now >= keys[i+1].time) ++i;
                travelled = cruise.at(now - begin);
                for (size_t j = from; j < i; ++j) travelled -= legs[j].total();
            }
            travelled = std::clamp(travelled, 0., legs[i].total());
        }
        const double h = span(i);
        u = std::clamp((now - keys[i].time)/h, 0., 1.);
        // One speed per key, for the distance, the lens and every other plain number.
        const auto slope = [&](size_t j, auto step, double brake) {
            double s = 0;
            if (n == 2) s = step(0)/span(0);
            else if (j > 0 && j+1 < n) s = flow(step(j-1)/span(j-1), step(j)/span(j), span(j-1), span(j));
            else if (j == 0) s = freeEnd(step(0)/span(0), flow(step(0)/span(0), step(1)/span(1), span(0), span(1)));
            else s = freeEnd(step(n-2)/span(n-2), flow(step(n-3)/span(n-3), step(n-2)/span(n-2), span(n-3), span(n-2)));
            return s*brake;
        };
        if (!constant) {
            const auto step = [&](size_t j) { return legs[j].total(); };
            travelled = hermite(0, legs[i].total(), slope(i, step, keys[i].flow*keys[i].corner),
                                slope(i+1, step, keys[i+1].flow*keys[i+1].corner), h, u);
        }
        position = legs[i].at(travelled);
        trace.leg = legs[i];
        trace.position = position;

        const auto channel = [&](auto value) {
            const auto step = [&](size_t j) { return value(j+1) - value(j); };
            return hermite(value(i), value(i+1), slope(i, step, keys[i].flow), slope(i+1, step, keys[i+1].flow), h, u);
        };
        // Turning. The angular velocity at a key is the no-overshoot average of its two legs, per
        // camera axis; both legs' rotation vectors read the same in the frame of the key between.
        const auto rate = [&](size_t j) {
            V w{};
            const auto leg = [&](size_t a) { return log(conj(keys[a].rotation)*keys[a+1].rotation); };
            const V left = j ? leg(j-1) : V{}, right = j+1 < n ? leg(j) : V{};
            for (int axis = 0; axis < 3; ++axis) {
                if (j && j+1 < n) w[axis] = flow(left[axis]/span(j-1), right[axis]/span(j), span(j-1), span(j));
                else w[axis] = j ? left[axis]/span(j-1) : right[axis]/span(j);
            }
            return keys[j].flow*w;
        };
        const V enter = (h/3)*rate(i), leave = (h/3)*rate(i+1);
        const double v = 1-u;
        Q rotation = keys[i].rotation * exp((1-v*v*v)*enter)
            * exp(u*u*(3-2*u)*log(exp(-1.*enter)*conj(keys[i].rotation)*keys[i+1].rotation*exp(-1.*leave)))
            * exp(u*u*u*leave);
        rotation = unit(rotation);
        // The roll goes from key to key by itself; a plain rotation would tilt the horizon halfway.
        const auto rollStep = [&](size_t j) { return std::remainder(keys[j+1].roll - keys[j].roll, 360.); };
        const double roll = hermite(keys[i].roll, keys[i].roll + rollStep(i), slope(i, rollStep, keys[i].flow),
                                    slope(i+1, rollStep, keys[i+1].flow), h, u);
        const double x = smooth(u);
        const auto &a = keys[i], &b = keys[i+1];
        const auto between = [&](const std::optional<V>& p, const std::optional<V>& q) -> std::optional<V> {
            if (p && q) return lerp(*p, *q, x);
            return p ? p : q;
        };
        const auto subject = between(a.subject, b.subject);
        trace.pivot = subject;
        trace.subject = a.subject ? a.subjectId : b.subjectId;
        trace.clear = (a.film.keepClear ? 1-x : 0) + (b.film.keepClear ? x : 0);
        keepClear(position, trace, clearance, scene, subjects, seconds);
        const auto straighten = [&](Q q) {
            const double tilt = std::remainder(roll - rollOf(q), 360.);
            const double w = smooth((level(q) - .15)/.35)*(1 - smooth((std::abs(tilt) - 90)/90));
            return unit(q * turn(1, w*tilt));
        };
        rotation = straighten(rotation);
        if (const auto aim = between(a.aim, b.aim)) {
            const Q look = lookAlong(*aim - position, roll, headingOf(rotation));
            const double w = a.aim && b.aim ? 1. : a.aim ? 1-x : x;
            rotation = w >= 1 ? look : straighten(slerp(rotation, look, w));
        }
        double fov = channel([&](size_t j) { return double(keys[j].marker->fieldOfView); });
        if (zoom && subject && std::all_of(keys.begin(), keys.end(), [](const Key& k) { return k.subject.has_value(); })) {
            // Slide the width of the picture at the subject instead of the angle.
            const double wide = channel([&](size_t j) {
                return std::log(std::max(.05, length(*keys[j].subject - keys[j].position)) *
                    std::tan(std::clamp(double(keys[j].marker->fieldOfView), 1., 177.)/2/degrees));
            });
            fov = 2*degrees*std::atan(std::exp(wide)/std::max(.05, length(*subject - position)));
        }
        const auto focus = [&](const Key& k) {
            if (k.marker->focusMeters > 0) return double(k.marker->focusMeters);
            return k.subject ? std::clamp(length(*k.subject - position), .1, 1000.) : 5.;
        };
        const auto mix = [x](double p, double q) { return (1-x)*p + x*q; };
        Sample s{};
        const V r = rotate(rotation, {1,0,0}), up = rotate(rotation, {0,0,1}), f = forward(rotation);
        const auto vec = [](const V& p) { return replay_editor::camera::Vec3{float(p[0]), float(p[1]), float(p[2])}; };
        s.camera = {vec(r), vec(up), vec(-1.*f), vec(position), float(std::clamp(fov, 1., 177.6))};
        s.focusMeters = float(mix(focus(a), focus(b)));
        s.blurPercent = float(mix(a.marker->blurPercent, b.marker->blurPercent));
        // Two shakes cross over. Bending one into the other would race through its noise.
        const auto &p = *a.marker, &q = *b.marker;
        const auto shake = [&](const ui::Marker& m) {
            return ShakeLayer{m.shakePercent, m.shakePreset, m.shakeFrequencyHz > 0 ? m.shakeFrequencyHz : 6.f,
                              m.shakeSeed, std::max(0., seconds - m.seconds)};
        };
        auto first = shake(p), second = shake(q);
        const bool oneShot = q.shakePreset == ui::ShakePreset::explosion || q.shakePreset == ui::ShakePreset::gunshot;
        if (p.shakePreset == q.shakePreset && p.shakeSeed == q.shakeSeed &&
            first.frequencyHz == second.frequencyHz && !oneShot) {
            first.percent = float(mix(p.shakePercent, q.shakePercent));
        } else {
            first.percent *= float(1-x);
            second.percent *= float(oneShot && u < 1 ? 0 : x);
            if (second.percent > 0) s.nextShake = second;
        }
        s.shakePercent = first.percent; s.shakePreset = first.preset; s.shakeFrequencyHz = first.frequencyHz;
        s.shakeSeed = first.seed; s.shakeElapsedSeconds = first.elapsedSeconds;
        return s;
    }
    // A single key that holds.
    auto& k = keys.front();
    const auto& m = *k.marker;
    trace.position = k.position;
    trace.pivot = k.subject;
    trace.subject = k.subjectId;
    trace.clear = k.film.keepClear ? 1 : 0;
    keepClear(k.position, trace, clearance, scene, subjects, seconds);
    if (k.aim) k.rotation = lookAlong(*k.aim - k.position, k.roll, headingOf(k.rotation));
    Sample s{};
    const auto vec = [](const V& p) { return replay_editor::camera::Vec3{float(p[0]), float(p[1]), float(p[2])}; };
    s.camera = {vec(rotate(k.rotation, {1,0,0})), vec(rotate(k.rotation, {0,0,1})), vec(-1.*forward(k.rotation)),
                vec(k.position), std::clamp(m.fieldOfView, 1.f, 177.6f)};
    s.focusMeters = m.focusMeters > 0 ? m.focusMeters :
        k.subject ? float(std::clamp(length(*k.subject - k.position), .1, 1000.)) : 5.f;
    s.blurPercent = m.blurPercent;
    s.shakePercent = m.shakePercent; s.shakePreset = m.shakePreset;
    s.shakeFrequencyHz = m.shakeFrequencyHz > 0 ? m.shakeFrequencyHz : 6.f;
    s.shakeSeed = m.shakeSeed; s.shakeElapsedSeconds = std::max(0., seconds - m.seconds);
    return s;
}

// What stands in the way, looked up on a fixed grid of times around the playhead: the lowest
// free distance of the neighbourhood, blended by a B-spline. So the camera starts to move in
// before the obstacle arrives and never jumps, although obstacles come and go at once.
inline std::optional<Sample> camera(const std::vector<ui::Marker>& markers, const Run& run,
                                    double seconds, const Scene& scene, Trace& trace) {
    Clearance clearance;
    const bool wanted = scene.sweep && std::any_of(markers.begin()+run.first, markers.begin()+run.last+1,
        [](const ui::Marker& m) { return m.film && m.film->keepClear; });
    if (wanted) {
        constexpr double step = .2;
        constexpr double radius = .3, nearest = .6;
        const double centre = seconds/step;
        const auto floor = static_cast<long long>(std::floor(centre));
        std::array<double, 8> open;
        for (int n = 0; n < 8; ++n) {
            open[n] = 1;
            const double t = std::max(0., (floor-3+n)*step);
            Trace there;
            // Ahead and behind may lie past the next key.
            Run then = run;
            for (then.leg = run.first; then.leg < run.last && markers[then.leg+1].seconds <= t;) ++then.leg;
            if (!evaluate(markers, then, t, scene, {}, there) || !there.pivot || !(there.clear > 0)) continue;
            const double distance = length(there.position - *there.pivot);
            if (distance <= nearest) continue;
            const auto vec = [](const V& p) { return replay_editor::camera::Vec3{float(p[0]), float(p[1]), float(p[2])}; };
            const float reach = scene.sweep(scene.context, there.subject, t, vec(*there.pivot), vec(there.position), float(radius));
            open[n] = std::clamp(double(reach), nearest/distance, 1.);
        }
        clearance.pull = 0;
        for (int k = 2; k < 6; ++k) {
            const double x = std::abs(centre - double(floor-3+k));
            const double w = x < 1 ? 2./3 - x*x + x*x*x/2 : x < 2 ? (2-x)*(2-x)*(2-x)/6 : 0;
            clearance.pull += w*(*std::min_element(open.begin()+k-2, open.begin()+k+3));
        }
    }
    return evaluate(markers, run, seconds, scene, clearance, trace);
}
}
