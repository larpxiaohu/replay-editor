#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace replay_editor::camera {

using Vec3 = std::array<float, 3>;
// Camera to world. Forward is the negative back axis.
struct Pose {
    Vec3 right, up, back, position;
    float vertical_fov_degrees;
};

struct Viewport {
    float matrix[4][4];
    float planes_fov_aspect[4];
};

// The title's world ends at 16,384 m each way, which is also the host's limit for everything it
// places. A camera asks the title for the streets around it, so it stays inside: a minute of fast
// flight leads out, and so can the camera keys of a damaged clip.
inline constexpr float world_limit = 16000.f;
inline Vec3 inside_world(Vec3 p) {
    for (float& v : p) v = v > world_limit ? world_limit : v < -world_limit ? -world_limit : v;
    return p;
}

inline double dot(const Vec3& a, const Vec3& b) {
    return double(a[0])*b[0] + double(a[1])*b[1] + double(a[2])*b[2];
}

inline bool valid(const Pose& p) {
    const Vec3 cross = {p.right[1]*p.up[2] - p.right[2]*p.up[1],
                        p.right[2]*p.up[0] - p.right[0]*p.up[2],
                        p.right[0]*p.up[1] - p.right[1]*p.up[0]};
    for (float v : p.position) if (!std::isfinite(v)) return false;
    for (const auto& axis : {p.right, p.up, p.back})
        if (!(std::abs(dot(axis, axis)-1.0) < 0.02)) return false;
    return std::abs(dot(p.right,p.up)) < 0.02 && std::abs(dot(p.right,p.back)) < 0.02 &&
           std::abs(dot(p.up,p.back)) < 0.02 && dot(cross,p.back) > 0.96 &&
           p.vertical_fov_degrees > 0.573f && p.vertical_fov_degrees < 177.617f;
}

inline std::optional<Pose> decode(const Viewport& v) {
    const auto row = [&](int i) -> Vec3 { return {v.matrix[i][0],v.matrix[i][1],v.matrix[i][2]}; };
    const auto& lens = v.planes_fov_aspect;
    Pose p{row(0),row(1),row(2),row(3),lens[2]};
    if (!valid(p) || !(std::isfinite(lens[0]) && std::isfinite(lens[1]) &&
          lens[0] > 0 && lens[1] > 0 && lens[0] != lens[1] && lens[3] > 0.1f && lens[3] < 10.f))
        return std::nullopt;
    return p;
}

// Apply to a per-frame copy before the host builds view-dependent render state.
inline bool apply_override(Viewport& frame, const Pose& p) {
    if (!decode(frame) || !valid(p)) return false;
    const std::array<Vec3,4> rows{p.right,p.up,p.back,p.position};
    for (std::size_t i=0; i<rows.size(); ++i)
        for (std::size_t j=0; j<rows[i].size(); ++j) frame.matrix[i][j]=rows[i][j];
    frame.planes_fov_aspect[2]=p.vertical_fov_degrees;
    return true;
}

using ReadRva = bool (*)(void* context, std::uint32_t rva, void* dst, std::size_t bytes);
inline constexpr std::string_view title_hash =
    "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";

// Requires a stable viewport on its owning title thread. The host supplies the
// original image digest in lowercase and the title TLS flags of that thread.
inline std::optional<Viewport> read_viewport(std::string_view digest, std::uint32_t tls_flags,
                                             void* context, ReadRva read) {
    if (digest != title_hash || !read) return std::nullopt;
    const std::uint32_t selector = (tls_flags & 0x26) ? 0xA210D14 : 0xA210D10;
    std::int32_t index;
    if (!read(context,selector,&index,sizeof(index)) || index < 0 || index >= 16)
        return std::nullopt;
    const std::uint32_t record = 0xA94BBB0 + static_cast<std::uint32_t>(index)*0x730;
    Viewport v{};
    if (!read(context,record+0xC0,v.matrix,sizeof(v.matrix)) ||
        !read(context,record+0x6D0,v.planes_fov_aspect,sizeof(v.planes_fov_aspect)) ||
        !decode(v)) return std::nullopt;
    return v;
}

} // namespace replay_editor::camera
