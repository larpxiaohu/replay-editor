// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/scene_camera.hpp"
#include "replay_editor/markers.hpp"
#include "replay_editor/dolly_camera.hpp"
#include "replay/freecam/main_view_camera.hpp"
#include <cassert>

using namespace replay_editor;
using namespace scene_camera;
int main() {
    const camera::Viewport native{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{0,0,0,1}},
                                  {1000,.1f,60,1.77f}};
    const FrameTag a{3,10}, b{3,11}, seek{4,11};
    ui::Marker marker;
    marker.camera = ui::Camera::free;
    marker.position[0] = 100;
    auto markerView = [&](auto& view) {
        const auto s = markers::evaluate({marker},0,{});
        return s && camera::apply_override(view,s->camera);
    };
    auto first = prepare(a,a,a,camera::title_hash,true,native,nullptr,markerView);
    assert(first && first->resetHistory && first->current.matrix[3][0] == 100);
    assert(first->previous.matrix[3][0] == 100 && native.matrix[3][0] == 0);
    // Synthetic unoccluded sphere center, horizontal frustum and near LOD.
    auto visibleNear = [](const camera::Viewport& v) {
        const auto p = camera::decode(v).value();
        const camera::Vec3 delta{104-p.position[0],10-p.position[1],-p.position[2]};
        const auto depth = -camera::dot(delta,p.back);
        const auto halfWidth = depth*std::tan(p.vertical_fov_degrees*0.00872664626)*v.planes_fov_aspect[3];
        return std::pair{depth > 0 && std::abs(camera::dot(delta,p.right)) < halfWidth,
                         camera::dot(delta,delta) < 400};
    };
    const auto [nativeVisible,nativeNear] = visibleNear(native);
    const auto [editorVisible,editorNear] = visibleNear(first->current);
    assert(!nativeVisible && !nativeNear && editorVisible && editorNear);
    auto dollyView = [](auto& v) { return dolly::apply(v,{{104,0,0},{0,0,0},80}); };
    auto next = prepare(b,b,b,camera::title_hash,true,native,&*first,dollyView);
    assert(next && !next->resetHistory && next->previous.matrix[3][0] == 100);
    assert(next->current.matrix[3][0] == 104 && next->current.planes_fov_aspect[2] == 80);
    // A stationary point at (104,10,0) is centered in the dolly view.
    // Its horizontal displacement in the marker view gives camera motion.
    assert((104-next->current.matrix[3][0])/10 == 0);
    assert((104-next->previous.matrix[3][0])/10 > .39f);
    replay::freecam::MainViewCamera freecam;
    auto freeView = [&](auto& v) {
        return freecam.prepare(v,camera::title_hash,true,true,{},{},0);
    };
    auto cut = prepare(seek,seek,seek,camera::title_hash,true,native,&*first,freeView);
    assert(cut && cut->resetHistory && cut->previous.matrix[3][0] == cut->current.matrix[3][0]);
    int calls = 0;
    auto missing = [&](auto&) { ++calls; return false; };
    assert(!prepare(a,b,a,camera::title_hash,true,native,nullptr,missing));
    assert(!prepare(a,a,b,camera::title_hash,true,native,nullptr,missing));
    assert(!prepare(a,a,a,"unknown",true,native,nullptr,missing));
    assert(!prepare(a,a,a,camera::title_hash,false,native,nullptr,missing));
    assert(calls == 0);
    assert(!prepare(a,a,a,camera::title_hash,true,native,nullptr,missing) && calls == 1);
}
