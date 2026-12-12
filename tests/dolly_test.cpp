// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/dolly_camera.hpp"
#include <cassert>
#include <limits>

using namespace replay_editor;
int main() {
    ui::Marker a{}, b{}, c{};
    a.blend=b.blend=ui::Blend::dolly;
    b.seconds=2; c.seconds=3;
    b.position[0]=8; c.position[0]=9; c.position[1]=4;
    a.rotationDegrees[2]=170; b.rotationDegrees[2]=-170;
    ui::Snapshot timeline;
    timeline.markers={c,a,b};
    auto shot=dolly::shotAt(timeline,1).value();
    assert(shot.sample(0).position==dolly::point(a.position));
    assert(shot.sample(2).position==dolly::point(b.position));
    assert(shot.sample(1).position[1]<0);
    assert(shot.sample(1).rotationDegrees[2]==180);
    auto prev=shot.sample(0).position;
    double shortest=1e9,longest=0;
    for (int i=1; i<=40; ++i) {
        auto next=shot.sample(double(i)/20).position;
        double travel=dolly::distance(prev,next);
        shortest=std::min(shortest,travel); longest=std::max(longest,travel);
        prev=next;
    }
    assert(longest/shortest<1.01);
    assert(dolly::shotAt(timeline,2)->sample(2).position==dolly::point(b.position));
    assert(dolly::shotAt(timeline,3)->sample(3).position==dolly::point(c.position));
    assert(!dolly::shotAt(timeline,3.1) && !dolly::shotAt(timeline,-1));
    shot.settings.easeIn=shot.settings.easeOut=1;
    assert(dolly::distance(shot.sample(.5).position,shot.sample(0).position)<1.5);
    auto s=shot.sample(1);
    auto target=s.position;
    target[0]+=1; target[2]+=1;
    s=shot.sample(1,target);
    assert(std::abs(s.rotationDegrees[0]-45)<1e-6 && std::abs(s.rotationDegrees[2]+90)<1e-6);
    assert(shot.sample(1,s.position).rotationDegrees[2]==180);
    camera::Viewport v{};
    v.matrix[0][0]=v.matrix[1][1]=v.matrix[2][2]=1;
    v.planes_fov_aspect[0]=.1f; v.planes_fov_aspect[1]=100;
    v.planes_fov_aspect[2]=60; v.planes_fov_aspect[3]=1;
    assert(dolly::apply(v,s));
    const auto pose=camera::decode(v).value();
    assert(std::abs(pose.back[0]+std::sqrt(.5))<1e-5);
    assert(std::abs(pose.back[2]+std::sqrt(.5))<1e-5);
    timeline.markers={a,a};
    assert(!dolly::shotAt(timeline,0));
    b.position[0]=0;
    timeline.markers={a,b,c};
    assert(dolly::shotAt(timeline,1)->sample(1).position==dolly::point(a.position));
    timeline.markers[0].blend=ui::Blend::cut;
    assert(!dolly::shotAt(timeline,1));
    timeline.markers[1].position[0]=std::numeric_limits<float>::quiet_NaN();
    assert(!dolly::shotAt(timeline,2.5));
}
