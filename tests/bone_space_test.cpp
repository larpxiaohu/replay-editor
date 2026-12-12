#include "replay/bone_space.hpp"
#include <cassert>
using namespace replay::bone_space;
void near(Vec actual, Vec expected) {
    for (unsigned i=0; i<3; ++i) assert(std::abs(actual[i]-expected[i]) < 1e-10);
}
int main() {
    const double s = std::sqrt(0.5);
    Transform parent{{0,0,s,s},{10,20,30},{2,3,-4}};
    Transform child{{s,0,0,s},{1,2,3},{3,2,0.5}};
    auto pose = accumulate(parent,child);
    near(pose.translation,{4,22,18});
    near(pose.scale,{6,6,-2});
    auto rows = affine_rows(pose);
    near(rows[0],{0,6,0});
    near(rows[1],{0,0,6});
    near(rows[2],{-2,0,0});
    Rows owner{{{0,1,0},{-1,0,0},{0,0,1},{-63,99,3}}};
    near(world_origin(pose.translation,owner,1,-0.5),{-107,107,12});
    auto decoded = relative_to(parent,pose);
    assert(decoded);
    for (unsigned i=0; i<4; ++i) near(affine_rows(*decoded)[i],affine_rows(child)[i]);
    parent.scale[0] = 0;
    assert(!relative_to(parent,pose));
}
