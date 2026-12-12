// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "replay_editor/editor_ui.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace replay_editor::dolly {
using Point = std::array<double, 3>;

struct Sample {
    Point position{}, rotationDegrees{}; // pitch, roll, heading (Z up, +Y forward)
    double fieldOfView{};
};

inline Point point(const float (&p)[3]) { return {p[0], p[1], p[2]}; }
inline double distance(const Point& a, const Point& b) {
    return std::hypot(a[0]-b[0], a[1]-b[1], a[2]-b[2]);
}

// One outgoing dolly blend. The endpoint timing belongs to the timeline. Adjacent
// dolly blends share a tangent direction, but their authored durations may differ.
class Segment {
    Point a_, b_, startTangent_{}, endTangent_{};
    std::array<double, 129> length_{};
public:
    Segment(Point before, Point a, Point b, Point after) : a_(a), b_(b) {
        const double span = distance(a,b);
        const double left = distance(before,a), right = distance(b,after);
        for (int i=0; i<3; ++i) {
            const double chord = b[i]-a[i];
            // Centripetal Catmull-Rom, one-sided derivatives at run boundaries.
            const auto tangent = [&](double adjacent, double delta) {
                if (span == 0) return 0.;
                if (adjacent == 0) return chord;
                const double ratio = std::sqrt(adjacent/span);
                return (delta/ratio + ratio*chord)/(1+ratio);
            };
            startTangent_[i] = tangent(left, a[i]-before[i]);
            endTangent_[i] = tangent(right, after[i]-b[i]);
        }
        Point previous = a;
        for (size_t i=1; i<length_.size(); ++i) {
            const Point next = curve(double(i)/(length_.size()-1));
            length_[i] = length_[i-1]+distance(previous,next);
            previous = next;
        }
    }
    Point curve(double t) const {
        Point p{};
        const double u = 1-t;
        for (int i=0; i<3; ++i)
            p[i] = u*u*(1+2*t)*a_[i] + t*t*(3-2*t)*b_[i]
                 + t*u*(u*startTangent_[i]-t*endTangent_[i]);
        return p;
    }
    Point atDistanceFraction(double f) const {
        if (!(f>0) || length_.back()==0) return a_;
        if (f>=1) return b_;
        const double target = f*length_.back();
        const auto upper = std::lower_bound(length_.begin()+1,length_.end(),target);
        const size_t i = size_t(upper-length_.begin());
        const double local = (target-length_[i-1])/(length_[i]-length_[i-1]);
        return curve((double(i-1)+local)/(length_.size()-1));
    }
};

struct Shot {
    Segment path;
    ui::Marker start, end;
    ui::SplineSettings settings;

    // Supply the outgoing marker's entity/bone position at the sample time.
    Sample sample(double seconds, std::optional<Point> target = {}) const {
        const double t = std::clamp((seconds-start.seconds)/(end.seconds-start.seconds),0.,1.);
        const double in = std::clamp(double(settings.easeIn),0.,1.);
        const double out = std::clamp(double(settings.easeOut),0.,1.);
        const double f = t + t*(1-t)*(out*t-in*(1-t));
        Sample s{path.atDistanceFraction(f)};
        for (int i=0; i<3; ++i)
            s.rotationDegrees[i] = start.rotationDegrees[i] +
                f*std::remainder(double(end.rotationDegrees[i])-start.rotationDegrees[i],360.);
        s.fieldOfView = start.fieldOfView + f*(end.fieldOfView-start.fieldOfView);
        if (target && distance(*target,s.position)>1e-8) {
            const double dx=(*target)[0]-s.position[0], dy=(*target)[1]-s.position[1];
            const double horizontal=std::hypot(dx,dy);
            constexpr double degrees=57.29577951308232;
            s.rotationDegrees[0]=degrees*std::atan2((*target)[2]-s.position[2],horizontal);
            if (horizontal>1e-8) s.rotationDegrees[2]=degrees*std::atan2(-dx,dy);
        }
        return s;
    }
};

inline std::optional<Shot> makeShot(const ui::Marker* previous, const ui::Marker& a,
                                    const ui::Marker& b, const ui::Marker* following,
                                    ui::SplineSettings defaults) {
    if (a.blend!=ui::Blend::dolly || !(b.seconds>a.seconds)) return {};
    Point before=point(a.position), after=point(b.position);
    if (previous && previous->blend==ui::Blend::dolly && previous->seconds<a.seconds)
        before=point(previous->position);
    if (following && b.blend==ui::Blend::dolly && following->seconds>b.seconds)
        after=point(following->position);
    for (const auto p : {before, point(a.position), point(b.position), after})
        for (auto component : p) if (!std::isfinite(component)) return {};
    return Shot{Segment(before,point(a.position),point(b.position),after),
                a,b,a.spline.value_or(defaults)};
}

inline std::optional<Shot> shotAt(const ui::Snapshot& snapshot, double seconds) {
    std::vector<const ui::Marker*> markers;
    for (const auto& m : snapshot.markers)
        if (std::isfinite(m.seconds)) markers.push_back(&m);
    std::stable_sort(markers.begin(),markers.end(),[](auto a, auto b){return a->seconds<b->seconds;});
    auto it = std::upper_bound(markers.begin(),markers.end(),seconds,
        [](double t, auto m){return t<m->seconds;});
    if (!std::isfinite(seconds) || it==markers.begin()) return {};
    // Display the terminal pose at the final key.
    if (it==markers.end()) {
        if (markers.size()<2 || seconds!=markers.back()->seconds) return {};
        --it;
    }
    return makeShot(it-markers.begin()>=2 ? *(it-2) : nullptr, **(it-1), **it,
                    it+1!=markers.end() ? *(it+1) : nullptr, snapshot.splineDefaults);
}
} // namespace replay_editor::dolly
