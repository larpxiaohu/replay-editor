// SPDX-License-Identifier: GPL-3.0-only
#include "replay/freecam/controller.hpp"
#include <cassert>
using namespace replay::freecam;

static void checkMovementLimits() {
    constexpr float dt = 1.f / 60.f;
    World world;
    Settings settings;
    State state;
    world.recordedFocus = Vec3{10, -4, 2};
    settings.focusRadius = 2;
    state.position = *world.recordedFocus;
    Input input;
    input.moveRight = 1;
    const auto first = Step(state, input, settings, dt, &world);
    assert(first.speed > 0 && first.speed < settings.baseSpeed);
    assert(Step(state, input, settings, dt, &world).speed > first.speed);
    for (int i = 0; i < 120; ++i) Step(state, input, settings, dt, &world);
    auto report = Step(state, input, settings, dt, &world);
    assert(report.rangeLimited && std::abs(state.position.x - 12) < 1e-4f);
    assert(std::abs(state.velocity.x) < 1e-5f);
    input.moveRight = -1;
    Step(state, input, settings, dt, &world);
    assert(state.position.x < 12);
    world.recordedFocus = Vec3{-3, 0, 0};
    settings.focusRadius = 0;
    Step(state, {}, settings, dt, &world);
    assert(state.position.x == -3 && state.position.y == 0 && state.position.z == 0);

    world.recordedFocus.reset();
    input = {};
    input.moveUp = -1;
    settings.clampGround = true;
    world.ground = [](float, float, float, float& z) { z = 1; return true; };
    report = Step(state, input, settings, dt, &world);
    assert(report.groundLimited && !report.walked);
    assert(state.position.z == 1 + settings.groundClearance && state.velocity.z == 0);
    input.moveUp = 1;
    Step(state, input, settings, dt, &world);
    assert(state.position.z > 1 + settings.groundClearance);

    settings.collision = true;
    world.sweep = [](const Vec3&, const Vec3& to, float radius, Vec3& hit, Vec3& normal) {
        hit = {};
        normal = {-1,0,0};
        return to.x > -radius;
    };
    input = {};
    input.moveRight = input.moveForward = 1;
    for (int i = 0; i < 180; ++i) report = Step(state, input, settings, dt, &world);
    assert(report.collided && state.position.x <= -settings.collisionRadius);
    assert(state.position.y > 4 && state.velocity.x == 0);
    settings.fastSpeed = 8;
    settings.slowFactor = 0.5f;
    settings.speedScale = 0.75f;
    input.fast = input.slow = true;
    for (int i = 0; i < 180; ++i) report = Step(state, input, settings, dt, nullptr);
    assert(std::abs(report.speed - 3.f) < 1e-4f);
    const float beforeRelease = report.speed;
    report = Step(state, {}, settings, dt, nullptr);
    assert(report.speed > 0 && report.speed < beforeRelease);
}

int main() {
    checkMovementLimits();
    camera::Viewport live{};
    live.planes_fov_aspect[0] = 0.1f;
    live.planes_fov_aspect[1] = 1000.f;
    live.planes_fov_aspect[2] = 60.f;
    live.planes_fov_aspect[3] = 1.78f;
    auto q = FromRotation({20.f, -18.f, 124.f});
    auto r = Right(q), u = Up(q), f = Forward(q);
    const float basis[3][3] = {{r.x,r.y,r.z},{u.x,u.y,u.z},{-f.x,-f.y,-f.z}};
    for (int i=0;i<3;++i)
        for (int j=0;j<3;++j) live.matrix[i][j]=basis[i][j];
    live.matrix[3][0]=15.f;
    Controller controller;
    assert(controller.toggle(live));
    auto frame = live;
    assert(controller.update(frame, {}, {}, 0.f));
    for (int i=0;i<4;++i)
        for (int j=0;j<4;++j) assert(std::abs(frame.matrix[i][j]-live.matrix[i][j])<1e-4f);
    std::array<bool,256> keys{};
    keys['W']=true;
    const auto input = keyboard(keys,0,0);
    for (int i=0;i<60;++i) {
        frame = live;
        assert(controller.update(frame,input,{},1.f/60.f));
    }
    const float forwardDistance = (frame.matrix[3][0]-15.f)*f.x +
        frame.matrix[3][1]*f.y + frame.matrix[3][2]*f.z;
    assert(forwardDistance > 4.f);
    assert(!controller.toggle(live));
    frame = live;
    assert(!controller.update(frame,input,{},1.f));
    assert(frame.matrix[3][0]==15.f);
    assert(controller.toggle(live));
    frame = {};
    assert(!controller.update(frame,input,{},1.f));
    assert(!controller.active());

    // At the end of the world the camera stops, and comes away from there.
    camera::Pose far{{1,0,0},{0,0,1},{0,-1,0},{0,15990.f,30.f},60.f};
    assert(controller.start(far));
    Settings fast;
    fast.baseSpeed = 600.f;
    std::optional<camera::Pose> at;
    for (int i=0;i<120;++i) at = controller.advance(input,fast,1.f/60.f);
    assert(at && at->position[1]==camera::world_limit && std::abs(at->position[2]-30.f)<1e-3f);
    keys['W']=false; keys['S']=true;
    for (int i=0;i<60;++i) at = controller.advance(keyboard(keys,0,0),fast,1.f/60.f);
    assert(at && at->position[1]<15800.f);
}
