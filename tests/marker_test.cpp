// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/markers.hpp"
#include <cassert>
#include <limits>

using namespace replay_editor;
namespace {
bool near(float a, float b) { return std::abs(a-b) < .0001f; }

std::optional<markers::Transform> movingTarget(void*, ui::TargetBinding id, double seconds) {
    if (id.entity != 9 || id.bone != 2) return {};
    return markers::Transform{{float(seconds),0,1},{0,0,90}};
}

void transitions() {
    ui::Marker a, b;
    a.camera = b.camera = ui::Camera::free;
    a.rotationDegrees[2] = 170;
    b.rotationDegrees[2] = -170;
    b.seconds = 4;
    b.position[0] = 16;
    b.speedPercent = 20;
    b.fieldOfView = 100;
    b.focusMeters = 9;
    b.blurPercent = 40;
    b.shakePercent = 80;
    assert(!markers::evaluate({},0,{}));
    assert(near(markers::evaluate({a,b},2,{})->camera.position[0],0));
    a.blend = ui::Blend::linear;
    auto mid = markers::evaluate({a,b},2,{});
    assert(mid && camera::valid(mid->camera));
    assert(near(mid->camera.position[0],8) && near(mid->camera.back[1],1));
    assert(near(mid->speedPercent,60) && near(mid->camera.vertical_fov_degrees,80));
    assert(near(mid->focusMeters,7) && near(mid->blurPercent,20) && near(mid->shakePercent,40));
    assert(near(markers::evaluate({a,b},-1,{})->camera.position[0],0));
    assert(near(markers::evaluate({a,b},6,{})->camera.position[0],16));
    a.blend = ui::Blend::smooth;
    assert(near(markers::evaluate({a,b},1,{})->camera.position[0],2.5f));
    a.blend = ui::Blend::ease;
    assert(near(markers::evaluate({a,b},1,{})->camera.position[0],1));
    a.blend = b.blend = ui::Blend::dolly;
    auto corner = b;
    corner.seconds = 5;
    corner.position[1] = 4;
    assert(markers::evaluate({a,b,corner},.01,{})->camera.position[0] > 0);
    auto curved = markers::evaluate({a,b,corner},2,{});
    assert(curved && curved->camera.position[0] > 0 && curved->camera.position[1] < 0);
    a.blend = ui::Blend::ease;
    auto last = b;
    last.position[0] = 3;
    assert(near(markers::evaluate({a,b,last},4,{})->camera.position[0],3));
    b.camera = ui::Camera::attached;
    assert(markers::evaluate({a,b},0,{}));
    assert(!markers::evaluate({a,b},1,{}));
    assert(!markers::evaluate({a},std::numeric_limits<double>::quiet_NaN(),{}));
}

void dollySpaces() {
    ui::Marker start, end;
    start.camera = ui::Camera::lookAt;
    start.attach = {9,2};
    start.lookAt = {10,0};
    start.blend = ui::Blend::dolly;
    end.camera = ui::Camera::recorded;
    end.seconds = 4;
    markers::Scene scene{markers::Transform{{10,0,1},{0,0,90}},
        [](void* context, ui::TargetBinding id, double t) -> std::optional<markers::Transform> {
            if (id.entity == 10) return markers::Transform{{0,10,1},{}};
            return movingTarget(context,id,t);
        }};
    for (double t : {0.,2.,4.}) {
        std::optional<ui::DollyPreview> preview;
        auto sample = markers::evaluate({start,end},t,scene,{},&preview);
        assert(sample && preview);
        const float expected = float(t + (10-t)*t/4);
        assert(near(sample->camera.position[0],expected) && near(float(preview->eye[0]),expected));
        assert(near(float(preview->path.front()[0]),float(t)) && near(float(preview->path.back()[0]),10));
        if (t < 4) assert(near(sample->camera.back[0],expected/std::hypot(expected,10.f)));
        else assert(near(sample->camera.back[0],1));
    }
    end.camera = ui::Camera::front;
    end.lookAt = start.attach;
    auto preset = markers::evaluate({start,end},4,scene);
    assert(preset && near(preset->camera.position[0],1) && near(preset->camera.position[2],1));
}

void targets() {
    markers::Scene scene{markers::Transform{{1,2,3},{}}, movingTarget};
    ui::Marker m;
    assert(near(markers::evaluate({m},0,scene)->camera.position[1],2));
    m.lookAt = {9,2};
    const ui::Camera modes[]{ui::Camera::front,ui::Camera::back,ui::Camera::side,ui::Camera::top};
    const camera::Vec3 offsets[]{{-3,0,0},{3,0,0},{0,3,0},{0,0,3}};
    for (int i=0; i<4; ++i) {
        m.camera = modes[i];
        auto sample = markers::evaluate({m},4,scene);
        assert(sample && camera::valid(sample->camera));
        for (int j=0; j<3; ++j) {
            const camera::Vec3 origin{4,0,1};
            assert(near(sample->camera.position[j],origin[j]+offsets[i][j]));
            assert(near(sample->camera.back[j],offsets[i][j]/3));
        }
    }
    m.camera = ui::Camera::lookAt;
    m.position[2] = 1;
    assert(near(markers::evaluate({m},4,scene)->camera.back[0],-1));
    m.lookAt = {};
    m.attach = {9,2};
    m.position[0] = 2;
    m.camera = ui::Camera::attached;
    for (double t : {2.,8.,2.}) {
        auto sample = markers::evaluate({m},t,scene);
        assert(sample && near(sample->camera.position[0],float(t)) && near(sample->camera.position[1],2));
        assert(near(sample->camera.back[0],1));
    }
    m.attach.bone = 3;
    assert(!markers::evaluate({m},4,scene));
}
}

int main() {
    transitions();
    dollySpaces();
    targets();
    ui::Marker a, b, c;
    a.camera = b.camera = c.camera = ui::Camera::free;
    a.blend = b.blend = ui::Blend::spline;
    b.seconds = 1; c.seconds = 4;
    b.position[0] = c.position[0] = 8;
    c.position[1] = 12;
    std::vector<ui::Marker> turn{a,b,c};
    const auto initial = markers::evaluate(turn,.3,{});
    assert(initial && initial->camera.position[1] < 0);
    ui::SplineSettings defaults{ui::SplineProfile::continuous,0,.8f,.2f,1};
    const auto inherited = markers::evaluate(turn,.3,{},defaults);
    assert(inherited && near(inherited->camera.position[1],0));
    assert(!near(initial->camera.position[0],inherited->camera.position[0]));
    ui::SplineSettings settings{ui::SplineProfile::continuous,1,0,0,0};
    const auto base = markers::evaluate(turn,.3,{},settings)->camera.position;
    auto adjusted = [&](float ui::SplineSettings::*field, float value) {
        auto copy = settings;
        copy.*field = value;
        return markers::evaluate(turn,.3,{},copy)->camera.position;
    };
    assert(adjusted(&ui::SplineSettings::curveShape,.25f)[1] > base[1]);
    assert(adjusted(&ui::SplineSettings::weight,.7f)[1] > base[1]);
    assert(adjusted(&ui::SplineSettings::easeIn,.6f)[0] < base[0]);
    assert(adjusted(&ui::SplineSettings::easeOut,.6f)[0] > base[0]);
    turn[0].spline = ui::SplineSettings{ui::SplineProfile::perSegment,1,0,0,0};
    const auto local = markers::evaluate(turn,.3,{},defaults);
    assert(local && local->camera.position[1] < initial->camera.position[1]);
}
