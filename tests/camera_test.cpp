#include "replay_editor/camera.hpp"
#include <cassert>
#include <cstring>
#include <limits>

using namespace replay_editor::camera;

struct Fixture {
    Viewport source{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{2,3,4,1}}, {1000,.1f,65,1.8f}};
    std::int32_t index = 15;
    unsigned selector = 0xA210D14;
    unsigned calls = 0;
    bool fail_lens = false;
};

bool read_fixture(void* context, std::uint32_t address, void* out, std::size_t bytes) {
    auto& f = *static_cast<Fixture*>(context);
    ++f.calls;
    constexpr auto record = 0xA94BBB0 + 15*0x730;
    if (address == f.selector && bytes == 4) std::memcpy(out,&f.index,bytes);
    else if (address == record+0xC0 && bytes == 64) std::memcpy(out,f.source.matrix,bytes);
    else if (address == record+0x6D0 && bytes == 16 && !f.fail_lens)
        std::memcpy(out,f.source.planes_fov_aspect,bytes);
    else return false;
    return true;
}

int main() {
    Fixture f;
    assert(!read_viewport("unknown",2,&f,read_fixture) && f.calls == 0);
    auto sample = read_viewport(title_hash,2,&f,read_fixture);
    assert(sample && f.calls == 3);
    auto pose = *decode(*sample);
    assert(pose.back[1] == -1 && pose.position[2] == 4 && pose.vertical_fov_degrees == 65);
    pose.right = {0,1,0};
    pose.back = {1,0,0};
    pose.position = {17,18,19};
    pose.vertical_fov_degrees = 91;
    assert(apply_override(*sample,pose));
    assert(sample->matrix[0][1] == 1 && sample->matrix[2][0] == 1 &&
           sample->matrix[3][0] == 17 && sample->matrix[3][3] == 1);
    assert(sample->planes_fov_aspect[0] == 1000 && sample->planes_fov_aspect[2] == 91);
    auto saved = *sample;
    pose.back = {-1,0,0};
    assert(!apply_override(*sample,pose) && !std::memcmp(&saved,&*sample,sizeof(saved)));
    f.selector = 0xA210D10;
    assert(read_viewport(title_hash,0,&f,read_fixture));
    f.fail_lens = true;
    assert(!read_viewport(title_hash,0,&f,read_fixture));
    f.index = 16;
    f.calls = 0;
    assert(!read_viewport(title_hash,0,&f,read_fixture) && f.calls == 1);
    f.source.matrix[3][0] = std::numeric_limits<float>::quiet_NaN();
    assert(!decode(f.source));
}
