// SPDX-License-Identifier: GPL-3.0-only
// Film moves by numbers: nothing may jump at any key, not the place, the speed, the turning or the lens.
#include "controller/camera_path.hpp"
#include "replay_editor/film_moves.hpp"
#include "replay_editor/markers.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

using namespace replay_editor;
namespace {
using D3 = std::array<double, 3>;
#define CHECK(ok, ...) do { if (!(ok)) { std::printf("FAILED %s:%d %s | ", __FILE__, __LINE__, #ok); \
    std::printf(__VA_ARGS__); std::printf("\n"); std::exit(1); } } while (0)

// A rider that accelerates, turns and bobs, recorded in straight steps 30 times a second.
markers::Transform rider(double t) {
    return {{float(6*t + .8*std::sin(2*t)), float(3*std::sin(.7*t)), float(1 + .2*std::sin(5*t))},
            {float(4*std::sin(3*t)), float(3*std::sin(2*t)), float(-80 + 25*std::sin(.7*t))}};
}
markers::Transform recorded(double t) {
    const double at = t*30, i = std::floor(at), f = at - i;
    const auto a = rider(i/30), b = rider((i+1)/30);
    const auto mix = [f](float x, float y) { return float(x + f*(double(y)-x)); };
    return {{mix(a.position.x,b.position.x), mix(a.position.y,b.position.y), mix(a.position.z,b.position.z)},
            {mix(a.rotation.x,b.rotation.x), mix(a.rotation.y,b.rotation.y), mix(a.rotation.z,b.rotation.z)}};
}
markers::Scene scene() {
    markers::Scene s;
    s.recorded = markers::Transform{{3, -9, 2}, {-5, 0, 10}};
    s.target = [](void*, ui::TargetBinding id, double t) -> std::optional<markers::Transform> {
        if (id.entity == 1) return recorded(t);
        if (id.entity == 2) return markers::Transform{{0, 4, 1}, {}};
        return {};
    };
    return s;
}

struct State { D3 p{}, right{}, back{}; double fov{}, focus{}, rate{}; };
State at(const std::vector<ui::Marker>& m, double t, const markers::Scene& sc) {
    const auto s = markers::evaluate(m, t, sc);
    CHECK(s, "no camera at %.6f", t);
    State o;
    for (int i = 0; i < 3; ++i) {
        o.p[i] = s->camera.position[i]; o.right[i] = s->camera.right[i]; o.back[i] = s->camera.back[i];
    }
    o.fov = s->camera.vertical_fov_degrees; o.focus = s->focusMeters; o.rate = s->speedPercent;
    return o;
}
double gap(const D3& a, const D3& b) { return std::hypot(a[0]-b[0], a[1]-b[1], a[2]-b[2]); }

struct Jump { double place{}, speed{}, turn{}, lens{}, focus{}, rate{}; };
// The difference between the rates just after and just before `t`, and the plain step across it.
Jump jumpAt(const std::vector<ui::Marker>& m, double t, const markers::Scene& sc, double h) {
    const auto a = at(m, t-h, sc), b = at(m, t, sc), c = at(m, t+h, sc);
    const auto before = at(m, t-1e-7, sc);
    const auto kink = [&](const D3& x, const D3& y, const D3& z) {
        D3 v{};
        for (int i = 0; i < 3; ++i) v[i] = (z[i] - 2*y[i] + x[i])/h;
        return std::hypot(v[0], v[1], v[2]);
    };
    return {gap(before.p, b.p), kink(a.p, b.p, c.p), std::max(kink(a.right, b.right, c.right), kink(a.back, b.back, c.back)),
            std::abs(c.fov - 2*b.fov + a.fov)/h, std::abs(c.focus - 2*b.focus + a.focus)/h, std::abs(before.rate - b.rate)};
}

ui::Marker key(double t, float x, float y, float z, float pitch = 0, float roll = 0, float yaw = 0) {
    ui::Marker m;
    m.id = ui::Id(1 + t*1000);
    m.seconds = t;
    m.camera = ui::Camera::free;
    m.blend = ui::Blend::film;
    m.position[0] = x; m.position[1] = y; m.position[2] = z;
    m.rotationDegrees[0] = pitch; m.rotationDegrees[1] = roll; m.rotationDegrees[2] = yaw;
    m.film.emplace();
    return m;
}

Jump worst;
void smoothAtKeys(const char* name, const std::vector<ui::Marker>& m, const markers::Scene& sc) {
    // A quick but round bend shrinks with the step it is measured over. A corner would stay.
    constexpr double h = 2e-3;
    for (const auto& k : m) {
        if (k.seconds < h) continue;
        auto j = jumpAt(m, k.seconds, sc, h);
        const auto fine = jumpAt(m, k.seconds, sc, h/4);
        // What is left when the step goes to nothing.
        const auto limit = [](double wide, double narrow) { return std::max(0., narrow - std::max(0., wide - narrow)/3); };
        j.speed = limit(j.speed, fine.speed);
        j.turn = limit(j.turn, fine.turn);
        j.lens = limit(j.lens, fine.lens);
        j.focus = limit(j.focus, fine.focus);
        const double speed = gap(at(m, k.seconds-h, sc).p, at(m, k.seconds+h, sc).p)/(2*h);
        CHECK(j.place < 2e-4, "%s: place jumps %.6f m at %.3f", name, j.place, k.seconds);
        CHECK(j.speed < .05 + .01*speed, "%s: speed jumps %.4f m/s at %.3f (going %.2f)", name, j.speed, k.seconds, speed);
        CHECK(j.turn < .03, "%s: turning jumps %.4f rad/s at %.3f", name, j.turn, k.seconds);
        CHECK(j.lens < 1.5, "%s: lens jumps %.4f deg/s at %.3f", name, j.lens, k.seconds);
        CHECK(j.focus < .3 + .03*speed, "%s: focus jumps %.4f m/s at %.3f", name, j.focus, k.seconds);
        CHECK(j.rate < .01, "%s: replay speed jumps %.4f %% at %.3f", name, j.rate, k.seconds);
        worst.place = std::max(worst.place, j.place); worst.speed = std::max(worst.speed, j.speed);
        worst.turn = std::max(worst.turn, j.turn); worst.lens = std::max(worst.lens, j.lens);
        worst.focus = std::max(worst.focus, j.focus); worst.rate = std::max(worst.rate, j.rate);
    }
}

void throughKeys() {
    const auto sc = scene();
    std::vector<ui::Marker> m{key(0,0,0,2), key(1,4,1,2,-10,0,40), key(3,9,-3,4,5,0,170), key(3.5f,9,-4,4,0,0,-170), key(6,2,-8,3,-20,10,-90)};
    for (const auto& k : m) {
        const auto s = at(m, k.seconds, sc);
        CHECK(gap(s.p, {k.position[0],k.position[1],k.position[2]}) < 1e-4, "misses the key at %.2f", k.seconds);
    }
    smoothAtKeys("plain path", m, sc);
    // The older blends do jump. If this stops being true the measuring is blind.
    auto old = m;
    for (auto& k : old) { k.blend = ui::Blend::linear; k.film.reset(); }
    CHECK(jumpAt(old, 1, sc, 2e-3).speed > 1, "the measure does not see a jerk");
    // At rest before the first and after the last key.
    CHECK(gap(at(m, 0, sc).p, at(m, .01, sc).p) < .001, "starts with a jerk");
    CHECK(gap(at(m, 5.99, sc).p, at(m, 6, sc).p) < .001, "ends with a jerk");
    CHECK(gap(at(m, 6, sc).p, at(m, 9, sc).p) < 1e-6, "drifts after the end");
    // 170 to -170 degrees is a turn of 20, not of 340.
    CHECK(at(m, 3.25, sc).back[1] > .9, "turned the long way round");
}

void horizon() {
    // Looking 40 degrees down and turning 160: a plain rotation blend would tilt the picture.
    std::vector<ui::Marker> m{key(0,0,0,5,-40,0,0), key(2,3,0,5,-40,0,160), key(4,3,3,5,-40,0,300)};
    double tilt = 0;
    for (double t = 0; t <= 4; t += .01) tilt = std::max(tilt, std::abs(at(m, t, {}).right[2]));
    CHECK(tilt < .002, "horizon tilts by %.4f", tilt);
    // A wanted roll arrives and stays between its keys.
    m[1].rotationDegrees[1] = 20;
    const auto half = at(m, 1, {});
    CHECK(half.right[2] < -.1 && half.right[2] > -.3, "roll %.3f", half.right[2]);
    smoothAtKeys("roll", m, {});
    // Straight up and over the top: no spin, no jump.
    std::vector<ui::Marker> up{key(0,0,0,0,60,0,0), key(1,0,0,0,89,0,0), key(2,0,0,0,60,0,20)};
    smoothAtKeys("steep", up, {});
}

void evenSpeed() {
    // Very uneven key times and distances.
    std::vector<ui::Marker> m{key(0,0,0,2), key(.5,10,0,2,0,0,-30), key(4,12,5,3,0,0,60), key(6,0,9,2,-10,0,120), key(8,-6,2,2,0,0,180)};
    m[2].film->constantSpeed = true;
    double low = 1e9, high = 0;
    for (double t = .7; t < 7.3; t += .01) {
        const double v = gap(at(m, t+.001, {}).p, at(m, t-.001, {}).p)/.002;
        low = std::min(low, v); high = std::max(high, v);
    }
    CHECK((high-low)/high < .01, "speed runs from %.4f to %.4f", low, high);
    std::printf("even speed: %.4f to %.4f m/s\n", low, high);
    // No jerk where it passes a key, whenever that now is.
    double turn = 0, kink = 0;
    for (double t = .01; t < 7.99; t += .005) { const auto j = jumpAt(m, t, {}, 2e-3); turn = std::max(turn, j.turn); kink = std::max(kink, j.speed); }
    CHECK(kink < .3 && turn < .06, "even speed kinks %.4f m/s %.4f rad/s", kink, turn);
    for (const auto& k : m) {
        double near = 1e9;
        for (double t = 0; t <= 8; t += .002) near = std::min(near, gap(at(m, t, {}).p, {k.position[0],k.position[1],k.position[2]}));
        CHECK(near < .02, "even speed leaves out the key at %.2f (%.3f m)", k.seconds, near);
    }
    // Standing at one place (a pan) inside an even move keeps its time.
    m.insert(m.begin()+3, key(5,12,5,3,0,0,100));
    CHECK(gap(at(m, 4.5, {}).p, {12,5,3}) < 1e-4, "the pan moves");
}

void corners() {
    // There and back: the camera must rest at the turning point.
    std::vector<ui::Marker> m{key(0,0,0,2), key(2,6,0,2), key(4,0,0,2)};
    smoothAtKeys("there and back", m, {});
    // Handles pulled apart make a corner. Speed 0 there, still no jump.
    m[1].film->handles = ui::HandleMode::broken;
    m[1].film->handleIn[0] = -2; m[1].film->handleOut[1] = 2;
    smoothAtKeys("broken handles", m, {});
    m[2].position[1] = 7;
    m[1].film->handles = ui::HandleMode::aligned;
    smoothAtKeys("aligned handles", m, {});
    const auto a = at(m, 1.99, {}), b = at(m, 2.01, {});
    CHECK(b.p[1] - a.p[1] > .01 && std::abs(b.p[0]-a.p[0]) < .01, "the handle does not steer");
    // A full stop on demand.
    m[1].film->slow = 1;
    CHECK(gap(at(m, 1.995, {}).p, at(m, 2.005, {}).p) < 1e-3, "does not stop");
}

void subjects() {
    const auto sc = scene();
    // Look-at with lead and lag on a moving subject.
    auto a = key(0,0,-8,2), b = key(4,20,-8,2);
    a.lookAt = b.lookAt = {1,0};
    const auto aimError = [&](double t, double shift) {
        const auto s = at({a,b}, t, sc);
        const auto p = rider(t+shift).position;
        const D3 d{p.x-s.p[0], p.y-s.p[1], p.z-s.p[2]};
        const double n = std::hypot(d[0], d[1], d[2]);
        return std::acos(std::clamp(-(d[0]*s.back[0]+d[1]*s.back[1]+d[2]*s.back[2])/n, -1., 1.))*57.3;
    };
    CHECK(aimError(2, 0) < .5, "look-at misses by %.2f degrees", aimError(2,0));
    a.film->aimLead = b.film->aimLead = .5f;
    CHECK(aimError(2, .5) < .5 && aimError(2, 0) > 3, "lead: %.2f / %.2f", aimError(2,.5), aimError(2,0));
    a.film->aimLead = b.film->aimLead = 0;
    a.film->aimLag = b.film->aimLag = .4f;
    CHECK(aimError(2, -.4) < 2 && aimError(2, 0) > 2, "lag: %.2f / %.2f", aimError(2,-.4), aimError(2,0));
    // From one subject to another, to none, and to the game's own camera.
    std::vector<ui::Marker> m{key(0,0,-8,2), key(2,5,-9,3), key(4,9,-6,2,0,0,30), key(6,3,-9,2)};
    m[0].lookAt = {1,0}; m[1].lookAt = {2,0}; m[3].camera = ui::Camera::recorded;
    m[0].focusMeters = m[1].focusMeters = 0; m[2].focusMeters = 12;
    m[1].film->focusOn = {1,0};
    m[0].fieldOfView = 30; m[2].fieldOfView = 80;
    smoothAtKeys("changing subjects", m, sc);
    CHECK(std::abs(at(m, 0, sc).focus - 8.1) < .3, "focus %.2f", at(m,0,sc).focus);
    // Riding on the subject, three ways.
    for (auto turn : {ui::FollowTurn::full, ui::FollowTurn::heading, ui::FollowTurn::none}) {
        std::vector<ui::Marker> ride{key(1,0,-5,1.5f,-10), key(3,3,-3,1,-5,0,40), key(5,0,6,1,0,0,180)};
        for (auto& k : ride) { k.attach = {1,0}; k.film->turn = turn; k.film->followSmooth = .3f; }
        smoothAtKeys("riding", ride, sc);
        const auto s = at(ride, 1, sc);
        const auto r = rider(1);
        const double d = gap(s.p, {r.position.x, r.position.y, r.position.z});
        CHECK(std::abs(d - 5.22) < .15, "distance to the subject %.3f", d);
        if (turn != ui::FollowTurn::full) CHECK(std::abs(s.right[2]) < 1e-3, "the subject tilts the horizon");
    }
}

void lens() {
    // Dolly zoom: the picture at the subject keeps its width while the camera comes nearer.
    std::vector<ui::Marker> m{key(0,0,-12,1), key(1.5,0,-9,1), key(3,0,0,1)};
    const double width = 16*std::tan(20/57.29578/2);
    for (auto& k : m) {
        k.lookAt = {2,0};
        k.film->dollyZoom = true;
        k.fieldOfView = float(2*57.29578*std::atan(width/(4 - k.position[1])));
    }
    for (double t = 0; t <= 3; t += .05) {
        const auto s = at(m, t, scene());
        const double now = (4 - s.p[1])*std::tan(s.fov/57.29578/2);
        CHECK(std::abs(now/width - 1) < .002, "dolly zoom breathes: %.4f of %.4f at %.2f", now, width, t);
    }
    smoothAtKeys("dolly zoom", m, scene());
}

void ramps() {
    std::vector<ui::Marker> m{key(0,0,0,2), key(2,5,0,2), key(4,10,3,2), key(6,15,0,2)};
    m[1].speedPercent = 20; m[2].speedPercent = 20;
    smoothAtKeys("speed ramp", m, {});
    // Clip time <-> film time are each other's inverse, and additive.
    const double all = markers::retimed_duration(m, 0, 6);
    CHECK(std::abs(all - (4/1.2 + 10 + 4/1.2)) < 1e-9, "film length %.6f", all);
    double last = 0;
    for (double out = .05; out < all; out += .05) {
        const double t = markers::source_time_at_output(m, 0, 6, out);
        CHECK(t > last, "time stands still at %.2f", out);
        CHECK(std::abs(markers::retimed_duration(m, 0, t) - out) < 1e-7, "not inverse at %.2f", out);
        const double rate = (markers::source_time_at_output(m,0,6,out+1e-5) - markers::source_time_at_output(m,0,6,out-1e-5))/2e-5;
        CHECK(out < .06 || std::abs(rate - markers::replay_rate(m, t)) < 1e-3, "rate at %.2f", out);
        last = t;
    }
    // Real time: the world slows to a fifth, the camera glides on at an even pace.
    for (auto& k : m) k.film->realTime = k.film->constantSpeed = true;
    double low = 1e9, high = 0;
    for (double out = 1; out < all-1; out += .05) {
        const double v = gap(at(m, markers::source_time_at_output(m,0,6,out+.005), {}).p,
                             at(m, markers::source_time_at_output(m,0,6,out-.005), {}).p)/.01;
        low = std::min(low, v); high = std::max(high, v);
    }
    CHECK((high-low)/high < .01, "real-time pace %.4f to %.4f", low, high);
    smoothAtKeys("real time", m, {});
}

void shakes() {
    std::vector<ui::Marker> m{key(0,0,0,2), key(2,0,.01f,2), key(4,0,.02f,2)};
    m[0].shakePercent = 60; m[0].shakePreset = ui::ShakePreset::handheld;
    m[1].shakePercent = 80; m[1].shakePreset = ui::ShakePreset::vehicle;
    m[2].shakePercent = 100; m[2].shakePreset = ui::ShakePreset::explosion;
    const auto pose = [&](double t) { return markers::apply_shake(*markers::evaluate(m, t, {}), t); };
    for (double t : {2., 4.}) {
        const auto a = pose(t-1e-6), b = pose(t);
        double d = 0;
        for (int i = 0; i < 3; ++i) d = std::max(d, double(std::abs(a.back[i]-b.back[i])));
        if (t == 2.) CHECK(d < 1e-3, "shake jumps by %.5f", d);
        else CHECK(d > 1e-3, "the explosion must hit at its own key");
    }
}

void keepingClear() {
    // A post passes between the camera and the subject from t=2 to t=2.5.
    auto a = key(0,0,-6,2), b = key(5,2,-6,2);
    a.lookAt = b.lookAt = {2,0};
    a.film->keepClear = b.film->keepClear = true;
    auto sc = scene();
    static bool blocked;
    blocked = false;
    sc.sweep = [](void*, ui::Id subject, double t, const camera::Vec3&, const camera::Vec3&, float) {
        CHECK(subject == 2, "wrong subject");
        const bool hit = t > 2 && t < 2.5;
        blocked |= hit;
        return hit ? .4f : 1.f;
    };
    const auto distance = [&](double t) { return gap(at({a,b}, t, sc).p, {0,4,1}); };
    CHECK(distance(1) > 9.9 && distance(4) > 9.9, "pulls in without a reason");
    for (double t = 2.05; t < 2.5; t += .05) CHECK(distance(t) < 4.4, "blocked at %.2f (%.2f m)", t, distance(t));
    CHECK(blocked, "never asked");
    double kink = 0;
    for (double t = 1; t < 4; t += .005) kink = std::max(kink, jumpAt({a,b}, t, sc, 2e-3).speed);
    CHECK(kink < .4, "jerk of %.3f m/s while pulling in", kink);
    // The same with a key just before the post: what waits behind a key is seen in time too.
    auto middle = key(1.95, .78f,-6,2);
    middle.lookAt = {2,0};
    middle.film->keepClear = true;
    const std::vector<ui::Marker> three{a, middle, b};
    kink = 0;
    for (double t = 1; t < 4; t += .005) kink = std::max(kink, jumpAt(three, t, sc, 2e-3).speed);
    CHECK(kink < .4, "jerk of %.3f m/s at a key while pulling in", kink);
    smoothAtKeys("pulling in at a key", three, sc);
    // The post stands beside the second half only: it is asked for with the place the camera has there.
    static bool reached;
    reached = false;
    sc.sweep = [](void*, ui::Id, double t, const camera::Vec3&, const camera::Vec3& to, float) {
        if (t > 2.3 && to[0] < .85f) CHECK(false, "looked ahead with an old place %.3f at %.2f", to[0], t);
        reached |= t > 2.3;
        return 1.f;
    };
    at(three, 1.9, sc);
    CHECK(reached, "does not look past the key");
    // Never below the ground the subject stands on.
    sc.sweep = nullptr;
    sc.feet = [](void*, ui::Id, double) { return std::optional<float>(1.f); };
    b.position[2] = -5;
    b.position[1] = -2;
    double lowest = 1e9;
    for (double t = 0; t <= 5; t += .02) lowest = std::min(lowest, at({a,b}, t, sc).p[2]);
    CHECK(lowest >= .29, "under the ground: %.3f", lowest);
}

void moves() {
    const auto sc = scene();
    for (int kind = 0; kind < film::moveCount; ++kind) {
        for (bool vehicle : {false, true}) {
            film::Subject subject;
            subject.target = {1,0};
            subject.vehicle = vehicle;
            const auto m = film::make(film::Move(kind), subject, 1, 5, {});
            CHECK(!m.empty() && m.front().seconds == 1, "move %d", kind);
            for (size_t i = 1; i < m.size(); ++i) CHECK(m[i].seconds > m[i-1].seconds && m[i].seconds <= 5, "move %d", kind);
            smoothAtKeys(film::name(film::Move(kind)), m, sc);
            for (double t = 1; t <= 5; t += .1) {
                const auto s = at(m, t, sc);
                const auto r = rider(t).position;
                const double d = gap(s.p, {r.x, r.y, r.z});
                CHECK(d < 60 && (d > .5 || film::Move(kind) == film::Move::bumper), "%s: %.2f m from the subject", film::name(film::Move(kind)), d);
            }
        }
        // Without anyone recorded: round a point in front of the camera.
        film::Subject here;
        here.position = {5, 6, 1};
        here.heading = 30;
        const auto m = film::make(film::Move(kind), here, 0, 4, {});
        CHECK(!m.empty() && markers::evaluate(m, 2, {}), "%s needs a subject", film::name(film::Move(kind)));
        smoothAtKeys(film::name(film::Move(kind)), m, {});
    }
    // The last key sits exactly on the end asked for, whatever the numbers: a hair later is outside the clip.
    for (int ms = 1003; ms < 20000; ms += 37)
        for (int kind = 0; kind < film::moveCount; ++kind) {
            const auto m = film::make(film::Move(kind), {}, ms*.001/7, ms*.001, {});
            CHECK(m.back().seconds == ms*.001, "%s ends at %.17g", film::name(film::Move(kind)), m.back().seconds);
            for (const auto& k : m) CHECK(k.seconds <= ms*.001, "%s leaves the clip", film::name(film::Move(kind)));
        }
    // An orbit is a circle at an even speed.
    film::Subject still;
    still.target = {2,0};
    const auto orbit = film::make(film::Move::orbit, still, 0, 8, {});
    double low = 1e9, high = 0;
    for (double t = 0; t <= 8; t += .02) {
        const auto p = at(orbit, t, sc).p;
        const double r = std::hypot(p[0], p[1]-4);
        low = std::min(low, r); high = std::max(high, r);
    }
    CHECK((high-low)/high < .003, "the orbit's radius runs from %.4f to %.4f", low, high);
    std::printf("orbit radius: %.4f to %.4f m\n", low, high);
}

void editing() {
    const auto sc = scene();
    // A key takes over the free camera's view, whatever it rides on.
    for (auto turn : {ui::FollowTurn::full, ui::FollowTurn::heading, ui::FollowTurn::none}) {
        auto k = key(2, 0,0,0);
        k.attach = {1,0};
        k.film->turn = turn;
        k.film->followSmooth = .3f;
        const float place[]{14, -3, 2.5f}, view[]{-12, 4, 70};
        CHECK(markers::take_view(k, place, view, 33, sc, 2), "no view");
        const auto got = at({k}, 2, sc), want = at({key(2, 14,-3,2.5f, -12,4,70)}, 2, sc);
        CHECK(gap(got.p, want.p) < 1e-3 && gap(got.back, want.back) < 1e-4 && gap(got.right, want.right) < 1e-4 &&
              got.fov == 33, "the view moved by %.5f m, %.5f", gap(got.p, want.p), gap(got.back, want.back));
    }
    // A new move leaves the rest of the path alone, and does not glide in from the key before.
    std::vector<ui::Marker> path{key(0,0,0,0), key(1,1,0,0), key(2,2,0,0), key(5,5,0,0), key(9,9,0,0)};
    path.back().boundary = true;
    film::Subject subject;
    subject.target = {2,0};
    const auto with = film::place(path, film::make(film::Move::pushIn, subject, 1.5, 9, {}));
    CHECK(with.size() == 5 && with[1].blend == ui::Blend::cut && with[2].seconds == 1.5 && with[2].id == 0, "placing");
    CHECK(with[3].seconds < 9 && with[4].boundary, "the end key gave way");
    // The line to draw: every key on it, no line across a cut, a little work per frame.
    replay::controller::CameraPathBuilder builder;
    path[1].blend = ui::Blend::cut;
    path.back().id = 77;
    for (size_t i = 0; i+1 < path.size(); ++i) path[i].id = i+1;
    const ui::CameraPath* line{};
    int frames = 0;
    do {
        line = builder.update(path, {}, nullptr, [&](double) { return sc; }, [](double) { return true; }, std::chrono::microseconds(0));
        CHECK(line && ++frames < 2000, "the line never ends");
    } while (!builder.complete());
    CHECK(frames > 5 && line->keys.size() == path.size(), "%d frames, %zu keys", frames, line->keys.size());
    int cuts = 0;
    for (size_t i = 1; i < line->points.size(); ++i) {
        const auto &a = line->points[i-1], &b = line->points[i];
        CHECK(b.seconds >= a.seconds, "the line runs backwards");
        cuts += b.cut;
        if (!b.cut) CHECK(gap(a.position, b.position) < .5, "a hole in the line at %.2f", b.seconds);
    }
    CHECK(cuts == 1, "%d cuts", cuts);
    path[0].position[0] = 3;
    builder.update(path, {}, nullptr, [&](double) { return sc; }, [](double) { return true; });
    CHECK(line->points.front().position[0] == 3, "an edit does not show");
    // A part of the clip that is still being read holds up the line and not the picture; one
    // that never comes holds it up for a while only.
    path[0].position[0] = 4;
    double here = 0;
    const auto drawn = [&] {
        const auto* l = builder.update(path, {}, nullptr, [&](double) { return sc; }, [&](double t) { return t <= here; }, std::chrono::seconds(1));
        return l->points.empty() ? -1. : l->points.back().seconds;
    };
    for (int i = 0; i < 100; ++i) CHECK(drawn() == 0, "the line did not wait");
    here = 2;
    CHECK(drawn() == 2, "the line did not go on");
    for (int i = 0; i < 260; ++i) drawn();
    CHECK(drawn() > 2, "the line waits for ever");
    CHECK(!replay::controller::CameraPathBuilder::rides(path), "free keys need nothing of the clip");
    path[1].lookAt = {2,0};
    CHECK(replay::controller::CameraPathBuilder::rides(path), "a key that looks at somebody does");
}

void anything() {
    std::mt19937 random(8);
    const auto real = [&](double a, double b) { return float(a + (b-a)*double(random())/4294967295.); };
    const auto sc = scene();
    for (int n = 0; n < 400; ++n) {
        std::vector<ui::Marker> m;
        double t = real(0, 1);
        const int count = 2 + random()%6;
        const bool constant = random()%4 == 0, realTime = random()%4 == 0, zoom = random()%6 == 0;
        for (int i = 0; i < count; ++i) {
            auto k = key(t, real(-8,8), real(-14,-4), real(1,5), real(-30,30), 0, real(-180,180));
            k.id = i+1;
            t += real(.7, 2.5);
            k.fieldOfView = real(30, 80);
            k.speedPercent = real(20, 200);
            k.focusMeters = random()%2 ? 0 : real(2, 20);
            auto& f = *k.film;
            f.constantSpeed = constant; f.realTime = realTime; f.dollyZoom = zoom;
            if (random()%4 == 0 && i && i+1 < count) f.slow = real(0, 1); // the ends rest
            if (random()%3 == 0) k.lookAt = {2, 0};
            if (random()%5 == 0) { k.attach = {1, 0}; f.turn = ui::FollowTurn(random()%3); f.followSmooth = real(.1,.6); }
            if (random()%4 == 0) {
                f.handles = random()%2 ? ui::HandleMode::aligned : ui::HandleMode::broken;
                for (int axis = 0; axis < 3; ++axis) { f.handleOut[axis] = real(-2,2); f.handleIn[axis] = real(-2,2); }
            }
            m.push_back(k);
        }
        // Whatever the keys are, the place never jumps, at a key or between.
        for (double x = m.front().seconds; x < m.back().seconds; x += .05)
            CHECK(gap(at(m, x, sc).p, at(m, x+1e-6, sc).p) < 1e-3, "random path %d jumps at %.3f", n, x);
        for (size_t i = 0; i < m.size(); ++i) {
            const double at0 = m[i].seconds;
            const auto coarse = jumpAt(m, at0, sc, 4e-3), fine = jumpAt(m, at0, sc, 1e-3);
            CHECK(fine.place < 1e-3, "random path %d, key %zu: place %.5f", n, i, fine.place);
            if (fine.lens > .3 + .55*coarse.lens || fine.speed > .05 + .55*coarse.speed || fine.turn > .02 + .55*coarse.turn) {
                for (const auto& k : m) std::printf("  t %.3f pos %.2f %.2f %.2f fov %.1f focus %.1f look %d ride %d turn %d slow %.2f handles %d even %d real %d zoom %d\n",
                    k.seconds, k.position[0], k.position[1], k.position[2], k.fieldOfView, k.focusMeters, int(k.lookAt.entity),
                    int(k.attach.entity), int(k.film->turn), k.film->slow, int(k.film->handles), k.film->constantSpeed, k.film->realTime, k.film->dollyZoom);
                for (int s = -3; s <= 3; ++s) std::printf("  %+d ms fov %.5f place %.5f\n", s, at(m, at0+s*.001, sc).fov, at(m, at0+s*.001, sc).p[0]);
            }
            // A bend shrinks with the step, a jerk does not. (Floats leave about 0.02 of noise.)
            CHECK(fine.speed < .05 + .55*coarse.speed, "random path %d, key %zu: speed %.4f after %.4f", n, i, fine.speed, coarse.speed);
            CHECK(fine.turn < .02 + .55*coarse.turn, "random path %d, key %zu: turn %.4f after %.4f", n, i, fine.turn, coarse.turn);
            CHECK(fine.lens < .3 + .55*coarse.lens, "random path %d, key %zu: lens %.4f after %.4f", n, i, fine.lens, coarse.lens);
        }
    }
}

void cost() {
    std::vector<ui::Marker> m;
    for (int i = 0; i < 20; ++i) {
        auto k = key(i, float(i%5), float(-5-i%3), 2);
        k.lookAt = k.attach = {1,0};
        k.film->constantSpeed = true; k.film->followSmooth = .3f; k.film->aimLag = .3f;
        m.push_back(k);
    }
    const auto sc = scene();
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) at(m, i*.019, sc);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now()-begin).count()/1000;
    std::printf("one frame of a 20-key even-speed ride: %.1f us\n", us);
    CHECK(us < 2000, "too slow: %.0f us", us);
}
}

int main() {
    throughKeys();
    horizon();
    evenSpeed();
    corners();
    subjects();
    lens();
    ramps();
    shakes();
    keepingClear();
    moves();
    editing();
    std::printf("largest at any key: place %.6f m, speed %.4f m/s, turn %.4f rad/s, lens %.4f deg/s, focus %.4f m/s, replay speed %.4f %%\n",
                worst.place, worst.speed, worst.turn, worst.lens, worst.focus, worst.rate);
    anything();
    cost();
    std::puts("film moves passed");
}
