// SPDX-License-Identifier: GPL-3.0-only
#include "replay/freecam/main_view_camera.hpp"
#include <cassert>
#include <cstring>
using namespace replay::freecam;

int main() {
    const camera::Viewport native{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{12,23,34,1}},
                                  {1000,0.1f,60,1.77f}};
    for (char key : {'D','W','E'}) {
        MainViewCamera session;
        std::array<bool,256> keys{};
        keys[key] = true;
        const auto input = keyboard(keys,0,0);
        camera::Viewport frame{};
        for (int i=0;i<120;++i) {
            frame = native;
            assert(session.prepare(frame,camera::title_hash,true,i==0,input,{},1.f/60));
        }
        const int movingAxis = key=='D' ? 0 : key=='W' ? 1 : 2;
        for (int axis=0;axis<3;++axis) {
            const float distance = frame.matrix[3][axis]-native.matrix[3][axis];
            if (axis==movingAxis) assert(distance>9 && distance<10);
            else assert(std::abs(distance)<0.0001f);
        }
        assert(!std::memcmp(frame.planes_fov_aspect,native.planes_fov_aspect,
                            sizeof(frame.planes_fov_aspect)));
        frame=native;
        assert(!session.prepare(frame,camera::title_hash,true,true,input,{},0));
        assert(!std::memcmp(&frame,&native,sizeof(frame)));
        assert(session.prepare(frame,camera::title_hash,true,true,input,{},0));
        assert(!session.prepare(frame,camera::title_hash,false,false,input,{},0));
        assert(!session.prepare(frame,camera::title_hash,true,false,input,{},0));
        assert(!session.prepare(frame,"unknown",true,true,input,{},0));
    }
}
