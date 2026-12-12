#pragma once
#include <array>
#include <cmath>
#include <optional>

namespace replay::bone_space {
using Vec = std::array<double, 3>;
using Rows = std::array<Vec, 4>;

// Unit quaternion in title XYZW order. Operations use unpacked XYZ values.
struct Rotation { double x{}, y{}, z{}, w{1}; };
struct Transform {
    Rotation rotation{};
    Vec translation{};
    Vec scale{1, 1, 1};
};

inline Rotation product(Rotation a, Rotation b) {
    return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
            a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
            a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,
            a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}

inline Rows affine_rows(const Transform& t) {
    auto [x,y,z,w] = t.rotation;
    Rows rows{{{1-2*(y*y+z*z), 2*(x*y+w*z), 2*(x*z-w*y)},
               {2*(x*y-w*z), 1-2*(x*x+z*z), 2*(y*z+w*x)},
               {2*(x*z+w*y), 2*(y*z-w*x), 1-2*(x*x+y*y)}, t.translation}};
    for (unsigned i=0; i<3; ++i)
        for (auto& v : rows[i]) v *= t.scale[i];
    return rows;
}

inline Vec transform_point(const Rows& rows, Vec point) {
    Vec result = rows[3];
    for (unsigned i=0; i<3; ++i)
        for (unsigned j=0; j<3; ++j) result[j] += point[i]*rows[i][j];
    return result;
}

// XYZ of the title world accessor's origin. owner_rows contains its stored
// basis XYZ and the sector-decoded world origin. The two scale offsets come
// from W of the owner's second and third basis vectors respectively.
inline Vec world_origin(Vec cache_origin, const Rows& owner_rows,
                        double xy_scale_offset, double z_scale_offset) {
    cache_origin[0] *= 1 + xy_scale_offset;
    cache_origin[1] *= 1 + xy_scale_offset;
    cache_origin[2] *= 1 + z_scale_offset;
    return transform_point(owner_rows, cache_origin);
}

// Both translations must share the same unit. The accumulated parent may
// include the cache's sentinel/root placement.
inline Transform accumulate(const Transform& parent, const Transform& local) {
    Transform bone{product(parent.rotation,local.rotation),
                   transform_point(affine_rows(parent),local.translation), local.scale};
    for (unsigned i=0; i<3; ++i) bone.scale[i] *= parent.scale[i];
    return bone;
}

inline std::optional<Transform> relative_to(const Transform& parent, const Transform& bone) {
    Rotation inv{-parent.rotation.x,-parent.rotation.y,-parent.rotation.z,parent.rotation.w};
    Vec delta{};
    for (unsigned i=0; i<3; ++i) {
        if (parent.scale[i] == 0) return std::nullopt;
        delta[i] = bone.translation[i]-parent.translation[i];
    }
    Transform local{product(inv,bone.rotation), transform_point(affine_rows(Transform{inv}),delta), bone.scale};
    for (unsigned i=0; i<3; ++i) {
        local.translation[i] /= parent.scale[i];
        local.scale[i] /= parent.scale[i];
    }
    return local;
}
}
