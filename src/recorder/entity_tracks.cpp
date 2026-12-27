// SPDX-License-Identifier: GPL-3.0-only
#include "replay/entity_tracks.hpp"
#include "replay/clip_format.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <unordered_map>

namespace replay::tracks {

struct SceneTrack::BlockCache {
    struct Entry {
        std::size_t block_index{SIZE_MAX};
        std::shared_ptr<const std::vector<TimedFrame>> frames;
        std::uint64_t used{};
    };
    std::mutex mutex;
    // Playback needs two, that of now and the next; the line of a camera's path up to three others.
    std::array<Entry, 5> slots{};
    std::uint64_t clock{0};
    // Both come from one pass over the whole clip; that pass must never run on Present.
    std::shared_ptr<const PropMotionMap> prop_motion;
    std::shared_ptr<const std::vector<ActorSummary>> actors;
};

namespace {
using format::fourcc;
constexpr auto magic = fourcc('E','T','R','K');
constexpr auto track_magic_v2 = fourcc('E','T','K','2');
constexpr auto track_magic_v3 = fourcc('E','T','K','3');
constexpr auto track_magic_v4 = fourcc('E','T','K','4');
constexpr std::uint16_t track_flag_appearance = 1u << 0;
constexpr std::uint16_t track_flag_paint_ext  = 1u << 1;
constexpr std::uint16_t track_flag_wheels     = 1u << 2;
constexpr auto peds = fourcc('P','E','D','S'), vehs = fourcc('V','E','H','S');
constexpr auto props = fourcc('P','R','O','P'), world_tag = fourcc('W','R','L','D');
constexpr auto camera_tag = fourcc('C','A','M','R');
constexpr std::size_t max_entities = 131072, max_pose_items = 65535;
constexpr std::size_t max_v2_entities = 4096, max_v2_bones = 2048;
constexpr std::size_t max_track_blocks = 100000, max_track_frames = 1000000;
constexpr std::size_t max_bone_layouts = 65536;
constexpr std::size_t min_track_frame_bytes = 47; // key flag, times, world, camera flag, entity count
// A two second block of a full scene decodes to about 160 MB. Unchanged frames
// cost a file nothing, so the decoded size needs its own limit.
constexpr std::size_t max_block_decoded_bytes = 512u << 20;
constexpr std::uint64_t max_interp_gap_us = 250000; // 250 ms cut threshold
constexpr float teleport_distance_m = 8.0f;
constexpr float teleport_speed_mps = 150.0f;
constexpr float inv_sqrt2 = 0.7071067811865475244f;
constexpr float delta_quat_range = 0.25f;
constexpr float trans16_scale = 10000.0f;      // 0.1 mm resolution
constexpr float trans16_inv_scale = 1e-4f;
constexpr float trans16_max_m = 3.2760f;
constexpr float dtrans8_scale = 2000.0f;       // 0.5 mm resolution
constexpr float dtrans8_inv_scale = 5e-4f;
constexpr float dtrans8_max_m = 0.0635f;
static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);

struct Writer {
    std::uint8_t* next;
    std::size_t left;
    template<class T> bool scalar(T value) {
        if (sizeof(T)>left) return false;
        // Supported targets use little-endian scalar representations.
        std::memcpy(next,&value,sizeof(T));
        next+=sizeof(T); left-=sizeof(T);
        return true;
    }
    bool bytes(const void* src, std::size_t n) {
        if (n > left) return false;
        if (n) std::memcpy(next, src, n);
        next += n; left -= n;
        return true;
    }
    template<class T, class F> bool optional(const std::optional<T>& v,F body) {
        return scalar(std::uint8_t(v.has_value())) && (!v || body(*v));
    }
    template<class T, class F> bool list(const std::vector<T>& v,std::size_t max,std::size_t,F body) {
        if (v.size()>max || !scalar(std::uint32_t(v.size()))) return false;
        for (const auto& item:v) if (!body(item)) return false;
        return true;
    }
    template<class F> bool section(std::uint32_t tag,F body) {
        if (!scalar(tag) || !scalar(std::uint16_t(1))) return false;
        Writer length=*this;
        if (!scalar(std::uint32_t(0))) return false;
        auto start=left;
        if (!body() || start-left>UINT32_MAX) return false;
        return length.scalar(std::uint32_t(start-left));
    }
};

struct VecWriter {
    format::Bytes data;
    std::size_t limit{format::clip_limit};
    template<class T> bool scalar(T value) {
        if (sizeof(T) > limit - data.size()) return false;
        const auto pos = data.size();
        data.resize(pos + sizeof(T));
        std::memcpy(data.data() + pos, &value, sizeof(T));
        return true;
    }
    bool bytes(const void* src, std::size_t n) {
        if (n > limit - data.size()) return false;
        const auto pos = data.size();
        data.resize(pos + n);
        if (n) std::memcpy(data.data() + pos, src, n);
        return true;
    }
    template<class T> void patch(std::size_t offset, T value) {
        std::memcpy(data.data() + offset, &value, sizeof(T));
    }
};

struct Reader {
    const std::uint8_t* next;
    std::size_t left;
    template<class T> bool scalar(T& value) {
        if (sizeof(T)>left) return false;
        std::memcpy(&value,next,sizeof(T));
        next+=sizeof(T); left-=sizeof(T);
        return true;
    }
    bool bytes(void* dst, std::size_t n) {
        if (n > left) return false;
        if (n) std::memcpy(dst, next, n);
        next += n; left -= n;
        return true;
    }
    template<class T, class F> bool optional(std::optional<T>& v,F body) {
        std::uint8_t present;
        if (!scalar(present) || present>1) return false;
        return !present || body(v.emplace());
    }
    template<class T, class F> bool list(std::vector<T>& v,std::size_t max,std::size_t minimum,F body) {
        std::uint32_t count;
        if (!scalar(count) || count>max || count>left/minimum) return false;
        v.resize(count);
        for (auto& item:v) if (!body(item)) return false;
        return true;
    }
};

template<class A,class V> bool floats(A& a,V& values) {
    for (auto& v:values) if (!a.scalar(v) || !std::isfinite(v)) return false;
    return true;
}
template<class A,class T> bool transform(A& a,T& t) {
    for (auto& row:t.axes) if (!floats(a,row)) return false;
    return floats(a,t.position);
}
template<class A,class B> bool bone_qts(A& a,B& b) {
    return floats(a,b.quat) && floats(a,b.trans) && floats(a,b.scale);
}
template<class A,class L> bool characters(A& a,L& list) {
    return a.list(list,max_entities,57,[&](auto& c) {
        return a.scalar(c.handle) && transform(a,c.transform) &&
            a.optional(c.outfit,[&](auto& id){return a.scalar(id);}) &&
            a.list(c.bones,max_pose_items,50,[&](auto& b){
                if (!a.scalar(b.index)) return false;
                for (auto& row:b.rows) if (!floats(a,row)) return false;
                return true;
            });
    });
}
template<class A,class L> bool vehicles_list(A& a,L& list) {
    return a.list(list,max_entities,57,[&](auto& v){
        return a.scalar(v.handle) && transform(a,v.transform) &&
            a.optional(v.lights,[&](auto& byte){return a.scalar(byte);}) &&
            a.list(v.parts,max_pose_items,44,[&](auto& p){
                return a.scalar(p.id) && floats(a,p.pose.rotation) &&
                       floats(a,p.pose.translation) && floats(a,p.pose.scale);
            });
    });
}
template<class A,class L> bool prop_list(A& a,L& list) {
    return a.list(list,max_entities,52,[&](auto& p){return a.scalar(p.handle) && transform(a,p.transform);});
}
bool frozen(Reader& a,bool& f) {
    std::uint8_t byte{};
    if (!a.scalar(byte) || byte>1) return false;
    f=byte!=0;
    return true;
}
bool frozen(Writer& a,bool f) { return a.scalar(std::uint8_t(f)); }
template<class A,class W> bool world_sample(A& a,W& w) {
    return a.optional(w.clock,[&](auto& c){
        return a.scalar(c.weekday) && a.scalar(c.day) && a.scalar(c.month_zero_based) &&
               a.scalar(c.year) && a.scalar(c.hour) && a.scalar(c.minute) &&
               a.scalar(c.second) && a.scalar(c.millisecond);
    }) && a.optional(w.weather,[&](auto& s){
        return a.scalar(s.season_set) && a.scalar(s.cycle) && a.scalar(s.forced_type) &&
               a.scalar(s.transition_from) && a.scalar(s.transition_target) && frozen(a,s.frozen);
    });
}
template<class A,class C> bool camera(A& a,C& c) {
    return floats(a,c.right) && floats(a,c.up) && floats(a,c.back) &&
           floats(a,c.position) && a.scalar(c.vertical_fov_degrees) && replay_editor::camera::valid(c);
}

std::array<float, 4> normalize_quat(std::array<float, 4> q) {
    const float len = std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
    if (!std::isfinite(len) || len < 1e-7f) return {0.f, 0.f, 0.f, 1.f};
    const float inv = 1.0f / len;
    return {q[0] * inv, q[1] * inv, q[2] * inv, q[3] * inv};
}

// Quaternion product matching bone_space::product (XYZW order).
std::array<float, 4> quat_mul(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    return {
        a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1],
        a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0],
        a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3],
        a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2]
    };
}

std::array<float, 4> quat_conj(const std::array<float, 4>& q) {
    return {-q[0], -q[1], -q[2], q[3]};
}

bool finite_bone_qts(const BoneQts& b) {
    for (float v : b.quat) if (!std::isfinite(v)) return false;
    for (float v : b.trans) if (!std::isfinite(v)) return false;
    for (float v : b.scale) if (!std::isfinite(v)) return false;
    return true;
}

bool is_unit_scale(const std::array<float, 3>& s) {
    return std::fabs(s[0] - 1.0f) <= 1e-4f &&
           std::fabs(s[1] - 1.0f) <= 1e-4f &&
           std::fabs(s[2] - 1.0f) <= 1e-4f;
}

bool fits_trans16(const std::array<float, 3>& t) {
    return std::fabs(t[0]) <= trans16_max_m &&
           std::fabs(t[1]) <= trans16_max_m &&
           std::fabs(t[2]) <= trans16_max_m;
}

bool fits_dtrans8(const std::array<float, 3>& dt) {
    return std::fabs(dt[0]) <= dtrans8_max_m &&
           std::fabs(dt[1]) <= dtrans8_max_m &&
           std::fabs(dt[2]) <= dtrans8_max_m;
}

// 40-bit smallest-three quaternion (2-bit largest index + 3 x 12-bit signed in [-1/sqrt(2), +1/sqrt(2)]).
std::array<std::uint8_t, 5> pack_quat40(const std::array<float, 4>& q_in) {
    auto q = normalize_quat(q_in);
    std::uint32_t largest = 0;
    float best = std::fabs(q[0]);
    for (std::uint32_t i = 1; i < 4; ++i) {
        const float a = std::fabs(q[i]);
        if (a > best) { best = a; largest = i; }
    }
    if (q[largest] < 0.0f) {
        for (float& v : q) v = -v;
    }
    std::uint32_t comps[3]{};
    std::uint32_t ci = 0;
    constexpr float kScale = 2047.0f / inv_sqrt2;
    for (std::uint32_t i = 0; i < 4; ++i) {
        if (i == largest) continue;
        const long qv = std::clamp<long>(std::lround(q[i] * kScale), -2047L, 2047L);
        comps[ci++] = static_cast<std::uint32_t>(qv + 2047L);
    }
    const std::uint64_t bits = std::uint64_t(largest) |
                               (std::uint64_t(comps[0]) << 2) |
                               (std::uint64_t(comps[1]) << 14) |
                               (std::uint64_t(comps[2]) << 26);
    std::array<std::uint8_t, 5> out{};
    for (unsigned i = 0; i < 5; ++i) out[i] = static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFFu);
    return out;
}

std::array<float, 4> unpack_quat40(const std::array<std::uint8_t, 5>& in) {
    std::uint64_t bits = 0;
    for (unsigned i = 0; i < 5; ++i) bits |= std::uint64_t(in[i]) << (8 * i);
    const std::uint32_t largest = static_cast<std::uint32_t>(bits & 3u);
    const std::uint32_t u0 = static_cast<std::uint32_t>((bits >> 2) & 0xFFFu);
    const std::uint32_t u1 = static_cast<std::uint32_t>((bits >> 14) & 0xFFFu);
    const std::uint32_t u2 = static_cast<std::uint32_t>((bits >> 26) & 0xFFFu);
    constexpr float kInv = inv_sqrt2 / 2047.0f;
    const float c[3] = {
        static_cast<float>(std::clamp<int>(static_cast<int>(u0) - 2047, -2047, 2047)) * kInv,
        static_cast<float>(std::clamp<int>(static_cast<int>(u1) - 2047, -2047, 2047)) * kInv,
        static_cast<float>(std::clamp<int>(static_cast<int>(u2) - 2047, -2047, 2047)) * kInv
    };
    const float sum_sq = c[0]*c[0] + c[1]*c[1] + c[2]*c[2];
    const float missing = std::sqrt(std::max(0.0f, 1.0f - sum_sq));
    std::array<float, 4> q{};
    std::uint32_t ci = 0;
    for (std::uint32_t i = 0; i < 4; ++i) {
        q[i] = (i == largest) ? missing : c[ci++];
    }
    return normalize_quat(q);
}

// 32-bit delta quaternion (w omitted as largest >= 0; 11-11-10 bit signed xyz in [-0.25, +0.25]).
bool try_pack_quat_delta32(const std::array<float, 4>& q_prev_recon,
                           const std::array<float, 4>& q_curr,
                           std::uint32_t& out_word) {
    const auto prev = normalize_quat(q_prev_recon);
    const auto curr = normalize_quat(q_curr);
    auto d = quat_mul(quat_conj(prev), curr);
    if (d[3] < 0.0f) {
        for (float& v : d) v = -v;
    }
    if (std::fabs(d[0]) > delta_quat_range ||
        std::fabs(d[1]) > delta_quat_range ||
        std::fabs(d[2]) > delta_quat_range)
        return false;
    const long qx = std::clamp<long>(std::lround(d[0] * (1023.0f / delta_quat_range)), -1023L, 1023L);
    const long qy = std::clamp<long>(std::lround(d[1] * (1023.0f / delta_quat_range)), -1023L, 1023L);
    const long qz = std::clamp<long>(std::lround(d[2] * (511.0f / delta_quat_range)), -511L, 511L);
    out_word = static_cast<std::uint32_t>(qx + 1023L) |
               (static_cast<std::uint32_t>(qy + 1023L) << 11) |
               (static_cast<std::uint32_t>(qz + 511L) << 22);
    return true;
}

std::array<float, 4> unpack_quat_delta32(const std::array<float, 4>& q_prev_recon, std::uint32_t word) {
    const int ux = static_cast<int>(word & 0x7FFu);
    const int uy = static_cast<int>((word >> 11) & 0x7FFu);
    const int uz = static_cast<int>((word >> 22) & 0x3FFu);
    const float dx = static_cast<float>(std::clamp(ux - 1023, -1023, 1023)) * (delta_quat_range / 1023.0f);
    const float dy = static_cast<float>(std::clamp(uy - 1023, -1023, 1023)) * (delta_quat_range / 1023.0f);
    const float dz = static_cast<float>(std::clamp(uz - 511, -511, 511)) * (delta_quat_range / 511.0f);
    const float dw = std::sqrt(std::max(0.0f, 1.0f - (dx*dx + dy*dy + dz*dz)));
    return normalize_quat(quat_mul(normalize_quat(q_prev_recon), {dx, dy, dz, dw}));
}

std::array<std::int16_t, 3> pack_trans16(const std::array<float, 3>& t) {
    std::array<std::int16_t, 3> out{};
    for (unsigned i = 0; i < 3; ++i)
        out[i] = static_cast<std::int16_t>(std::clamp<long>(std::lround(t[i] * trans16_scale), -32767L, 32767L));
    return out;
}

std::array<float, 3> unpack_trans16(const std::array<std::int16_t, 3>& q) {
    return {q[0] * trans16_inv_scale, q[1] * trans16_inv_scale, q[2] * trans16_inv_scale};
}

std::array<std::int8_t, 3> pack_dtrans8(const std::array<float, 3>& dt) {
    std::array<std::int8_t, 3> out{};
    for (unsigned i = 0; i < 3; ++i)
        out[i] = static_cast<std::int8_t>(std::clamp<long>(std::lround(dt[i] * dtrans8_scale), -127L, 127L));
    return out;
}

// Unified flat representation for ETRK v2/v3 serialization and keyframe/delta encoding.
struct FlatEntity {
    std::uint64_t stable_id{};
    std::uint64_t model_hash{};
    std::uint32_t kind{}; // 1=ped, 2=vehicle, 3=prop
    std::uint32_t outfit_or_flags{};
    std::uint32_t entity_flags{};
    std::uint64_t parent_id{};
    std::int32_t seat_or_slot{-3};
    Transform transform{};
    std::uint64_t bone_layout_id{};
    std::vector<BoneQts> qts_bones;
    std::optional<EntityAppearance> appearance;
    std::optional<VehiclePaintExt> paint_ext;
    std::optional<VehicleWheelState> wheel_state;
};

std::uint32_t fallback_handle(std::uint64_t stable_id) {
    std::uint32_t h = static_cast<std::uint32_t>(stable_id ^ (stable_id >> 32));
    return h ? h : 1u;
}

void flatten_frame(const Frame& f, std::vector<FlatEntity>& out) {
    out.clear();
    if (f.characters) {
        for (const auto& c : *f.characters) {
            FlatEntity e;
            e.stable_id = c.stable_id ? c.stable_id : std::uint64_t(c.handle);
            e.model_hash = c.model_hash;
            e.kind = 1;
            e.outfit_or_flags = c.outfit.value_or(0);
            e.entity_flags = c.entity_flags;
            e.parent_id = c.parent_id;
            e.seat_or_slot = c.seat_or_slot;
            e.transform = c.transform;
            e.bone_layout_id = c.bone_layout_id;
            if (!e.bone_layout_id && !c.qts_bones.empty()) {
                e.bone_layout_id = fallback_bone_layout_id(
                    e.model_hash, e.kind, static_cast<std::uint32_t>(c.qts_bones.size()), f.scene_flags);
            }
            e.qts_bones = c.qts_bones;
            e.appearance = c.appearance;
            out.push_back(std::move(e));
        }
    }
    if (f.vehicles) {
        for (const auto& v : *f.vehicles) {
            FlatEntity e;
            e.stable_id = v.stable_id ? v.stable_id : std::uint64_t(v.handle);
            e.model_hash = v.model_hash;
            e.kind = 2;
            e.outfit_or_flags = v.lights ? std::uint32_t(*v.lights) : v.outfit_or_flags;
            e.entity_flags = v.entity_flags;
            e.parent_id = v.parent_id;
            e.seat_or_slot = v.seat_or_slot;
            e.transform = v.transform;
            e.bone_layout_id = v.bone_layout_id;
            if (!e.bone_layout_id && !v.qts_bones.empty()) {
                e.bone_layout_id = fallback_bone_layout_id(
                    e.model_hash, e.kind, static_cast<std::uint32_t>(v.qts_bones.size()), f.scene_flags);
            }
            e.qts_bones = v.qts_bones;
            e.appearance = v.appearance;
            e.paint_ext = v.paint_ext;
            e.wheel_state = v.wheel_state;
            out.push_back(std::move(e));
        }
    }
    if (f.props) {
        for (const auto& p : *f.props) {
            FlatEntity e;
            e.stable_id = p.stable_id ? p.stable_id : std::uint64_t(p.handle);
            e.model_hash = p.model_hash;
            e.kind = 3;
            e.outfit_or_flags = p.outfit_or_flags;
            e.entity_flags = p.entity_flags;
            e.parent_id = p.parent_id;
            e.seat_or_slot = p.seat_or_slot;
            e.transform = p.transform;
            e.bone_layout_id = p.bone_layout_id;
            if (!e.bone_layout_id && !p.qts_bones.empty()) {
                e.bone_layout_id = fallback_bone_layout_id(
                    e.model_hash, e.kind, static_cast<std::uint32_t>(p.qts_bones.size()), f.scene_flags);
            }
            e.qts_bones = p.qts_bones;
            e.appearance = p.appearance;
            out.push_back(std::move(e));
        }
    }
    std::sort(out.begin(), out.end(), [](const FlatEntity& a, const FlatEntity& b) {
        return a.stable_id < b.stable_id;
    });
}

void unflatten_entities(const std::vector<FlatEntity>& flat,
                        const std::unordered_map<std::uint64_t, std::uint32_t>* handles,
                        Frame& out) {
    auto& chars = out.characters.emplace();
    auto& vehs_vec = out.vehicles.emplace();
    auto& props_vec = out.props.emplace();
    for (const auto& e : flat) {
        std::uint32_t handle = fallback_handle(e.stable_id);
        if (handles) {
            auto it = handles->find(e.stable_id);
            if (it != handles->end()) handle = it->second;
        }
        if (e.kind == 1) {
            Character c;
            c.handle = handle;
            c.stable_id = e.stable_id;
            c.model_hash = e.model_hash;
            if (e.outfit_or_flags || (e.entity_flags & 4u)) c.outfit = e.outfit_or_flags;
            c.entity_flags = e.entity_flags;
            c.parent_id = e.parent_id;
            c.seat_or_slot = e.seat_or_slot;
            c.transform = e.transform;
            c.bone_layout_id = e.bone_layout_id;
            c.qts_bones = e.qts_bones;
            c.appearance = e.appearance;
            chars.push_back(std::move(c));
        } else if (e.kind == 2) {
            Vehicle v;
            v.handle = handle;
            v.stable_id = e.stable_id;
            v.model_hash = e.model_hash;
            v.outfit_or_flags = e.outfit_or_flags;
            if (e.entity_flags & 8u) v.lights = static_cast<std::uint8_t>(e.outfit_or_flags & 0xffu);
            v.entity_flags = e.entity_flags;
            v.parent_id = e.parent_id;
            v.seat_or_slot = e.seat_or_slot;
            v.transform = e.transform;
            v.bone_layout_id = e.bone_layout_id;
            v.qts_bones = e.qts_bones;
            v.appearance = e.appearance;
            v.paint_ext = e.paint_ext;
            v.wheel_state = e.wheel_state;
            vehs_vec.push_back(std::move(v));
        } else if (e.kind == 3) {
            Prop p;
            p.handle = handle;
            p.stable_id = e.stable_id;
            p.model_hash = e.model_hash;
            p.outfit_or_flags = e.outfit_or_flags;
            p.entity_flags = e.entity_flags;
            p.parent_id = e.parent_id;
            p.seat_or_slot = e.seat_or_slot;
            p.transform = e.transform;
            p.bone_layout_id = e.bone_layout_id;
            p.qts_bones = e.qts_bones;
            p.appearance = e.appearance;
            props_vec.push_back(std::move(p));
        }
    }
}

template<class A> bool write_v2_world_and_cam(A& a, const Frame& f) {
    if (!a.scalar(f.weather_from) || !a.scalar(f.weather_to) ||
        !a.scalar(f.weather_blend) || !std::isfinite(f.weather_blend)) return false;
    const std::uint8_t has_cal = f.world.clock.has_value() ? 1 : 0;
    if (!a.scalar(has_cal)) return false;
    if (has_cal) {
        const auto& c = *f.world.clock;
        if (!a.scalar(c.weekday) || !a.scalar(c.day) || !a.scalar(c.month_zero_based) ||
            !a.scalar(c.year) || !a.scalar(c.hour) || !a.scalar(c.minute) ||
            !a.scalar(c.second) || !a.scalar(c.millisecond)) return false;
    }
    const std::uint8_t has_cam = f.camera.has_value() ? 1 : 0;
    if (!a.scalar(has_cam)) return false;
    if (has_cam) {
        auto cam = *f.camera;
        if (!camera(a, cam)) return false;
    }
    return true;
}

bool read_v2_world_and_cam(Reader& r, Frame& f) {
    if (!r.scalar(f.weather_from) || !r.scalar(f.weather_to) ||
        !r.scalar(f.weather_blend) || !std::isfinite(f.weather_blend)) return false;
    std::uint8_t has_cal{};
    if (!r.scalar(has_cal) || has_cal > 1) return false;
    if (has_cal) {
        auto& c = f.world.clock.emplace();
        if (!r.scalar(c.weekday) || !r.scalar(c.day) || !r.scalar(c.month_zero_based) ||
            !r.scalar(c.year) || !r.scalar(c.hour) || !r.scalar(c.minute) ||
            !r.scalar(c.second) || !r.scalar(c.millisecond)) return false;
    }
    std::uint8_t has_cam{};
    if (!r.scalar(has_cam) || has_cam > 1) return false;
    if (has_cam) {
        auto& cam = f.camera.emplace();
        if (!camera(r, cam)) return false;
    }
    return true;
}

// Legacy ETRK v2 uncompressed entity read/write.
template<class A> bool write_full_entity_v2(A& a, const FlatEntity& e) {
    if (!e.stable_id || e.kind < 1 || e.kind > 3 || e.qts_bones.size() > max_v2_bones) return false;
    auto xform = e.transform;
    if (!a.scalar(e.stable_id) || !a.scalar(e.model_hash) || !a.scalar(e.kind) ||
        !a.scalar(e.outfit_or_flags) || !a.scalar(e.entity_flags) ||
        !a.scalar(e.parent_id) || !a.scalar(e.seat_or_slot) ||
        !transform(a, xform) || !a.scalar(static_cast<std::uint16_t>(e.qts_bones.size())))
        return false;
    for (auto b : e.qts_bones) if (!bone_qts(a, b)) return false;
    return true;
}

bool read_full_entity_v2(Reader& r, FlatEntity& e) {
    std::uint16_t bone_count{};
    if (!r.scalar(e.stable_id) || !e.stable_id ||
        !r.scalar(e.model_hash) || !r.scalar(e.kind) || e.kind < 1 || e.kind > 3 ||
        !r.scalar(e.outfit_or_flags) || !r.scalar(e.entity_flags) ||
        !r.scalar(e.parent_id) || !r.scalar(e.seat_or_slot) ||
        !transform(r, e.transform) || !r.scalar(bone_count) ||
        bone_count > max_v2_bones || std::size_t(bone_count) > r.left / 40)
        return false;
    e.bone_layout_id = 0;
    e.qts_bones.resize(bone_count);
    for (auto& b : e.qts_bones) if (!bone_qts(r, b)) return false;
    return true;
}

template<class A> bool write_delta_update_v2(A& a, const FlatEntity& e) {
    if (!e.stable_id || e.qts_bones.size() > max_v2_bones) return false;
    auto xform = e.transform;
    if (!a.scalar(e.stable_id) || !a.scalar(e.outfit_or_flags) || !a.scalar(e.entity_flags) ||
        !a.scalar(e.parent_id) || !a.scalar(e.seat_or_slot) ||
        !transform(a, xform) || !a.scalar(static_cast<std::uint16_t>(e.qts_bones.size())))
        return false;
    for (auto b : e.qts_bones) if (!bone_qts(a, b)) return false;
    return true;
}

bool read_delta_update_v2(Reader& r, FlatEntity& dst) {
    std::uint16_t bone_count{};
    if (!r.scalar(dst.outfit_or_flags) || !r.scalar(dst.entity_flags) ||
        !r.scalar(dst.parent_id) || !r.scalar(dst.seat_or_slot) ||
        !transform(r, dst.transform) || !r.scalar(bone_count) ||
        bone_count > max_v2_bones || std::size_t(bone_count) > r.left / 40)
        return false;
    dst.qts_bones.resize(bone_count);
    for (auto& b : dst.qts_bones) if (!bone_qts(r, b)) return false;
    return true;
}

// ETRK v3 quantized keyframe bones (smallest-three 40-bit quat, int16/f32 trans, optional scale).
template<class A>
bool write_v3_keyframe_bones(A& a, const std::vector<BoneQts>& bones,
                             std::vector<BoneQts>* reconstructed = nullptr) {
    const std::size_t n = bones.size();
    if (n > max_v2_bones) return false;
    if (reconstructed) reconstructed->resize(n);
    if (n == 0) return true;

    const std::size_t flag_bytes = (n + 3) / 4;
    std::vector<std::uint8_t> flags(flag_bytes, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (!finite_bone_qts(bones[i])) return false;
        std::uint8_t f = 0;
        if (!fits_trans16(bones[i].trans)) f |= 1u;
        if (!is_unit_scale(bones[i].scale)) f |= 2u;
        flags[i >> 2] |= static_cast<std::uint8_t>(f << ((i & 3) * 2));
    }
    if (!a.bytes(flags.data(), flags.size())) return false;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& b = bones[i];
        const std::uint8_t f = (flags[i >> 2] >> ((i & 3) * 2)) & 3u;
        const auto q40 = pack_quat40(b.quat);
        if (!a.bytes(q40.data(), q40.size())) return false;
        BoneQts recon{};
        recon.quat = unpack_quat40(q40);
        if (f & 1u) {
            auto t = b.trans;
            if (!floats(a, t)) return false;
            recon.trans = t;
        } else {
            const auto t16 = pack_trans16(b.trans);
            if (!a.scalar(t16[0]) || !a.scalar(t16[1]) || !a.scalar(t16[2])) return false;
            recon.trans = unpack_trans16(t16);
        }
        if (f & 2u) {
            auto s = b.scale;
            if (!floats(a, s)) return false;
            recon.scale = s;
        } else {
            recon.scale = {1.0f, 1.0f, 1.0f};
        }
        if (reconstructed) (*reconstructed)[i] = recon;
    }
    return true;
}

bool read_v3_keyframe_bones(Reader& r, std::uint16_t bone_count, std::vector<BoneQts>& out) {
    if (bone_count > max_v2_bones) return false;
    out.resize(bone_count);
    if (bone_count == 0) return true;
    const std::size_t flag_bytes = (std::size_t(bone_count) + 3) / 4;
    if (flag_bytes > r.left) return false;
    std::vector<std::uint8_t> flags(flag_bytes);
    if (!r.bytes(flags.data(), flag_bytes)) return false;
    // Minimum per bone is 5 B quat + 6 B trans16 = 11 B.
    if (std::size_t(bone_count) > r.left / 11) return false;
    for (std::size_t i = 0; i < bone_count; ++i) {
        const std::uint8_t f = (flags[i >> 2] >> ((i & 3) * 2)) & 3u;
        std::array<std::uint8_t, 5> q40{};
        if (!r.bytes(q40.data(), q40.size())) return false;
        out[i].quat = unpack_quat40(q40);
        if (f & 1u) {
            if (!floats(r, out[i].trans)) return false;
        } else {
            std::array<std::int16_t, 3> t16{};
            if (!r.scalar(t16[0]) || !r.scalar(t16[1]) || !r.scalar(t16[2])) return false;
            out[i].trans = unpack_trans16(t16);
        }
        if (f & 2u) {
            if (!floats(r, out[i].scale)) return false;
        } else {
            out[i].scale = {1.0f, 1.0f, 1.0f};
        }
    }
    return true;
}

// ETRK v3 quantized delta bones (zero-drift: encodes relative to prev_recon and returns next_recon).
template<class A>
bool write_v3_delta_bones(A& a, const std::vector<BoneQts>& prev_recon,
                          const std::vector<BoneQts>& curr,
                          std::vector<BoneQts>& next_recon) {
    const std::size_t n = curr.size();
    if (n != prev_recon.size() || n > max_v2_bones) return false;
    next_recon = prev_recon;
    if (n == 0) return true;

    struct Plan {
        std::uint8_t op{};    // 0=unchanged, 1=quat_delta32, 2=quat_delta32+dtrans8, 3=extended
        std::uint8_t sub{};   // extended sub-flags
        std::uint32_t qd32{};
        std::array<std::uint8_t, 5> q40{};
        std::array<std::int8_t, 3> dt8{};
        std::array<std::int16_t, 3> dt16{};
        std::array<float, 3> tabs{};
        std::array<float, 3> sabs{};
    };
    std::vector<Plan> plans(n);
    const std::size_t op_bytes = (n + 3) / 4;
    std::vector<std::uint8_t> ops(op_bytes, 0);

    for (std::size_t i = 0; i < n; ++i) {
        if (!finite_bone_qts(curr[i])) return false;
        const auto& p = prev_recon[i];
        const auto& c = curr[i];
        auto& pl = plans[i];

        const auto pq = normalize_quat(p.quat);
        const auto cq = normalize_quat(c.quat);
        const float dot = std::fabs(pq[0]*cq[0] + pq[1]*cq[1] + pq[2]*cq[2] + pq[3]*cq[3]);
        const bool q_same = dot >= 0.9999998f;
        const std::array<float, 3> dt{c.trans[0] - p.trans[0], c.trans[1] - p.trans[1], c.trans[2] - p.trans[2]};
        const bool t_same = std::fabs(dt[0]) < 2.5e-4f && std::fabs(dt[1]) < 2.5e-4f && std::fabs(dt[2]) < 2.5e-4f;
        const bool s_same = std::fabs(c.scale[0] - p.scale[0]) < 1e-4f &&
                            std::fabs(c.scale[1] - p.scale[1]) < 1e-4f &&
                            std::fabs(c.scale[2] - p.scale[2]) < 1e-4f;

        if (q_same && t_same && s_same) {
            pl.op = 0;
        } else {
            std::uint32_t qword = 0;
            const bool q_fits_delta = !q_same && try_pack_quat_delta32(pq, cq, qword);
            if (!q_same && t_same && s_same && q_fits_delta) {
                pl.op = 1;
                pl.qd32 = qword;
                next_recon[i].quat = unpack_quat_delta32(pq, qword);
            } else if (!q_same && !t_same && s_same && q_fits_delta && fits_dtrans8(dt)) {
                pl.op = 2;
                pl.qd32 = qword;
                pl.dt8 = pack_dtrans8(dt);
                next_recon[i].quat = unpack_quat_delta32(pq, qword);
                for (unsigned k = 0; k < 3; ++k)
                    next_recon[i].trans[k] = p.trans[k] + pl.dt8[k] * dtrans8_inv_scale;
            } else {
                pl.op = 3;
                std::uint8_t qmode = 0, tmode = 0, smode = 0;
                if (!q_same) {
                    if (q_fits_delta) {
                        qmode = 1;
                        pl.qd32 = qword;
                        next_recon[i].quat = unpack_quat_delta32(pq, qword);
                    } else {
                        qmode = 2;
                        pl.q40 = pack_quat40(cq);
                        next_recon[i].quat = unpack_quat40(pl.q40);
                    }
                }
                if (!t_same) {
                    if (fits_dtrans8(dt)) {
                        tmode = 1;
                        pl.dt8 = pack_dtrans8(dt);
                        for (unsigned k = 0; k < 3; ++k)
                            next_recon[i].trans[k] = p.trans[k] + pl.dt8[k] * dtrans8_inv_scale;
                    } else if (fits_trans16(dt)) {
                        tmode = 2;
                        pl.dt16 = pack_trans16(dt);
                        for (unsigned k = 0; k < 3; ++k)
                            next_recon[i].trans[k] = p.trans[k] + pl.dt16[k] * trans16_inv_scale;
                    } else {
                        tmode = 3;
                        pl.tabs = c.trans;
                        next_recon[i].trans = c.trans;
                    }
                }
                if (!s_same) {
                    if (is_unit_scale(c.scale)) {
                        smode = 1;
                        next_recon[i].scale = {1.0f, 1.0f, 1.0f};
                    } else {
                        smode = 2;
                        pl.sabs = c.scale;
                        next_recon[i].scale = c.scale;
                    }
                }
                pl.sub = static_cast<std::uint8_t>(qmode | (tmode << 2) | (smode << 4));
            }
        }
        ops[i >> 2] |= static_cast<std::uint8_t>(pl.op << ((i & 3) * 2));
    }

    if (!a.bytes(ops.data(), ops.size())) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& pl = plans[i];
        if (pl.op == 0) continue;
        if (pl.op == 1) {
            if (!a.scalar(pl.qd32)) return false;
        } else if (pl.op == 2) {
            if (!a.scalar(pl.qd32) || !a.scalar(pl.dt8[0]) || !a.scalar(pl.dt8[1]) || !a.scalar(pl.dt8[2]))
                return false;
        } else {
            if (!a.scalar(pl.sub)) return false;
            const std::uint8_t qmode = pl.sub & 3u;
            const std::uint8_t tmode = (pl.sub >> 2) & 3u;
            const std::uint8_t smode = (pl.sub >> 4) & 3u;
            if (qmode == 1) {
                if (!a.scalar(pl.qd32)) return false;
            } else if (qmode == 2) {
                if (!a.bytes(pl.q40.data(), pl.q40.size())) return false;
            }
            if (tmode == 1) {
                if (!a.scalar(pl.dt8[0]) || !a.scalar(pl.dt8[1]) || !a.scalar(pl.dt8[2])) return false;
            } else if (tmode == 2) {
                if (!a.scalar(pl.dt16[0]) || !a.scalar(pl.dt16[1]) || !a.scalar(pl.dt16[2])) return false;
            } else if (tmode == 3) {
                auto t = pl.tabs;
                if (!floats(a, t)) return false;
            }
            if (smode == 2) {
                auto s = pl.sabs;
                if (!floats(a, s)) return false;
            }
        }
    }
    return true;
}

bool read_v3_delta_bones(Reader& r, std::uint16_t bone_count, std::vector<BoneQts>& bones) {
    if (bone_count > max_v2_bones || bones.size() != bone_count) return false;
    if (bone_count == 0) return true;
    const std::size_t op_bytes = (std::size_t(bone_count) + 3) / 4;
    if (op_bytes > r.left) return false;
    std::vector<std::uint8_t> ops(op_bytes);
    if (!r.bytes(ops.data(), op_bytes)) return false;

    for (std::size_t i = 0; i < bone_count; ++i) {
        const std::uint8_t op = (ops[i >> 2] >> ((i & 3) * 2)) & 3u;
        auto& b = bones[i];
        if (op == 0) continue;
        if (op == 1) {
            std::uint32_t qword{};
            if (!r.scalar(qword)) return false;
            b.quat = unpack_quat_delta32(b.quat, qword);
        } else if (op == 2) {
            std::uint32_t qword{};
            std::array<std::int8_t, 3> dt8{};
            if (!r.scalar(qword) || !r.scalar(dt8[0]) || !r.scalar(dt8[1]) || !r.scalar(dt8[2]))
                return false;
            b.quat = unpack_quat_delta32(b.quat, qword);
            for (unsigned k = 0; k < 3; ++k) b.trans[k] += dt8[k] * dtrans8_inv_scale;
        } else {
            std::uint8_t sub{};
            if (!r.scalar(sub) || (sub >> 6) != 0) return false;
            const std::uint8_t qmode = sub & 3u;
            const std::uint8_t tmode = (sub >> 2) & 3u;
            const std::uint8_t smode = (sub >> 4) & 3u;
            if (qmode == 3 || smode == 3) return false;
            if (qmode == 1) {
                std::uint32_t qword{};
                if (!r.scalar(qword)) return false;
                b.quat = unpack_quat_delta32(b.quat, qword);
            } else if (qmode == 2) {
                std::array<std::uint8_t, 5> q40{};
                if (!r.bytes(q40.data(), q40.size())) return false;
                b.quat = unpack_quat40(q40);
            }
            if (tmode == 1) {
                std::array<std::int8_t, 3> dt8{};
                if (!r.scalar(dt8[0]) || !r.scalar(dt8[1]) || !r.scalar(dt8[2])) return false;
                for (unsigned k = 0; k < 3; ++k) b.trans[k] += dt8[k] * dtrans8_inv_scale;
            } else if (tmode == 2) {
                std::array<std::int16_t, 3> dt16{};
                if (!r.scalar(dt16[0]) || !r.scalar(dt16[1]) || !r.scalar(dt16[2])) return false;
                for (unsigned k = 0; k < 3; ++k) b.trans[k] += dt16[k] * trans16_inv_scale;
            } else if (tmode == 3) {
                if (!floats(r, b.trans)) return false;
            }
            if (smode == 1) {
                b.scale = {1.0f, 1.0f, 1.0f};
            } else if (smode == 2) {
                if (!floats(r, b.scale)) return false;
            }
        }
    }
    return true;
}

template<class A>
bool write_appearance(A& a, const EntityAppearance& app) {
    if (!a.scalar(app.appear_flags) || !a.scalar(app.primary_color) || !a.scalar(app.secondary_color) ||
        !a.scalar(app.lights_byte) || !a.scalar(app.door_present_mask) ||
        !a.scalar(app.custom_color_rgba) || !a.scalar(app.dirt_level) || !std::isfinite(app.dirt_level))
        return false;
    for (float r : app.door_open_ratios) {
        if (!std::isfinite(r) || !a.scalar(r)) return false;
    }
    return a.scalar(app.tyre_burst_flags) && a.scalar(app.ped_outfit_id);
}

bool read_appearance(Reader& r, EntityAppearance& app) {
    if (!r.scalar(app.appear_flags) || !r.scalar(app.primary_color) || !r.scalar(app.secondary_color) ||
        !r.scalar(app.lights_byte) || !r.scalar(app.door_present_mask) ||
        !r.scalar(app.custom_color_rgba) || !r.scalar(app.dirt_level) || !std::isfinite(app.dirt_level))
        return false;
    for (float& ratio : app.door_open_ratios) {
        if (!r.scalar(ratio) || !std::isfinite(ratio)) return false;
    }
    return r.scalar(app.tyre_burst_flags) && r.scalar(app.ped_outfit_id);
}

template<class A>
bool write_paint_ext(A& a, const VehiclePaintExt& p) {
    const std::uint8_t mods = static_cast<std::uint8_t>(std::min<std::size_t>(p.mod_count, VehiclePaintExt::max_mods));
    if (!a.scalar(p.paint_flags) || !a.scalar(p.color_combo_idx) || !a.scalar(p.paint_byte0) ||
        !a.scalar(p.paint_byte2) || !a.scalar(p.livery_index) || !a.scalar(p.entity_seed) ||
        !a.scalar(mods) || !a.scalar(p.color_combo_count) ||
        !a.scalar(p.variation_seed) || !a.scalar(p.palette_row_idx) ||
        !a.scalar(p.kit_hash) || !a.scalar(p.preset_hash) ||
        !a.scalar(p.tint_scalar) || !std::isfinite(p.tint_scalar))
        return false;
    auto ta = p.tint_vec_a;
    auto tb = p.tint_vec_b;
    if (!floats(a, ta) || !floats(a, tb) || !a.scalar(p.livery_blend) || !std::isfinite(p.livery_blend))
        return false;
    for (std::uint8_t i = 0; i < mods; ++i) {
        if (!a.scalar(p.mod_hashes[i])) return false;
    }
    return true;
}

bool read_paint_ext(Reader& r, VehiclePaintExt& p) {
    p = VehiclePaintExt{};
    if (!r.scalar(p.paint_flags) || !r.scalar(p.color_combo_idx) || !r.scalar(p.paint_byte0) ||
        !r.scalar(p.paint_byte2) || !r.scalar(p.livery_index) || !r.scalar(p.entity_seed) ||
        !r.scalar(p.mod_count) || p.mod_count > VehiclePaintExt::max_mods || !r.scalar(p.color_combo_count) ||
        !r.scalar(p.variation_seed) || !r.scalar(p.palette_row_idx) ||
        !r.scalar(p.kit_hash) || !r.scalar(p.preset_hash) ||
        !r.scalar(p.tint_scalar) || !std::isfinite(p.tint_scalar) ||
        !floats(r, p.tint_vec_a) || !floats(r, p.tint_vec_b) ||
        !r.scalar(p.livery_blend) || !std::isfinite(p.livery_blend))
        return false;
    for (std::uint8_t i = 0; i < p.mod_count; ++i) {
        if (!r.scalar(p.mod_hashes[i])) return false;
    }
    return true;
}

template<class A>
bool write_wheel_state(A& a, const VehicleWheelState& w) {
    const std::uint8_t wc = static_cast<std::uint8_t>(std::min<std::size_t>(w.wheel_count, VehicleWheelState::max_wheels));
    if (!a.scalar(wc) || !a.scalar(w.wheel_flags) || !a.scalar(w.angular_vel) || !std::isfinite(w.angular_vel))
        return false;
    for (std::uint8_t i = 0; i < wc; ++i) {
        if (!std::isfinite(w.steer_rad[i]) || !std::isfinite(w.spin_rad[i]) ||
            !a.scalar(w.steer_rad[i]) || !a.scalar(w.spin_rad[i]))
            return false;
    }
    return true;
}

bool read_wheel_state(Reader& r, VehicleWheelState& w) {
    w = VehicleWheelState{};
    if (!r.scalar(w.wheel_count) || w.wheel_count > VehicleWheelState::max_wheels ||
        !r.scalar(w.wheel_flags) || !r.scalar(w.angular_vel) || !std::isfinite(w.angular_vel))
        return false;
    for (std::uint8_t i = 0; i < w.wheel_count; ++i) {
        if (!r.scalar(w.steer_rad[i]) || !std::isfinite(w.steer_rad[i]) ||
            !r.scalar(w.spin_rad[i]) || !std::isfinite(w.spin_rad[i]))
            return false;
    }
    return true;
}

template<class A>
bool write_full_entity_v3(A& a, const FlatEntity& e, std::vector<BoneQts>* reconstructed = nullptr,
                          bool with_appearance = false, bool with_paint_ext = false, bool with_wheels = false) {
    if (!e.stable_id || e.kind < 1 || e.kind > 3 || e.qts_bones.size() > max_v2_bones) return false;
    auto xform = e.transform;
    if (!a.scalar(e.stable_id) || !a.scalar(e.model_hash) || !a.scalar(e.kind) ||
        !a.scalar(e.outfit_or_flags) || !a.scalar(e.entity_flags) ||
        !a.scalar(e.parent_id) || !a.scalar(e.seat_or_slot) ||
        !transform(a, xform) ||
        !a.scalar(e.bone_layout_id) ||
        !a.scalar(static_cast<std::uint16_t>(e.qts_bones.size())))
        return false;
    if (!write_v3_keyframe_bones(a, e.qts_bones, reconstructed)) return false;
    if (with_appearance) {
        const std::uint8_t has_app = e.appearance.has_value() ? 1 : 0;
        if (!a.scalar(has_app)) return false;
        if (has_app && !write_appearance(a, *e.appearance)) return false;
    }
    if (with_paint_ext) {
        const std::uint8_t has_paint = e.paint_ext.has_value() ? 1 : 0;
        if (!a.scalar(has_paint)) return false;
        if (has_paint && !write_paint_ext(a, *e.paint_ext)) return false;
    }
    if (with_wheels) {
        const std::uint8_t has_wheels = e.wheel_state.has_value() ? 1 : 0;
        if (!a.scalar(has_wheels)) return false;
        if (has_wheels && !write_wheel_state(a, *e.wheel_state)) return false;
    }
    return true;
}

bool read_full_entity_v3(Reader& r, FlatEntity& e, bool with_appearance = false,
                         bool with_paint_ext = false, bool with_wheels = false) {
    std::uint16_t bone_count{};
    if (!r.scalar(e.stable_id) || !e.stable_id ||
        !r.scalar(e.model_hash) || !r.scalar(e.kind) || e.kind < 1 || e.kind > 3 ||
        !r.scalar(e.outfit_or_flags) || !r.scalar(e.entity_flags) ||
        !r.scalar(e.parent_id) || !r.scalar(e.seat_or_slot) ||
        !transform(r, e.transform) ||
        !r.scalar(e.bone_layout_id) ||
        !r.scalar(bone_count) || bone_count > max_v2_bones)
        return false;
    if (!read_v3_keyframe_bones(r, bone_count, e.qts_bones)) return false;
    if (with_appearance) {
        std::uint8_t has_app{};
        if (!r.scalar(has_app) || has_app > 1) return false;
        if (has_app) {
            EntityAppearance app{};
            if (!read_appearance(r, app)) return false;
            e.appearance = app;
        } else {
            e.appearance.reset();
        }
    }
    if (with_paint_ext) {
        std::uint8_t has_paint{};
        if (!r.scalar(has_paint) || has_paint > 1) return false;
        if (has_paint) {
            VehiclePaintExt p{};
            if (!read_paint_ext(r, p)) return false;
            e.paint_ext = p;
        } else {
            e.paint_ext.reset();
        }
    }
    if (with_wheels) {
        std::uint8_t has_wheels{};
        if (!r.scalar(has_wheels) || has_wheels > 1) return false;
        if (has_wheels) {
            VehicleWheelState w{};
            if (!read_wheel_state(r, w)) return false;
            e.wheel_state = w;
        } else {
            e.wheel_state.reset();
        }
    }
    return true;
}

template<class A>
bool write_delta_update_v3(A& a, const FlatEntity& prev_recon, const FlatEntity& curr,
                           FlatEntity& next_recon, bool with_appearance = false,
                           bool with_paint_ext = false, bool with_wheels = false) {
    if (!curr.stable_id || curr.qts_bones.size() > max_v2_bones) return false;
    auto xform = curr.transform;
    const std::uint16_t bone_count = static_cast<std::uint16_t>(curr.qts_bones.size());
    std::uint8_t bone_mode = 0; // 0=none, 1=keyframe, 2=delta
    if (bone_count > 0) {
        if (prev_recon.bone_layout_id == curr.bone_layout_id &&
            prev_recon.qts_bones.size() == curr.qts_bones.size())
            bone_mode = 2;
        else
            bone_mode = 1;
    }
    if (!a.scalar(curr.stable_id) || !a.scalar(curr.outfit_or_flags) || !a.scalar(curr.entity_flags) ||
        !a.scalar(curr.parent_id) || !a.scalar(curr.seat_or_slot) ||
        !transform(a, xform) ||
        !a.scalar(curr.bone_layout_id) || !a.scalar(bone_count) || !a.scalar(bone_mode))
        return false;

    next_recon = curr;
    bool ok = true;
    if (bone_mode == 0) {
        next_recon.qts_bones.clear();
    } else if (bone_mode == 1) {
        ok = write_v3_keyframe_bones(a, curr.qts_bones, &next_recon.qts_bones);
    } else {
        ok = write_v3_delta_bones(a, prev_recon.qts_bones, curr.qts_bones, next_recon.qts_bones);
    }
    if (!ok) return false;
    if (with_appearance) {
        std::uint8_t app_op = 0; // 0=unchanged, 1=cleared, 2=updated
        if (curr.appearance != prev_recon.appearance) {
            app_op = curr.appearance.has_value() ? 2 : 1;
        }
        if (!a.scalar(app_op)) return false;
        if (app_op == 2 && !write_appearance(a, *curr.appearance)) return false;
    }
    if (with_paint_ext) {
        std::uint8_t paint_op = 0; // 0=unchanged, 1=cleared, 2=updated
        if (curr.paint_ext != prev_recon.paint_ext) {
            paint_op = curr.paint_ext.has_value() ? 2 : 1;
        }
        if (!a.scalar(paint_op)) return false;
        if (paint_op == 2 && !write_paint_ext(a, *curr.paint_ext)) return false;
    }
    if (with_wheels) {
        std::uint8_t wheel_op = 0; // 0=unchanged, 1=cleared, 2=updated
        if (curr.wheel_state != prev_recon.wheel_state) {
            wheel_op = curr.wheel_state.has_value() ? 2 : 1;
        }
        if (!a.scalar(wheel_op)) return false;
        if (wheel_op == 2 && !write_wheel_state(a, *curr.wheel_state)) return false;
    }
    return true;
}

bool read_delta_update_v3(Reader& r, FlatEntity& dst, bool with_appearance = false,
                          bool with_paint_ext = false, bool with_wheels = false) {
    std::uint16_t bone_count{};
    std::uint8_t bone_mode{};
    if (!r.scalar(dst.outfit_or_flags) || !r.scalar(dst.entity_flags) ||
        !r.scalar(dst.parent_id) || !r.scalar(dst.seat_or_slot) ||
        !transform(r, dst.transform) ||
        !r.scalar(dst.bone_layout_id) || !r.scalar(bone_count) || !r.scalar(bone_mode) ||
        bone_count > max_v2_bones || bone_mode > 2)
        return false;
    bool ok = true;
    if (bone_mode == 0) {
        if (bone_count != 0) return false;
        dst.qts_bones.clear();
    } else if (bone_mode == 1) {
        ok = read_v3_keyframe_bones(r, bone_count, dst.qts_bones);
    } else {
        ok = read_v3_delta_bones(r, bone_count, dst.qts_bones);
    }
    if (!ok) return false;
    if (with_appearance) {
        std::uint8_t app_op{};
        if (!r.scalar(app_op) || app_op > 2) return false;
        if (app_op == 1) {
            dst.appearance.reset();
        } else if (app_op == 2) {
            EntityAppearance app{};
            if (!read_appearance(r, app)) return false;
            dst.appearance = app;
        }
    }
    if (with_paint_ext) {
        std::uint8_t paint_op{};
        if (!r.scalar(paint_op) || paint_op > 2) return false;
        if (paint_op == 1) {
            dst.paint_ext.reset();
        } else if (paint_op == 2) {
            VehiclePaintExt p{};
            if (!read_paint_ext(r, p)) return false;
            dst.paint_ext = p;
        }
    }
    if (with_wheels) {
        std::uint8_t wheel_op{};
        if (!r.scalar(wheel_op) || wheel_op > 2) return false;
        if (wheel_op == 1) {
            dst.wheel_state.reset();
        } else if (wheel_op == 2) {
            VehicleWheelState w{};
            if (!read_wheel_state(r, w)) return false;
            dst.wheel_state = w;
        }
    }
    return true;
}

bool decode_v2_frame(Reader& a, Frame& f) {
    f.has_v2_scene = true;
    std::uint32_t entity_count{};
    if (!a.scalar(f.generation) || !f.generation ||
        !a.scalar(f.tick_id) || !a.scalar(f.scene_flags) ||
        !read_v2_world_and_cam(a, f) ||
        !a.scalar(entity_count) || entity_count > max_v2_entities ||
        std::size_t(entity_count) > a.left / 90)
        return false;
    std::vector<FlatEntity> flat;
    flat.reserve(entity_count);
    for (std::uint32_t i = 0; i < entity_count; ++i) {
        FlatEntity e;
        if (!read_full_entity_v2(a, e)) return false;
        flat.push_back(std::move(e));
    }
    if (a.left) return false;
    unflatten_entities(flat, nullptr, f);
    return true;
}

bool decode_v3_frame(Reader& a, Frame& f) {
    f.has_v2_scene = true;
    std::uint32_t entity_count{};
    if (!a.scalar(f.generation) || !f.generation ||
        !a.scalar(f.tick_id) || !a.scalar(f.scene_flags) ||
        !read_v2_world_and_cam(a, f) ||
        !a.scalar(entity_count) || entity_count > max_v2_entities ||
        std::size_t(entity_count) > a.left / 98)
        return false;
    const bool with_appearance = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) != 0;
    std::vector<FlatEntity> flat;
    flat.reserve(entity_count);
    for (std::uint32_t i = 0; i < entity_count; ++i) {
        FlatEntity e;
        if (!read_full_entity_v3(a, e, with_appearance)) return false;
        flat.push_back(std::move(e));
    }
    if (a.left) return false;
    unflatten_entities(flat, nullptr, f);
    return true;
}

bool decode_v4_frame(Reader& a, Frame& f) {
    f.has_v2_scene = true;
    std::uint32_t entity_count{};
    if (!a.scalar(f.generation) || !f.generation ||
        !a.scalar(f.tick_id) || !a.scalar(f.scene_flags) ||
        !read_v2_world_and_cam(a, f) ||
        !a.scalar(entity_count) || entity_count > max_v2_entities ||
        std::size_t(entity_count) > a.left / 98)
        return false;
    const bool with_appearance = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) != 0;
    const bool with_paint_ext = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT) != 0;
    const bool with_wheels = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS) != 0;
    std::vector<FlatEntity> flat;
    flat.reserve(entity_count);
    for (std::uint32_t i = 0; i < entity_count; ++i) {
        FlatEntity e;
        if (!read_full_entity_v3(a, e, with_appearance, with_paint_ext, with_wheels)) return false;
        flat.push_back(std::move(e));
    }
    if (a.left) return false;
    unflatten_entities(flat, nullptr, f);
    return true;
}

float distance3(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool is_teleport(const Transform& a, const Transform& b, std::uint64_t dt_us) {
    const float dist = distance3(a.position, b.position);
    if (dist <= teleport_distance_m) return false;
    if (dt_us == 0) return true;
    const float dt_s = static_cast<float>(dt_us) * 1e-6f;
    return (dist / dt_s) > teleport_speed_mps;
}

std::vector<BoneQts> interpolate_bones(const std::vector<BoneQts>& a, const std::vector<BoneQts>& b, float alpha) {
    if (a.empty() || a.size() != b.size()) return alpha < 0.5f ? a : b;
    std::vector<BoneQts> out(a.size());
    const float inv = 1.0f - alpha;
    for (std::size_t i = 0; i < a.size(); ++i) {
        out[i].quat = slerp_quat(a[i].quat, b[i].quat, alpha);
        for (unsigned k = 0; k < 3; ++k) {
            out[i].trans[k] = inv * a[i].trans[k] + alpha * b[i].trans[k];
            // Avoid interpolating through zero on signed-scale mirror flips.
            if (a[i].scale[k] * b[i].scale[k] < 0.0f)
                out[i].scale[k] = alpha < 0.5f ? a[i].scale[k] : b[i].scale[k];
            else
                out[i].scale[k] = inv * a[i].scale[k] + alpha * b[i].scale[k];
        }
    }
    return out;
}

// Samples that would let a body twitch. The first sample of a take has no joints at all,
// passers-by lose theirs for a moment, and the title now and then draws a body for a single
// picture in another detail, with other joints. Left alone the body stands there as a doll,
// stands still, or loses its fingers for that moment. Between two samples with the same joints
// such a sample is blended; where joints are missing at one end the nearest ones count.
constexpr std::uint64_t max_joint_gap_us = 250000;
constexpr std::uint64_t max_odd_detail_us = 140000;
template <class List>
void mend_joint_gaps(std::vector<TimedFrame>& frames, List Frame::*list) {
    using Actor = typename List::value_type::value_type;
    struct Sample { TimedFrame* frame{}; Actor* actor{}; bool recorded{}; };
    constexpr std::uint32_t joint_flags = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONES_LOCAL;
    std::unordered_map<std::uint64_t, std::vector<Sample>> lanes;
    for (auto& f : frames)
        if (auto& actors = f.frame.*list)
            for (auto& a : *actors)
                if (a.stable_id) lanes[a.stable_id].push_back({&f, &a, !a.qts_bones.empty()});
    const auto same_body = [](const Actor& a, const Actor& b) {
        return a.model_hash == b.model_hash && a.parent_id == b.parent_id && a.seat_or_slot == b.seat_or_slot;
    };
    const auto same_joints = [](const Actor& a, const Actor& b) {
        return a.bone_layout_id == b.bone_layout_id && a.qts_bones.size() == b.qts_bones.size();
    };
    const auto take_over = [&](Sample& to, const Sample& from) {
        to.actor->bone_layout_id = from.actor->bone_layout_id;
        // A sample in which nobody has joints does not say of what kind they are.
        auto& flags = to.frame->frame.scene_flags;
        if (!(flags & joint_flags)) flags |= from.frame->frame.scene_flags & joint_flags;
    };
    for (auto& entry : lanes) {
        auto& lane = entry.second;
        for (std::size_t i = 0; i < lane.size(); ++i) {
            const auto& a = lane[i];
            if (!a.recorded) continue;
            bool missing = false;
            for (std::size_t j = i + 1; j < lane.size(); ++j) {
                const auto& b = lane[j];
                const auto span = b.frame->time_us - a.frame->time_us;
                if (span > max_joint_gap_us || !same_body(*a.actor, *b.actor)) break;
                missing |= !b.recorded;
                if (!b.recorded || !same_joints(*a.actor, *b.actor)) continue;
                if (j == i + 1 || (!missing && span > max_odd_detail_us)) break;
                for (std::size_t k = i + 1; k < j; ++k) {
                    const double at = double(lane[k].frame->time_us - a.frame->time_us) / double(span);
                    lane[k].actor->qts_bones =
                        interpolate_bones(a.actor->qts_bones, b.actor->qts_bones, static_cast<float>(at));
                    take_over(lane[k], a);
                }
                i = j - 1;
                break;
            }
        }
        for (std::size_t i = 0; i < lane.size(); ++i) {
            if (!lane[i].actor->qts_bones.empty()) continue;
            const Sample* nearest = nullptr;
            auto best = max_joint_gap_us + 1;
            const auto look = [&](const Sample& s, std::uint64_t away) {
                if (away >= best) return false;
                if (s.recorded && same_body(*s.actor, *lane[i].actor)) { nearest = &s; best = away; return false; }
                return true;
            };
            for (std::size_t j = i; j-- > 0 && look(lane[j], lane[i].frame->time_us - lane[j].frame->time_us);) {}
            for (std::size_t j = i + 1; j < lane.size() &&
                 look(lane[j], lane[j].frame->time_us - lane[i].frame->time_us); ++j) {}
            if (!nearest) continue;
            lane[i].actor->qts_bones = nearest->actor->qts_bones;
            take_over(lane[i], *nearest);
        }
    }
}
} // namespace

std::uint64_t fallback_bone_layout_id(std::uint64_t model_hash, std::uint32_t kind,
                                      std::uint32_t bone_count, std::uint32_t scene_flags) noexcept {
    if (!bone_count) return 0;
    std::uint64_t h = 14695981039346656037ULL;
    const std::uint64_t space_bits = scene_flags & (XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONES_LOCAL);
    const std::uint64_t fields[4] = {model_hash, kind, bone_count, space_bits};
    for (std::uint64_t v : fields) {
        for (unsigned i = 0; i < 8; ++i) {
            h ^= static_cast<std::uint8_t>(v >> (8 * i));
            h *= 1099511628211ULL;
        }
    }
    return h ? h : 1ULL;
}

void accum_bones_span(const std::vector<BoneQts>& qts_bones, std::uint32_t scene_flags,
                      std::size_t& out_offset, std::size_t& out_count) noexcept {
    const bool dual = (scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_LOCAL) != 0 &&
                      (scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_ACCUM) != 0;
    if (dual && qts_bones.size() >= 3 && (qts_bones.size() % 2 == 1)) {
        const std::size_t m = (qts_bones.size() - 1) / 2;
        out_offset = m + 1;
        out_count = m;
        return;
    }
    out_offset = 0;
    out_count = qts_bones.size();
}

BoneLayout infer_bone_layout(std::uint64_t layout_id, const std::vector<BoneQts>& qts_bones,
                             std::uint32_t scene_flags) noexcept {
    BoneLayout layout{};
    layout.layout_id = layout_id;
    layout.bone_count = static_cast<std::uint16_t>(std::min<std::size_t>(qts_bones.size(), max_v2_bones));
    std::size_t off = 0, m = 0;
    accum_bones_span(qts_bones, scene_flags, off, m);
    layout.mapped_count = static_cast<std::uint16_t>(std::min<std::size_t>(m, max_v2_bones));
    if (m == 0) return layout;

    float min_z = qts_bones[off].trans[2];
    float max_z = min_z;
    for (std::size_t i = 0; i < m; ++i) {
        const float z = qts_bones[off + i].trans[2];
        if (std::isfinite(z)) {
            min_z = std::min(min_z, z);
            max_z = std::max(max_z, z);
        }
    }

    const float span_z = max_z - min_z;
    if (span_z > 0.3f) {
        auto used = [&](std::size_t idx) {
            const auto u = static_cast<std::uint16_t>(idx);
            return u == layout.head_index || u == layout.spine_index ||
                   u == layout.pelvis_index || u == layout.hand_r_index || u == layout.hand_l_index;
        };
        // 1. Head: highest Z near centerline (|x| <= 0.30 m), fallback to global highest Z.
        std::size_t best_head = SIZE_MAX;
        float best_head_z = -1e9f;
        for (std::size_t i = 0; i < m; ++i) {
            const auto& t = qts_bones[off + i].trans;
            if (std::fabs(t[0]) <= 0.30f && t[2] > best_head_z) {
                best_head_z = t[2];
                best_head = i;
            }
        }
        if (best_head == SIZE_MAX) {
            for (std::size_t i = 0; i < m; ++i) {
                if (qts_bones[off + i].trans[2] > best_head_z) {
                    best_head_z = qts_bones[off + i].trans[2];
                    best_head = i;
                }
            }
        }
        if (best_head != SIZE_MAX) layout.head_index = static_cast<std::uint16_t>(best_head);

        // 2. Spine: closest to 70% of height along the centerline (|x| penalized).
        const float target_spine_z = min_z + 0.70f * span_z;
        std::size_t best_spine = SIZE_MAX;
        float best_spine_err = 1e9f;
        for (std::size_t i = 0; i < m; ++i) {
            if (used(i)) continue;
            const auto& t = qts_bones[off + i].trans;
            const float err = std::fabs(t[2] - target_spine_z) + 2.0f * std::fabs(t[0]);
            if (err < best_spine_err) { best_spine_err = err; best_spine = i; }
        }
        if (best_spine != SIZE_MAX) layout.spine_index = static_cast<std::uint16_t>(best_spine);

        // 3. Pelvis: closest to 50% of height along the centerline (|x| penalized).
        const float target_pelvis_z = min_z + 0.50f * span_z;
        std::size_t best_pelvis = SIZE_MAX;
        float best_pelvis_err = 1e9f;
        for (std::size_t i = 0; i < m; ++i) {
            if (used(i)) continue;
            const auto& t = qts_bones[off + i].trans;
            const float err = std::fabs(t[2] - target_pelvis_z) + 2.0f * std::fabs(t[0]);
            if (err < best_pelvis_err) { best_pelvis_err = err; best_pelvis = i; }
        }
        if (best_pelvis != SIZE_MAX) layout.pelvis_index = static_cast<std::uint16_t>(best_pelvis);

        // 4. Right hand (+X extreme) and Left hand (-X extreme) in upper/mid body.
        const float min_hand_z = min_z + 0.25f * span_z;
        std::size_t best_r = SIZE_MAX, best_l = SIZE_MAX;
        float max_x = -1e9f, min_x = 1e9f;
        for (std::size_t i = 0; i < m; ++i) {
            if (used(i)) continue;
            const auto& t = qts_bones[off + i].trans;
            const float bonus = (t[2] >= min_hand_z) ? 0.0f : -10.0f;
            if (t[0] + bonus > max_x) { max_x = t[0] + bonus; best_r = i; }
        }
        if (best_r != SIZE_MAX) layout.hand_r_index = static_cast<std::uint16_t>(best_r);
        for (std::size_t i = 0; i < m; ++i) {
            if (used(i)) continue;
            const auto& t = qts_bones[off + i].trans;
            const float bonus = (t[2] >= min_hand_z) ? 0.0f : 10.0f;
            if (t[0] + bonus < min_x) { min_x = t[0] + bonus; best_l = i; }
        }
        if (best_l != SIZE_MAX) layout.hand_l_index = static_cast<std::uint16_t>(best_l);
    } else {
        // Fallback when rest positions have negligible Z spread.
        layout.pelvis_index = 0;
        if (m > 1) layout.spine_index = 1;
        if (m > 2) layout.head_index = 2;
        if (m > 3) layout.hand_l_index = 3;
        if (m > 4) layout.hand_r_index = 4;
    }
    return layout;
}

std::array<float, 4> basis_to_quat(const std::array<std::array<float, 3>, 3>& axes) {
    const float m00 = axes[0][0], m01 = axes[0][1], m02 = axes[0][2];
    const float m10 = axes[1][0], m11 = axes[1][1], m12 = axes[1][2];
    const float m20 = axes[2][0], m21 = axes[2][1], m22 = axes[2][2];
    const float trace = m00 + m11 + m22;
    std::array<float, 4> q{0.f, 0.f, 0.f, 1.f};
    if (trace > 0.0f) {
        const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + trace));
        if (s > 1e-6f) {
            q[3] = 0.25f * s;
            q[0] = (m12 - m21) / s;
            q[1] = (m20 - m02) / s;
            q[2] = (m01 - m10) / s;
        }
    } else if (m00 >= m11 && m00 >= m22) {
        const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m00 - m11 - m22));
        if (s > 1e-6f) {
            q[3] = (m12 - m21) / s;
            q[0] = 0.25f * s;
            q[1] = (m01 + m10) / s;
            q[2] = (m20 + m02) / s;
        }
    } else if (m11 >= m22) {
        const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m11 - m00 - m22));
        if (s > 1e-6f) {
            q[3] = (m20 - m02) / s;
            q[0] = (m01 + m10) / s;
            q[1] = 0.25f * s;
            q[2] = (m12 + m21) / s;
        }
    } else {
        const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m22 - m00 - m11));
        if (s > 1e-6f) {
            q[3] = (m01 - m10) / s;
            q[0] = (m20 + m02) / s;
            q[1] = (m12 + m21) / s;
            q[2] = 0.25f * s;
        }
    }
    return normalize_quat(q);
}

std::array<std::array<float, 3>, 3> quat_to_basis(const std::array<float, 4>& quat) {
    const auto q = normalize_quat(quat);
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    return {{
        {1.f - 2.f*(y*y + z*z), 2.f*(x*y + w*z),       2.f*(x*z - w*y)},
        {2.f*(x*y - w*z),       1.f - 2.f*(x*x + z*z), 2.f*(y*z + w*x)},
        {2.f*(x*z + w*y),       2.f*(y*z - w*x),       1.f - 2.f*(x*x + y*y)}
    }};
}

std::array<float, 4> slerp_quat(const std::array<float, 4>& a_in, const std::array<float, 4>& b_in, float alpha) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const auto a = normalize_quat(a_in);
    auto b = normalize_quat(b_in);
    float dot = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
    if (dot < 0.0f) {
        dot = -dot;
        for (float& v : b) v = -v;
    }
    if (dot > 0.9995f) {
        const float inv = 1.0f - alpha;
        return normalize_quat({
            inv * a[0] + alpha * b[0],
            inv * a[1] + alpha * b[1],
            inv * a[2] + alpha * b[2],
            inv * a[3] + alpha * b[3]
        });
    }
    dot = std::clamp(dot, -1.0f, 1.0f);
    const float theta = std::acos(dot);
    const float sin_theta = std::sin(theta);
    if (sin_theta < 1e-6f) return a;
    const float w0 = std::sin((1.0f - alpha) * theta) / sin_theta;
    const float w1 = std::sin(alpha * theta) / sin_theta;
    return normalize_quat({
        w0 * a[0] + w1 * b[0],
        w0 * a[1] + w1 * b[1],
        w0 * a[2] + w1 * b[2],
        w0 * a[3] + w1 * b[3]
    });
}

Transform interpolate_transform(const Transform& a, const Transform& b, float alpha) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const float inv = 1.0f - alpha;
    Transform out{};
    out.axes = quat_to_basis(slerp_quat(basis_to_quat(a.axes), basis_to_quat(b.axes), alpha));
    for (unsigned i = 0; i < 3; ++i)
        out.position[i] = inv * a.position[i] + alpha * b.position[i];
    return out;
}

bool interpolate_frames(const Frame& a, const Frame& b, float alpha, std::uint64_t dt_us,
                        Frame& out, bool* cut) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const bool frame_cut = (a.generation != b.generation) || (dt_us > max_interp_gap_us);
    if (cut) *cut = frame_cut;
    if (alpha <= 0.0f || (frame_cut && alpha < 1.0f)) {
        out = a;
        return true;
    }
    if (alpha >= 1.0f || frame_cut) {
        out = b;
        return true;
    }

    Frame result{};
    result.generation = a.generation;
    result.tick_id = alpha < 0.5f ? a.tick_id : b.tick_id;
    result.scene_flags = a.scene_flags;
    result.has_v2_scene = a.has_v2_scene || b.has_v2_scene;
    result.world = alpha < 0.5f ? a.world : b.world;
    // A blend belongs to its pair of weathers; between two pairs there is none.
    const bool same_weathers = a.weather_from == b.weather_from && a.weather_to == b.weather_to;
    const auto& weather = alpha < 0.5f ? a : b;
    result.weather_from = weather.weather_from;
    result.weather_to = weather.weather_to;
    result.weather_blend = same_weathers ? (1.0f - alpha) * a.weather_blend + alpha * b.weather_blend
                                         : weather.weather_blend;

    if (a.camera && b.camera) {
        Transform ca{{a.camera->right, a.camera->up, a.camera->back}, a.camera->position};
        Transform cb{{b.camera->right, b.camera->up, b.camera->back}, b.camera->position};
        if (is_teleport(ca, cb, dt_us)) {
            result.camera = *a.camera;
            if (cut) *cut = true;
        } else {
            const auto ci = interpolate_transform(ca, cb, alpha);
            replay_editor::camera::Pose pose{};
            pose.right = ci.axes[0];
            pose.up = ci.axes[1];
            pose.back = ci.axes[2];
            pose.position = ci.position;
            pose.vertical_fov_degrees = (1.0f - alpha) * a.camera->vertical_fov_degrees +
                                        alpha * b.camera->vertical_fov_degrees;
            if (replay_editor::camera::valid(pose)) result.camera = pose;
            else result.camera = *a.camera;
        }
    } else {
        result.camera = a.camera;
    }

    auto interp_list = [&](const auto& opt_a, const auto& opt_b, auto& opt_out) {
        using Vec = typename std::decay_t<decltype(*opt_a)>;
        using Elem = typename Vec::value_type;
        auto& dst = opt_out.emplace();
        if (!opt_a) return;
        std::unordered_map<std::uint64_t, const Elem*> map_b;
        if (opt_b) {
            for (const auto& eb : *opt_b) {
                const std::uint64_t key = eb.stable_id ? eb.stable_id : std::uint64_t(eb.handle);
                map_b.emplace(key, &eb);
            }
        }
        dst.reserve(opt_a->size());
        for (const auto& ea : *opt_a) {
            const std::uint64_t key = ea.stable_id ? ea.stable_id : std::uint64_t(ea.handle);
            auto it = map_b.find(key);
            if (it == map_b.end()) {
                // Entity disappears at frame b: hold pose a until t reaches b.
                dst.push_back(ea);
                continue;
            }
            const Elem& eb = *it->second;
            if (ea.model_hash != eb.model_hash || is_teleport(ea.transform, eb.transform, dt_us)) {
                // Cut on teleport or model swap: never interpolate across discontinuity.
                dst.push_back(ea);
                if (cut) *cut = true;
                continue;
            }
            Elem merged = ea;
            merged.transform = interpolate_transform(ea.transform, eb.transform, alpha);
            const bool layout_mismatch = (!ea.qts_bones.empty() && !eb.qts_bones.empty()) &&
                (ea.bone_layout_id != eb.bone_layout_id || ea.qts_bones.size() != eb.qts_bones.size());
            const bool seat_change = (ea.parent_id != eb.parent_id || ea.seat_or_slot != eb.seat_or_slot);
            if (seat_change) {
                merged.qts_bones = ea.qts_bones;
                merged.bone_layout_id = ea.bone_layout_id;
                if (cut) *cut = true;
            } else if (layout_mismatch) {
                // The title drew the body in another detail. The two lists do not blend; the nearer
                // one is at most half a sample away from the body, which goes on moving.
                const Elem& nearer = alpha <= 0.5f ? ea : eb;
                merged.qts_bones = nearer.qts_bones;
                merged.bone_layout_id = nearer.bone_layout_id;
                if (cut) *cut = true;
            } else {
                merged.qts_bones = interpolate_bones(ea.qts_bones, eb.qts_bones, alpha);
                // Joints that come from one side only keep that side's layout.
                if (ea.qts_bones.size() != eb.qts_bones.size())
                    merged.bone_layout_id = alpha < 0.5f ? ea.bone_layout_id : eb.bone_layout_id;
            }
            if (ea.appearance && eb.appearance) {
                EntityAppearance app = (alpha < 0.5f) ? *ea.appearance : *eb.appearance;
                const float inv = 1.0f - alpha;
                if ((ea.appearance->appear_flags & XIAOHU_APPEAR_HAS_DIRT) &&
                    (eb.appearance->appear_flags & XIAOHU_APPEAR_HAS_DIRT)) {
                    app.dirt_level = inv * ea.appearance->dirt_level + alpha * eb.appearance->dirt_level;
                }
                if ((ea.appearance->appear_flags & XIAOHU_APPEAR_HAS_DOORS) &&
                    (eb.appearance->appear_flags & XIAOHU_APPEAR_HAS_DOORS)) {
                    const std::uint8_t both = ea.appearance->door_present_mask & eb.appearance->door_present_mask;
                    for (unsigned d = 0; d < 6; ++d) {
                        if (both & (1u << d)) {
                            app.door_open_ratios[d] = inv * ea.appearance->door_open_ratios[d] +
                                                      alpha * eb.appearance->door_open_ratios[d];
                        }
                    }
                }
                merged.appearance = app;
            } else {
                merged.appearance = ea.appearance;
            }
            if constexpr (std::is_same_v<Elem, Vehicle>) {
                if (ea.paint_ext && eb.paint_ext) {
                    VehiclePaintExt pe = (alpha < 0.5f) ? *ea.paint_ext : *eb.paint_ext;
                    const float inv = 1.0f - alpha;
                    if ((ea.paint_ext->paint_flags & XIAOHU_PAINT_EXT_HAS_TINT_VECS) &&
                        (eb.paint_ext->paint_flags & XIAOHU_PAINT_EXT_HAS_TINT_VECS)) {
                        pe.tint_scalar = inv * ea.paint_ext->tint_scalar + alpha * eb.paint_ext->tint_scalar;
                        for (unsigned k = 0; k < 3; ++k) {
                            pe.tint_vec_a[k] = inv * ea.paint_ext->tint_vec_a[k] + alpha * eb.paint_ext->tint_vec_a[k];
                            pe.tint_vec_b[k] = inv * ea.paint_ext->tint_vec_b[k] + alpha * eb.paint_ext->tint_vec_b[k];
                        }
                    }
                    if ((ea.paint_ext->paint_flags & XIAOHU_PAINT_EXT_HAS_LIVERY) &&
                        (eb.paint_ext->paint_flags & XIAOHU_PAINT_EXT_HAS_LIVERY) &&
                        ea.paint_ext->livery_index == eb.paint_ext->livery_index) {
                        pe.livery_blend = inv * ea.paint_ext->livery_blend + alpha * eb.paint_ext->livery_blend;
                    }
                    merged.paint_ext = pe;
                } else {
                    merged.paint_ext = ea.paint_ext;
                }
                if (ea.wheel_state && eb.wheel_state &&
                    ea.wheel_state->wheel_count == eb.wheel_state->wheel_count) {
                    constexpr float kTwoPi = 6.2831853071795864769f;
                    constexpr float kPi = 3.1415926535897932385f;
                    const float inv = 1.0f - alpha;
                    VehicleWheelState ws = *ea.wheel_state;
                    ws.wheel_flags = ea.wheel_state->wheel_flags & eb.wheel_state->wheel_flags;
                    ws.angular_vel = inv * ea.wheel_state->angular_vel + alpha * eb.wheel_state->angular_vel;
                    const std::size_t wc = std::min<std::size_t>(ws.wheel_count, VehicleWheelState::max_wheels);
                    for (std::size_t w = 0; w < wc; ++w) {
                        ws.steer_rad[w] = inv * ea.wheel_state->steer_rad[w] + alpha * eb.wheel_state->steer_rad[w];
                        float diff = std::fmod(eb.wheel_state->spin_rad[w] - ea.wheel_state->spin_rad[w], kTwoPi);
                        if (diff > kPi) diff -= kTwoPi;
                        if (diff < -kPi) diff += kTwoPi;
                        float spin = std::fmod(ea.wheel_state->spin_rad[w] + alpha * diff, kTwoPi);
                        if (spin < 0.0f) spin += kTwoPi;
                        ws.spin_rad[w] = spin;
                    }
                    merged.wheel_state = ws;
                } else {
                    merged.wheel_state = ea.wheel_state;
                }
            }
            dst.push_back(std::move(merged));
        }
    };

    interp_list(a.characters, b.characters, result.characters);
    interp_list(a.vehicles, b.vehicles, result.vehicles);
    interp_list(a.props, b.props, result.props);
    out = std::move(result);
    return true;
}

bool encode_v2(const Frame& f, std::uint8_t* dst, std::size_t capacity, std::size_t& used) {
    used = 0;
    if (!dst || !f.generation) return false;
    std::vector<FlatEntity> flat;
    flatten_frame(f, flat);
    if (flat.size() > max_v2_entities) return false;
    Writer a{dst, capacity};
    if (!a.scalar(magic) || !a.scalar(std::uint16_t(2)) ||
        !a.scalar(f.generation) || !a.scalar(f.tick_id) || !a.scalar(f.scene_flags) ||
        !write_v2_world_and_cam(a, f) ||
        !a.scalar(static_cast<std::uint32_t>(flat.size())))
        return false;
    for (const auto& e : flat) {
        if (!write_full_entity_v2(a, e)) return false;
    }
    used = capacity - a.left;
    return true;
}

bool encode_v3(const Frame& f, std::uint8_t* dst, std::size_t capacity, std::size_t& used) {
    used = 0;
    if (!dst || !f.generation) return false;
    std::vector<FlatEntity> flat;
    flatten_frame(f, flat);
    if (flat.size() > max_v2_entities) return false;
    bool any_appearance = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) != 0;
    if (!any_appearance) {
        for (const auto& e : flat) {
            if (e.appearance.has_value()) { any_appearance = true; break; }
        }
    }
    const std::uint32_t sflags = any_appearance ? (f.scene_flags | XIAOHU_SNAPSHOT_HAS_APPEARANCE) : f.scene_flags;
    Writer a{dst, capacity};
    if (!a.scalar(magic) || !a.scalar(std::uint16_t(3)) ||
        !a.scalar(f.generation) || !a.scalar(f.tick_id) || !a.scalar(sflags) ||
        !write_v2_world_and_cam(a, f) ||
        !a.scalar(static_cast<std::uint32_t>(flat.size())))
        return false;
    for (const auto& e : flat) {
        if (!write_full_entity_v3(a, e, nullptr, any_appearance)) return false;
    }
    used = capacity - a.left;
    return true;
}

bool encode_v4(const Frame& f, std::uint8_t* dst, std::size_t capacity, std::size_t& used) {
    used = 0;
    if (!dst || !f.generation) return false;
    std::vector<FlatEntity> flat;
    flatten_frame(f, flat);
    if (flat.size() > max_v2_entities) return false;
    bool any_appearance = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) != 0;
    bool any_paint_ext = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT) != 0;
    bool any_wheels = (f.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS) != 0;
    for (const auto& e : flat) {
        if (e.appearance.has_value()) any_appearance = true;
        if (e.paint_ext.has_value()) any_paint_ext = true;
        if (e.wheel_state.has_value()) any_wheels = true;
    }
    std::uint32_t sflags = f.scene_flags;
    if (any_appearance) sflags |= XIAOHU_SNAPSHOT_HAS_APPEARANCE;
    if (any_paint_ext) sflags |= XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT;
    if (any_wheels) sflags |= XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS;
    Writer a{dst, capacity};
    if (!a.scalar(magic) || !a.scalar(std::uint16_t(4)) ||
        !a.scalar(f.generation) || !a.scalar(f.tick_id) || !a.scalar(sflags) ||
        !write_v2_world_and_cam(a, f) ||
        !a.scalar(static_cast<std::uint32_t>(flat.size())))
        return false;
    for (const auto& e : flat) {
        if (!write_full_entity_v3(a, e, nullptr, any_appearance, any_paint_ext, any_wheels)) return false;
    }
    used = capacity - a.left;
    return true;
}

bool encode(const Frame& f,std::uint8_t* dst,std::size_t capacity,std::size_t& used) {
    if (f.has_v2_scene) return encode_v4(f, dst, capacity, used);
    used=0;
    Writer a{dst,capacity};
    if (!dst || !f.generation || !a.scalar(magic) || !a.scalar(std::uint16_t(1)) ||
        !a.scalar(f.generation)) return false;
    if (f.characters && !a.section(peds,[&]{return characters(a,*f.characters);})) return false;
    if (f.vehicles && !a.section(vehs,[&]{return vehicles_list(a,*f.vehicles);})) return false;
    if (f.props && !a.section(props,[&]{return prop_list(a,*f.props);})) return false;
    if ((f.world.clock || f.world.weather) && !a.section(world_tag,[&]{return world_sample(a,f.world);})) return false;
    if (f.camera && !a.section(camera_tag,[&]{return camera(a,*f.camera);})) return false;
    used=capacity-a.left;
    return true;
}

bool decode(const std::uint8_t* src,std::size_t size,Frame& output) try {
    Reader a{src,size};
    Frame f;
    std::uint32_t tag;
    std::uint16_t version;
    if (!src || !a.scalar(tag) || tag!=magic || !a.scalar(version)) return false;
    if (version == 2) {
        if (!decode_v2_frame(a, f)) return false;
        output = std::move(f);
        return true;
    }
    if (version == 3) {
        if (!decode_v3_frame(a, f)) return false;
        output = std::move(f);
        return true;
    }
    if (version == 4) {
        if (!decode_v4_frame(a, f)) return false;
        output = std::move(f);
        return true;
    }
    if (version!=1 || !a.scalar(f.generation) || !f.generation) return false;
    bool has_world=false;
    while (a.left) {
        std::uint32_t bytes;
        if (!a.scalar(tag) || !a.scalar(version) || !a.scalar(bytes) || bytes>a.left) return false;
        Reader body{a.next,bytes};
        a.next+=bytes; a.left-=bytes;
        if (version!=1) continue;
        switch (tag) {
        case peds: if (f.characters || !characters(body,f.characters.emplace())) return false; break;
        case vehs: if (f.vehicles || !vehicles_list(body,f.vehicles.emplace())) return false; break;
        case props: if (f.props || !prop_list(body,f.props.emplace())) return false; break;
        case world_tag:
            if (has_world || !world_sample(body,f.world)) return false;
            has_world=true; break;
        case camera_tag: if (f.camera || !camera(body,f.camera.emplace())) return false; break;
        default: continue;
        }
        if (body.left) return false;
    }
    output=std::move(f);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

bool build_scene_track_v2(const std::vector<TimedFrame>& frames,
                          format::Track& out_track,
                          std::vector<format::AssetEntry>& out_assets,
                          std::uint32_t keyframe_interval_ms) try {
    if (frames.empty() || frames.size() > max_track_frames || keyframe_interval_ms == 0) return false;
    const std::uint64_t interval_us = std::uint64_t(keyframe_interval_ms) * 1000ULL;

    std::map<std::uint64_t, format::AssetEntry> asset_map;
    std::vector<std::vector<FlatEntity>> flat_frames(frames.size());
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (!frames[i].frame.generation) return false;
        if (i > 0 && frames[i].time_us < frames[i - 1].time_us) return false;
        flatten_frame(frames[i].frame, flat_frames[i]);
        if (flat_frames[i].size() > max_v2_entities) return false;
        for (const auto& e : flat_frames[i]) {
            if (!e.stable_id || e.kind < 1 || e.kind > 3) return false;
            auto it = asset_map.find(e.stable_id);
            if (it == asset_map.end()) {
                asset_map.emplace(e.stable_id, format::AssetEntry{
                    e.stable_id, e.model_hash, e.kind, e.outfit_or_flags, e.entity_flags});
            } else if (!it->second.model_hash && e.model_hash) {
                it->second.model_hash = e.model_hash;
            }
        }
    }
    if (asset_map.size() > 65536) return false;

    std::vector<format::AssetEntry> assets;
    assets.reserve(asset_map.size());
    for (const auto& kv : asset_map) assets.push_back(kv.second);

    struct BlockSpan { std::size_t begin, count; };
    std::vector<BlockSpan> spans;
    for (std::size_t i = 0; i < frames.size(); ) {
        const std::size_t start = i;
        const std::uint64_t start_time = frames[start].time_us;
        const std::uint64_t start_gen = frames[start].frame.generation;
        ++i;
        while (i < frames.size() &&
               frames[i].frame.generation == start_gen &&
               (frames[i].time_us - start_time) < interval_us) {
            ++i;
        }
        spans.push_back({start, i - start});
    }
    if (spans.size() > max_track_blocks) return false;

    VecWriter w;
    const std::uint64_t duration_us = frames.back().time_us;
    if (!w.scalar(track_magic_v2) || !w.scalar(scene_track_version_v2) || !w.scalar(std::uint16_t(0)) ||
        !w.scalar(frames.front().frame.generation) || !w.scalar(duration_us) ||
        !w.scalar(keyframe_interval_ms) ||
        !w.scalar(static_cast<std::uint32_t>(assets.size())) ||
        !w.scalar(static_cast<std::uint32_t>(spans.size())) ||
        !w.scalar(static_cast<std::uint32_t>(frames.size())))
        return false;

    for (const auto& a : assets) {
        if (!w.scalar(a.stable_id) || !w.scalar(a.model_hash) ||
            !w.scalar(a.kind) || !w.scalar(a.outfit_or_flags) || !w.scalar(a.entity_flags))
            return false;
    }

    const std::size_t index_offset = w.data.size();
    for (std::size_t b = 0; b < spans.size(); ++b) {
        if (!w.scalar(frames[spans[b].begin].time_us) ||
            !w.scalar(std::uint32_t(0)) || !w.scalar(std::uint32_t(0)))
            return false;
    }

    for (std::size_t b = 0; b < spans.size(); ++b) {
        const std::size_t block_offset = w.data.size();
        if (block_offset > UINT32_MAX) return false;
        const auto& sp = spans[b];
        if (!w.scalar(static_cast<std::uint32_t>(sp.count))) return false;

        std::map<std::uint64_t, FlatEntity> active;
        for (std::size_t k = 0; k < sp.count; ++k) {
            const std::size_t fi = sp.begin + k;
            const auto& tf = frames[fi];
            const auto& ents = flat_frames[fi];
            const std::uint8_t is_key = (k == 0) ? 1 : 0;
            if (!w.scalar(is_key) || !w.scalar(tf.time_us) ||
                !w.scalar(tf.frame.generation) || !w.scalar(tf.frame.tick_id) ||
                !w.scalar(tf.frame.scene_flags) ||
                !write_v2_world_and_cam(w, tf.frame))
                return false;

            if (is_key) {
                if (!w.scalar(static_cast<std::uint32_t>(ents.size()))) return false;
                active.clear();
                for (const auto& e : ents) {
                    if (!write_full_entity_v2(w, e)) return false;
                    active.emplace(e.stable_id, e);
                }
            } else {
                std::vector<const FlatEntity*> created;
                std::vector<const FlatEntity*> updated;
                std::vector<std::uint64_t> deleted;
                std::map<std::uint64_t, FlatEntity> next_active;
                for (const auto& e : ents) {
                    auto it = active.find(e.stable_id);
                    if (it == active.end() || it->second.model_hash != e.model_hash || it->second.kind != e.kind) {
                        if (it != active.end()) deleted.push_back(e.stable_id);
                        created.push_back(&e);
                    } else {
                        updated.push_back(&e);
                    }
                    next_active.emplace(e.stable_id, e);
                }
                for (const auto& kv : active) {
                    if (next_active.find(kv.first) == next_active.end())
                        deleted.push_back(kv.first);
                }
                if (!w.scalar(static_cast<std::uint32_t>(created.size())) ||
                    !w.scalar(static_cast<std::uint32_t>(deleted.size())) ||
                    !w.scalar(static_cast<std::uint32_t>(updated.size())))
                    return false;
                for (const auto* e : created) if (!write_full_entity_v2(w, *e)) return false;
                for (std::uint64_t id : deleted) if (!w.scalar(id)) return false;
                for (const auto* e : updated) if (!write_delta_update_v2(w, *e)) return false;
                active.swap(next_active);
            }
        }
        const std::size_t block_size = w.data.size() - block_offset;
        if (block_size > UINT32_MAX) return false;
        w.patch(index_offset + b * 16 + 8, static_cast<std::uint32_t>(block_offset));
        w.patch(index_offset + b * 16 + 12, static_cast<std::uint32_t>(block_size));
    }

    out_track = format::Track{scene_track_tag, scene_track_version_v2, std::move(w.data)};
    out_assets = std::move(assets);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

namespace {
bool build_scene_track_compressed(const std::vector<TimedFrame>& frames,
                                  format::Track& out_track,
                                  std::vector<format::AssetEntry>& out_assets,
                                  std::uint32_t keyframe_interval_ms,
                                  const std::vector<BoneLayout>* custom_layouts,
                                  std::uint16_t target_version) try {
    if (frames.empty() || frames.size() > max_track_frames || keyframe_interval_ms == 0) return false;
    const bool is_v4 = (target_version == scene_track_version);
    const std::uint64_t interval_us = std::uint64_t(keyframe_interval_ms) * 1000ULL;

    std::map<std::uint64_t, format::AssetEntry> asset_map;
    std::map<std::uint64_t, BoneLayout> layout_map;
    if (custom_layouts) {
        for (const auto& l : *custom_layouts) {
            if (l.layout_id) layout_map[l.layout_id] = l;
        }
    }

    std::vector<std::vector<FlatEntity>> flat_frames(frames.size());
    bool any_appearance = false;
    bool any_paint_ext = false;
    bool any_wheels = false;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (!frames[i].frame.generation) return false;
        if (i > 0 && frames[i].time_us < frames[i - 1].time_us) return false;
        flatten_frame(frames[i].frame, flat_frames[i]);
        if (flat_frames[i].size() > max_v2_entities) return false;
        if (frames[i].frame.scene_flags & XIAOHU_SNAPSHOT_HAS_APPEARANCE) any_appearance = true;
        if (is_v4 && (frames[i].frame.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_PAINT_EXT)) any_paint_ext = true;
        if (is_v4 && (frames[i].frame.scene_flags & XIAOHU_SNAPSHOT_HAS_VEHICLE_WHEELS)) any_wheels = true;
        for (const auto& e : flat_frames[i]) {
            if (!e.stable_id || e.kind < 1 || e.kind > 3) return false;
            if (e.appearance.has_value()) any_appearance = true;
            if (is_v4 && e.paint_ext.has_value()) any_paint_ext = true;
            if (is_v4 && e.wheel_state.has_value()) any_wheels = true;
            auto it = asset_map.find(e.stable_id);
            if (it == asset_map.end()) {
                asset_map.emplace(e.stable_id, format::AssetEntry{
                    e.stable_id, e.model_hash, e.kind, e.outfit_or_flags, e.entity_flags});
            } else if (!it->second.model_hash && e.model_hash) {
                it->second.model_hash = e.model_hash;
            }
            if (e.bone_layout_id && !e.qts_bones.empty() &&
                layout_map.find(e.bone_layout_id) == layout_map.end()) {
                layout_map.emplace(e.bone_layout_id,
                    infer_bone_layout(e.bone_layout_id, e.qts_bones, frames[i].frame.scene_flags));
            }
        }
    }
    if (asset_map.size() > 65536 || layout_map.size() > max_bone_layouts) return false;

    std::vector<format::AssetEntry> assets;
    assets.reserve(asset_map.size());
    for (const auto& kv : asset_map) assets.push_back(kv.second);

    std::vector<BoneLayout> layouts;
    layouts.reserve(layout_map.size());
    for (const auto& kv : layout_map) layouts.push_back(kv.second);

    // Partition into ~2 s keyframe blocks (also split on generation change).
    struct BlockSpan { std::size_t begin, count; };
    std::vector<BlockSpan> spans;
    for (std::size_t i = 0; i < frames.size(); ) {
        const std::size_t start = i;
        const std::uint64_t start_time = frames[start].time_us;
        const std::uint64_t start_gen = frames[start].frame.generation;
        ++i;
        while (i < frames.size() &&
               frames[i].frame.generation == start_gen &&
               (frames[i].time_us - start_time) < interval_us) {
            ++i;
        }
        spans.push_back({start, i - start});
    }
    if (spans.size() > max_track_blocks) return false;

    VecWriter w;
    // Header (44 bytes): magic(4), version(2), flags(2), generation(8), duration_us(8),
    // keyframe_interval_ms(4), asset_count(4), layout_count(4), block_count(4), total_frames(4).
    const std::uint64_t duration_us = frames.back().time_us;
    std::uint16_t track_flags = 0;
    if (any_appearance) track_flags |= track_flag_appearance;
    if (is_v4 && any_paint_ext) track_flags |= track_flag_paint_ext;
    if (is_v4 && any_wheels) track_flags |= track_flag_wheels;
    const std::uint32_t track_magic = is_v4 ? track_magic_v4 : track_magic_v3;
    if (!w.scalar(track_magic) || !w.scalar(target_version) || !w.scalar(track_flags) ||
        !w.scalar(frames.front().frame.generation) || !w.scalar(duration_us) ||
        !w.scalar(keyframe_interval_ms) ||
        !w.scalar(static_cast<std::uint32_t>(assets.size())) ||
        !w.scalar(static_cast<std::uint32_t>(layouts.size())) ||
        !w.scalar(static_cast<std::uint32_t>(spans.size())) ||
        !w.scalar(static_cast<std::uint32_t>(frames.size())))
        return false;

    // Asset manifest table (28 bytes each).
    for (const auto& a : assets) {
        if (!w.scalar(a.stable_id) || !w.scalar(a.model_hash) ||
            !w.scalar(a.kind) || !w.scalar(a.outfit_or_flags) || !w.scalar(a.entity_flags))
            return false;
    }

    // Bone layout table (22 bytes each).
    for (const auto& l : layouts) {
        if (!w.scalar(l.layout_id) || !w.scalar(l.bone_count) || !w.scalar(l.mapped_count) ||
            !w.scalar(l.pelvis_index) || !w.scalar(l.spine_index) || !w.scalar(l.head_index) ||
            !w.scalar(l.hand_l_index) || !w.scalar(l.hand_r_index))
            return false;
    }

    // Reserve Block Seek Index (16 bytes per block).
    const std::size_t index_offset = w.data.size();
    for (std::size_t b = 0; b < spans.size(); ++b) {
        if (!w.scalar(frames[spans[b].begin].time_us) ||
            !w.scalar(std::uint32_t(0)) || !w.scalar(std::uint32_t(0)))
            return false;
    }

    // Write keyframe blocks with quantized bone deltas (zero-drift encoder reconstruction).
    for (std::size_t b = 0; b < spans.size(); ++b) {
        const std::size_t block_offset = w.data.size();
        if (block_offset > UINT32_MAX) return false;
        const auto& sp = spans[b];
        if (!w.scalar(static_cast<std::uint32_t>(sp.count))) return false;

        std::map<std::uint64_t, FlatEntity> active_recon;
        for (std::size_t k = 0; k < sp.count; ++k) {
            const std::size_t fi = sp.begin + k;
            const auto& tf = frames[fi];
            const auto& ents = flat_frames[fi];
            const std::uint8_t is_key = (k == 0) ? 1 : 0;
            if (!w.scalar(is_key) || !w.scalar(tf.time_us) ||
                !w.scalar(tf.frame.generation) || !w.scalar(tf.frame.tick_id) ||
                !w.scalar(tf.frame.scene_flags) ||
                !write_v2_world_and_cam(w, tf.frame))
                return false;

            if (is_key) {
                if (!w.scalar(static_cast<std::uint32_t>(ents.size()))) return false;
                active_recon.clear();
                for (const auto& e : ents) {
                    FlatEntity recon = e;
                    if (!write_full_entity_v3(w, e, &recon.qts_bones, any_appearance,
                                              is_v4 && any_paint_ext, is_v4 && any_wheels))
                        return false;
                    active_recon.emplace(e.stable_id, std::move(recon));
                }
            } else {
                std::vector<const FlatEntity*> created;
                std::vector<const FlatEntity*> updated;
                std::vector<std::uint64_t> deleted;
                for (const auto& e : ents) {
                    auto it = active_recon.find(e.stable_id);
                    if (it == active_recon.end() || it->second.model_hash != e.model_hash || it->second.kind != e.kind) {
                        if (it != active_recon.end()) deleted.push_back(e.stable_id);
                        created.push_back(&e);
                    } else {
                        updated.push_back(&e);
                    }
                }
                for (const auto& kv : active_recon) {
                    const bool still_present = std::any_of(ents.begin(), ents.end(),
                        [&](const FlatEntity& e) { return e.stable_id == kv.first; });
                    if (!still_present) deleted.push_back(kv.first);
                }

                if (!w.scalar(static_cast<std::uint32_t>(created.size())) ||
                    !w.scalar(static_cast<std::uint32_t>(deleted.size())) ||
                    !w.scalar(static_cast<std::uint32_t>(updated.size())))
                    return false;

                std::map<std::uint64_t, FlatEntity> next_recon;
                for (const auto* e : created) {
                    FlatEntity recon = *e;
                    if (!write_full_entity_v3(w, *e, &recon.qts_bones, any_appearance,
                                              is_v4 && any_paint_ext, is_v4 && any_wheels))
                        return false;
                    next_recon[e->stable_id] = std::move(recon);
                }
                for (std::uint64_t id : deleted) {
                    if (!w.scalar(id)) return false;
                }
                for (const auto* e : updated) {
                    const auto& prev = active_recon.at(e->stable_id);
                    FlatEntity recon{};
                    if (!write_delta_update_v3(w, prev, *e, recon, any_appearance,
                                               is_v4 && any_paint_ext, is_v4 && any_wheels))
                        return false;
                    next_recon[e->stable_id] = std::move(recon);
                }
                active_recon.swap(next_recon);
            }
        }
        const std::size_t block_size = w.data.size() - block_offset;
        if (block_size > UINT32_MAX) return false;
        w.patch(index_offset + b * 16 + 8, static_cast<std::uint32_t>(block_offset));
        w.patch(index_offset + b * 16 + 12, static_cast<std::uint32_t>(block_size));
    }

    out_track = format::Track{scene_track_tag, target_version, std::move(w.data)};
    out_assets = std::move(assets);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}
} // namespace

bool build_scene_track_v3(const std::vector<TimedFrame>& frames,
                          format::Track& out_track,
                          std::vector<format::AssetEntry>& out_assets,
                          std::uint32_t keyframe_interval_ms,
                          const std::vector<BoneLayout>* custom_layouts) {
    return build_scene_track_compressed(frames, out_track, out_assets, keyframe_interval_ms,
                                        custom_layouts, scene_track_version_v3);
}

bool build_scene_track(const std::vector<TimedFrame>& frames,
                       format::Track& out_track,
                       std::vector<format::AssetEntry>& out_assets,
                       std::uint32_t keyframe_interval_ms,
                       const std::vector<BoneLayout>* custom_layouts) {
    return build_scene_track_compressed(frames, out_track, out_assets, keyframe_interval_ms,
                                        custom_layouts, scene_track_version);
}

struct SceneBlockBuilder::State {
    SceneBlock block;
    VecWriter w;
    std::vector<FlatEntity> flat;
    std::unordered_map<std::uint64_t, FlatEntity> active, next;
    std::unordered_map<std::uint64_t, std::size_t> asset_index;
};
SceneBlockBuilder::SceneBlockBuilder() : state_(std::make_unique<State>()) {}
SceneBlockBuilder::~SceneBlockBuilder() = default;
bool SceneBlockBuilder::empty() const noexcept { return !state_->block.frames; }
std::uint64_t SceneBlockBuilder::first_us() const noexcept { return state_->block.first_us; }
std::uint64_t SceneBlockBuilder::last_us() const noexcept { return state_->block.last_us; }
std::size_t SceneBlockBuilder::bytes() const noexcept { return state_->w.data.size(); }

bool SceneBlockBuilder::add(std::uint64_t time_us, const Frame& frame) {
    auto& s = *state_;
    auto& b = s.block;
    const bool is_key = !b.frames;
    if (!frame.generation || (!is_key && (frame.generation != b.generation || time_us < b.last_us))) return false;
    const std::size_t mark = s.w.data.size();
    // A sample that cannot be written must not leave half of itself behind.
    const auto undo = [&] { s.w.data.resize(mark); return false; };
    try {
        flatten_frame(frame, s.flat);
        if (s.flat.size() > max_v2_entities) return false;
        for (const auto& e : s.flat)
            if (!e.stable_id || e.kind < 1 || e.kind > 3) return false;
        auto& w = s.w;
        if (is_key && !w.scalar(std::uint32_t(0))) return undo();
        const auto time_at = w.data.size() + 1;
        if (!w.scalar(std::uint8_t(is_key ? 1 : 0)) || !w.scalar(time_us) || !w.scalar(frame.generation) ||
            !w.scalar(frame.tick_id) || !w.scalar(frame.scene_flags) || !write_v2_world_and_cam(w, frame))
            return undo();
        s.next.clear();
        s.next.reserve(s.flat.size());
        if (is_key) {
            if (!w.scalar(static_cast<std::uint32_t>(s.flat.size()))) return undo();
            for (auto& e : s.flat) {
                std::vector<BoneQts> bones;
                if (!write_full_entity_v3(w, e, &bones, true, true, true)) return undo();
                const auto id = e.stable_id;
                e.qts_bones = std::move(bones);
                if (!s.next.emplace(id, std::move(e)).second) return undo();
            }
        } else {
            std::vector<FlatEntity*> created, updated;
            std::vector<std::uint64_t> deleted;
            std::unordered_map<std::uint64_t, bool> present;
            present.reserve(s.flat.size());
            for (auto& e : s.flat) {
                if (!present.emplace(e.stable_id, true).second) return undo();
                const auto it = s.active.find(e.stable_id);
                if (it != s.active.end() && it->second.model_hash == e.model_hash && it->second.kind == e.kind) {
                    updated.push_back(&e);
                    continue;
                }
                if (it != s.active.end()) deleted.push_back(e.stable_id);
                created.push_back(&e);
            }
            for (const auto& kv : s.active)
                if (!present.count(kv.first)) deleted.push_back(kv.first);
            if (!w.scalar(static_cast<std::uint32_t>(created.size())) ||
                !w.scalar(static_cast<std::uint32_t>(deleted.size())) ||
                !w.scalar(static_cast<std::uint32_t>(updated.size())))
                return undo();
            for (auto* e : created) {
                std::vector<BoneQts> bones;
                if (!write_full_entity_v3(w, *e, &bones, true, true, true)) return undo();
                const auto id = e->stable_id;
                e->qts_bones = std::move(bones);
                s.next.emplace(id, std::move(*e));
            }
            for (const auto id : deleted) if (!w.scalar(id)) return undo();
            for (auto* e : updated) {
                FlatEntity recon{};
                if (!write_delta_update_v3(w, s.active.at(e->stable_id), *e, recon, true, true, true)) return undo();
                s.next.emplace(e->stable_id, std::move(recon));
            }
        }
        for (const auto& kv : s.next) {
            const auto& e = kv.second;
            const auto entry = s.asset_index.emplace(e.stable_id, b.assets.size());
            if (entry.second) {
                try {
                    b.assets.push_back({e.stable_id, e.model_hash, e.kind, e.outfit_or_flags, e.entity_flags});
                } catch (...) { // An index without its entry must not outlive a failed allocation.
                    s.asset_index.erase(entry.first);
                    throw;
                }
            } else if (!b.assets[entry.first->second].model_hash)
                b.assets[entry.first->second].model_hash = e.model_hash;
            if (e.bone_layout_id && !e.qts_bones.empty() &&
                std::none_of(b.layouts.begin(), b.layouts.end(),
                             [&](const BoneLayout& l) { return l.layout_id == e.bone_layout_id; }))
                b.layouts.push_back(infer_bone_layout(e.bone_layout_id, e.qts_bones, frame.scene_flags));
        }
        b.time_offsets.push_back(static_cast<std::uint32_t>(time_at));
        s.active.swap(s.next);
        if (is_key) {
            b.generation = frame.generation;
            b.first_us = time_us;
        }
        b.last_us = time_us;
        ++b.frames;
        return true;
    } catch (const std::bad_alloc&) {
        return undo();
    }
}

bool SceneBlockBuilder::finish(SceneBlock& out) {
    if (empty()) return false;
    auto& s = *state_;
    s.w.patch(0, s.block.frames);
    try {
        s.block.data.assign(s.w.data.begin(), s.w.data.end()); // exact size, keeps the working buffer
        out = std::move(s.block);
    } catch (const std::bad_alloc&) {
        out = {};
    }
    s.block = {};
    s.w.data.clear();
    s.active.clear();
    s.asset_index.clear();
    return out.frames != 0;
}

bool scene_track_head(const std::vector<const SceneBlock*>& blocks, std::uint64_t origin_us,
                      format::Bytes& head, std::vector<format::AssetEntry>& assets) try {
    if (blocks.empty() || blocks.size() > max_track_blocks) return false;
    std::map<std::uint64_t, format::AssetEntry> asset_map;
    std::map<std::uint64_t, BoneLayout> layout_map;
    std::uint64_t frames = 0;
    for (const auto* b : blocks) {
        if (!b || !b->frames || !b->size() || b->size() > UINT32_MAX) return false;
        frames += b->frames;
        for (const auto& a : b->assets) {
            auto entry = asset_map.emplace(a.stable_id, a);
            if (!entry.second && !entry.first->second.model_hash) entry.first->second.model_hash = a.model_hash;
        }
        for (const auto& l : b->layouts) layout_map.emplace(l.layout_id, l);
    }
    if (asset_map.size() > 65536 || layout_map.size() > max_bone_layouts || frames > max_track_frames) return false;
    const auto rel = [&](std::uint64_t t) { return t > origin_us ? t - origin_us : 0; };
    VecWriter w;
    const std::uint16_t flags = track_flag_appearance | track_flag_paint_ext | track_flag_wheels;
    bool ok = w.scalar(track_magic_v4) && w.scalar(scene_track_version) && w.scalar(flags) &&
        w.scalar(blocks.front()->generation) && w.scalar(rel(blocks.back()->last_us)) &&
        w.scalar(default_keyframe_interval_ms) &&
        w.scalar(static_cast<std::uint32_t>(asset_map.size())) &&
        w.scalar(static_cast<std::uint32_t>(layout_map.size())) &&
        w.scalar(static_cast<std::uint32_t>(blocks.size())) && w.scalar(static_cast<std::uint32_t>(frames));
    std::vector<format::AssetEntry> manifest;
    manifest.reserve(asset_map.size());
    for (const auto& kv : asset_map) {
        const auto& a = kv.second;
        ok = ok && w.scalar(a.stable_id) && w.scalar(a.model_hash) && w.scalar(a.kind) &&
             w.scalar(a.outfit_or_flags) && w.scalar(a.entity_flags);
        manifest.push_back(a);
    }
    for (const auto& kv : layout_map) {
        const auto& l = kv.second;
        ok = ok && w.scalar(l.layout_id) && w.scalar(l.bone_count) && w.scalar(l.mapped_count) &&
             w.scalar(l.pelvis_index) && w.scalar(l.spine_index) && w.scalar(l.head_index) &&
             w.scalar(l.hand_l_index) && w.scalar(l.hand_r_index);
    }
    std::uint64_t offset = w.data.size() + blocks.size() * 16;
    for (const auto* b : blocks) {
        if (offset + b->size() > UINT32_MAX) return false;
        ok = ok && w.scalar(rel(b->first_us)) && w.scalar(static_cast<std::uint32_t>(offset)) &&
             w.scalar(static_cast<std::uint32_t>(b->size()));
        offset += b->size();
    }
    if (!ok) return false;
    head = std::move(w.data);
    assets = std::move(manifest);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

void rebase_scene_block(const SceneBlock& block, std::uint64_t origin_us, format::Bytes& out) {
    out.assign(block.begin(), block.begin() + block.size());
    for (const auto at : block.time_offsets) {
        std::uint64_t t{};
        if (std::size_t(at) + 8 > out.size()) return;
        std::memcpy(&t, out.data() + at, 8);
        t = t > origin_us ? t - origin_us : 0;
        std::memcpy(out.data() + at, &t, 8);
    }
}

bool build_scene_track_from_snap(const format::Clip& clip,
                                 format::Track& out_track,
                                 std::vector<format::AssetEntry>& out_assets,
                                 std::uint32_t keyframe_interval_ms) try {
    constexpr auto snap_tag = format::fourcc('S','N','A','P');
    for (const auto& t : clip.tracks) {
        if (t.tag != snap_tag || t.version != 1) continue;
        const auto& bytes = t.payload;
        std::vector<TimedFrame> frames;
        for (std::size_t pos = 0; pos < bytes.size(); ) {
            if (bytes.size() - pos < 12) break;
            std::uint64_t us{};
            std::uint32_t len{};
            std::memcpy(&us, bytes.data() + pos, 8);
            std::memcpy(&len, bytes.data() + pos + 8, 4);
            pos += 12;
            if (len > bytes.size() - pos) break;
            Frame f;
            if (len >= 14 && decode(bytes.data() + pos, len, f) && f.has_v2_scene) {
                frames.push_back({us, std::move(f)});
            }
            pos += len;
        }
        if (frames.empty()) return false;
        return build_scene_track(frames, out_track, out_assets, keyframe_interval_ms);
    }
    return false;
} catch (const std::bad_alloc&) {
    return false;
}

bool SceneTrack::has_scene_track(const format::Clip& clip) noexcept {
    for (const auto& t : clip.tracks) {
        if (t.tag == scene_track_tag &&
            (t.version == scene_track_version_v2 || t.version == scene_track_version_v3 ||
             t.version == scene_track_version) &&
            t.payload.size() >= 40)
            return true;
    }
    return false;
}

bool SceneTrack::inspect_file_has_scene_track(const std::filesystem::path& clip_path) noexcept {
    try {
        std::ifstream f(clip_path, std::ios::binary);
        if (!f) return false;
        std::uint8_t hdr[16]{};
        if (!f.read(reinterpret_cast<char*>(hdr), sizeof(hdr))) return false;
        auto rd32 = [](const std::uint8_t* p) {
            return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
                   (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
        };
        auto rd16 = [](const std::uint8_t* p) {
            return std::uint16_t(std::uint16_t(p[0]) | (std::uint16_t(p[1]) << 8));
        };
        auto rd64 = [&](const std::uint8_t* p) {
            return std::uint64_t(rd32(p)) | (std::uint64_t(rd32(p + 4)) << 32);
        };
        if (rd32(hdr) != format::fourcc('V','C','L','P')) return false;
        const std::uint16_t ver = rd16(hdr + 4);
        if (ver != 1 && ver != 2) return false;
        const std::uint16_t trackCount = rd16(hdr + 14);
        if (trackCount > 128) return false;
        for (std::uint16_t i = 0; i < trackCount; ++i) {
            std::uint8_t th[14]{};
            if (!f.read(reinterpret_cast<char*>(th), sizeof(th))) return false;
            const std::uint32_t tag = rd32(th);
            const std::uint16_t tver = rd16(th + 4);
            const std::uint64_t len = rd64(th + 6);
            if (tag == scene_track_tag &&
                (tver == scene_track_version_v2 || tver == scene_track_version_v3 ||
                 tver == scene_track_version) &&
                len >= 40)
                return true;
            if (!f.seekg(static_cast<std::streamoff>(len), std::ios::cur)) return false;
        }
        return false;
    } catch (...) {
        return false;
    }
}

namespace {
// 5 cm, or 3 degrees about any axis.
bool prop_moved(const Transform& a, const Transform& b) {
    float d2 = 0.0f;
    for (unsigned k = 0; k < 3; ++k) {
        const float d = a.position[k] - b.position[k];
        d2 += d * d;
    }
    if (d2 > 0.05f * 0.05f) return true;
    for (unsigned r = 0; r < 3; ++r) {
        float dot = 0.0f, la = 0.0f, lb = 0.0f;
        for (unsigned k = 0; k < 3; ++k) {
            dot += a.axes[r][k] * b.axes[r][k];
            la += a.axes[r][k] * a.axes[r][k];
            lb += b.axes[r][k] * b.axes[r][k];
        }
        if (dot < 0.99863f * std::sqrt(la * lb)) return true;
    }
    return false;
}
} // namespace

std::vector<SceneTrack::ActorSummary> SceneTrack::list_actors() const {
    std::vector<ActorSummary> result;
    if (empty()) return result;
    if (cache_) {
        std::lock_guard lock(cache_->mutex);
        if (cache_->actors) return *cache_->actors;
    }

    std::unordered_map<std::uint64_t, ActorSummary> by_id;
    by_id.reserve(assets_.size());
    for (const auto& a : assets_) {
        ActorSummary s{};
        s.stable_id = a.stable_id;
        s.model_hash = a.model_hash;
        s.kind = a.kind;
        s.entity_flags = a.entity_flags;
        s.first_us = UINT64_MAX;
        s.last_us = 0;
        by_id.emplace(a.stable_id, s);
    }

    auto record = [&](std::uint64_t stable_id, std::uint64_t model_hash,
                      std::uint32_t kind, std::uint32_t flags, std::uint64_t t_us) {
        if (!stable_id) return;
        auto it = by_id.find(stable_id);
        if (it == by_id.end()) {
            ActorSummary s{};
            s.stable_id = stable_id;
            s.model_hash = model_hash;
            s.kind = kind;
            s.entity_flags = flags;
            s.first_us = t_us;
            s.last_us = t_us;
            s.sample_count = 1;
            by_id.emplace(stable_id, s);
            return;
        }
        auto& s = it->second;
        if (!s.model_hash && model_hash) s.model_hash = model_hash;
        s.entity_flags |= flags;
        if (t_us < s.first_us) s.first_us = t_us;
        if (t_us > s.last_us) s.last_us = t_us;
        ++s.sample_count;
    };

    auto motion = std::make_shared<PropMotionMap>();
    std::unordered_map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> at_camera; // seen, near
    std::unordered_map<std::uint64_t, Transform> first_seen;
    std::vector<TimedFrame> frames;
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        frames.clear();
        if (!decode_block(b, frames)) continue;
        for (const auto& tf : frames) {
            const std::uint64_t t = tf.time_us;
            if (tf.frame.props) {
                for (const auto& p : *tf.frame.props) {
                    if (!p.stable_id) continue;
                    const auto& start = first_seen.try_emplace(p.stable_id, p.transform).first->second;
                    auto& m = (*motion)[p.stable_id];
                    m.last = p.transform;
                    m.moved = m.moved || prop_moved(start, p.transform);
                    auto& c = at_camera[p.stable_id];
                    ++c.first;
                    c.second += at_recorded_camera(tf.frame, p) ? 1u : 0u;
                }
            }
            if (tf.frame.characters) {
                for (const auto& c : *tf.frame.characters)
                    record(c.stable_id, c.model_hash, 1, c.entity_flags, t);
            }
            if (tf.frame.vehicles) {
                for (const auto& v : *tf.frame.vehicles)
                    record(v.stable_id, v.model_hash, 2, v.entity_flags, t);
            }
            if (tf.frame.props) {
                for (const auto& p : *tf.frame.props)
                    record(p.stable_id, p.model_hash, 3, p.entity_flags, t);
            }
        }
    }

    for (auto& kv : *motion) {
        const auto& c = at_camera[kv.first];
        kv.second.camera_rig = c.second * 2 > c.first;
    }
    result.reserve(by_id.size());
    for (auto& kv : by_id) {
        if (kv.second.first_us == UINT64_MAX) kv.second.first_us = 0;
        result.push_back(kv.second);
    }

    auto rank = [](const ActorSummary& a) -> int {
        if (a.kind == 1 && (a.entity_flags & 1u)) return 0; // local player first
        if (a.kind == 1) return 1;                          // peds
        if (a.kind == 2) return 2;                          // vehicles
        return 3;                                           // props
    };
    std::sort(result.begin(), result.end(), [&](const ActorSummary& a, const ActorSummary& b) {
        const int ra = rank(a), rb = rank(b);
        if (ra != rb) return ra < rb;
        if (a.first_us != b.first_us) return a.first_us < b.first_us;
        return a.stable_id < b.stable_id;
    });
    if (cache_) {
        auto kept = std::make_shared<const std::vector<ActorSummary>>(result);
        std::lock_guard lock(cache_->mutex);
        cache_->prop_motion = std::move(motion);
        cache_->actors = std::move(kept);
    }
    return result;
}

std::shared_ptr<const SceneTrack::PropMotionMap> SceneTrack::prop_motion() const {
    if (empty() || !cache_) return nullptr;
    {
        std::lock_guard lock(cache_->mutex);
        if (cache_->prop_motion) return cache_->prop_motion;
    }
    (void)list_actors();
    std::lock_guard lock(cache_->mutex);
    return cache_->prop_motion;
}

void SceneTrack::share_prop_motion(const SceneTrack& same) const {
    if (!cache_ || same.empty() || same.payload_.size() != payload_.size()) return;
    auto motion = same.prop_motion(); // fills in both when they are missing
    std::shared_ptr<const std::vector<ActorSummary>> actors;
    if (same.cache_) {
        std::lock_guard lock(same.cache_->mutex);
        actors = same.cache_->actors;
    }
    std::lock_guard lock(cache_->mutex);
    cache_->prop_motion = std::move(motion);
    if (actors) cache_->actors = std::move(actors);
}

bool SceneTrack::parse(const format::Clip& clip, SceneTrack& out) {
    for (const auto& t : clip.tracks) {
        if (t.tag == scene_track_tag &&
            (t.version == scene_track_version_v2 || t.version == scene_track_version_v3 ||
             t.version == scene_track_version))
            return parse_payload(t.payload, out);
    }
    return false;
}

bool SceneTrack::parse_payload(const format::Bytes& payload, SceneTrack& out) try {
    Reader r{payload.data(), payload.size()};
    std::uint32_t tag{}, kf_ms{}, asset_count{}, layout_count{}, block_count{}, total_frames{};
    std::uint16_t version{}, flags{};
    std::uint64_t generation{}, duration_us{};
    if (!r.scalar(tag) || !r.scalar(version) || !r.scalar(flags) ||
        !r.scalar(generation) || !generation ||
        !r.scalar(duration_us) ||
        !r.scalar(kf_ms) || !kf_ms ||
        !r.scalar(asset_count) || asset_count > 65536)
        return false;

    const bool is_v2 = (tag == track_magic_v2 && version == scene_track_version_v2);
    const bool is_v3 = (tag == track_magic_v3 && version == scene_track_version_v3);
    const bool is_v4 = (tag == track_magic_v4 && version == scene_track_version);
    const bool is_compressed = is_v3 || is_v4;
    if (!is_v2 && !is_compressed) return false;

    if (is_compressed) {
        if (!r.scalar(layout_count) || layout_count > max_bone_layouts) return false;
    }
    if (!r.scalar(block_count) || !block_count || block_count > max_track_blocks ||
        !r.scalar(total_frames) || !total_frames || total_frames > max_track_frames)
        return false;

    if (std::size_t(asset_count) > r.left / 28) return false;
    std::vector<format::AssetEntry> assets(asset_count);
    for (auto& a : assets) {
        if (!r.scalar(a.stable_id) || !a.stable_id ||
            !r.scalar(a.model_hash) || !r.scalar(a.kind) || a.kind < 1 || a.kind > 3 ||
            !r.scalar(a.outfit_or_flags) || !r.scalar(a.entity_flags))
            return false;
    }

    std::vector<BoneLayout> layouts;
    if (is_compressed && layout_count) {
        if (std::size_t(layout_count) > r.left / 22) return false;
        layouts.resize(layout_count);
        for (auto& l : layouts) {
            if (!r.scalar(l.layout_id) || !r.scalar(l.bone_count) || !r.scalar(l.mapped_count) ||
                !r.scalar(l.pelvis_index) || !r.scalar(l.spine_index) || !r.scalar(l.head_index) ||
                !r.scalar(l.hand_l_index) || !r.scalar(l.hand_r_index))
                return false;
        }
    }

    if (std::size_t(block_count) > r.left / 16) return false;
    std::vector<BlockEntry> blocks(block_count);
    for (std::size_t i = 0; i < block_count; ++i) {
        auto& b = blocks[i];
        if (!r.scalar(b.start_time_us) || !r.scalar(b.byte_offset) || !r.scalar(b.byte_size))
            return false;
        if (i > 0 && b.start_time_us < blocks[i - 1].start_time_us) return false;
        if (!b.byte_size || b.byte_offset > payload.size() || b.byte_size > payload.size() - b.byte_offset)
            return false;
        // Blocks are written one after another. Overlaps would let a small file
        // describe any amount of work.
        if (i > 0 && b.byte_offset < std::uint64_t(blocks[i - 1].byte_offset) + blocks[i - 1].byte_size)
            return false;
    }

    SceneTrack parsed;
    parsed.version_ = version;
    parsed.track_flags_ = flags;
    parsed.generation_ = generation;
    parsed.duration_us_ = duration_us;
    parsed.keyframe_interval_ms_ = kf_ms;
    parsed.total_frames_ = total_frames;
    parsed.assets_ = std::move(assets);
    parsed.bone_layouts_ = std::move(layouts);
    parsed.blocks_ = std::move(blocks);
    parsed.payload_ = payload;
    parsed.cache_ = std::make_shared<BlockCache>();
    out = std::move(parsed);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

std::optional<BoneLayout> SceneTrack::find_bone_layout(std::uint64_t layout_id) const noexcept {
    if (!layout_id) return std::nullopt;
    for (const auto& l : bone_layouts_) {
        if (l.layout_id == layout_id) return l;
    }
    return std::nullopt;
}

bool SceneTrack::decode_block(std::size_t block_index, std::vector<TimedFrame>& out) const try {
    if (block_index >= blocks_.size()) return false;
    const auto& blk = blocks_[block_index];
    Reader r{payload_.data() + blk.byte_offset, blk.byte_size};
    std::uint32_t count{};
    if (!r.scalar(count) || !count || count > max_track_frames ||
        count > r.left / min_track_frame_bytes) return false;
    std::size_t decoded_bytes = 0;

    std::unordered_map<std::uint64_t, std::uint32_t> handles;
    handles.reserve(assets_.size());
    for (std::size_t i = 0; i < assets_.size(); ++i)
        handles.emplace(assets_[i].stable_id, static_cast<std::uint32_t>(i + 1));

    const bool is_compressed = (version_ == scene_track_version_v3 || version_ == scene_track_version);
    const bool is_v4 = (version_ == scene_track_version);
    const bool with_appearance = is_compressed && ((track_flags_ & track_flag_appearance) != 0);
    const bool with_paint_ext = is_v4 && ((track_flags_ & track_flag_paint_ext) != 0);
    const bool with_wheels = is_v4 && ((track_flags_ & track_flag_wheels) != 0);
    std::vector<TimedFrame> decoded;
    decoded.reserve(count);
    std::map<std::uint64_t, FlatEntity> active;
    for (std::uint32_t k = 0; k < count; ++k) {
        std::uint8_t is_key{};
        TimedFrame tf{};
        tf.frame.has_v2_scene = true;
        if (!r.scalar(is_key) || is_key > 1 || (k == 0 && !is_key) ||
            !r.scalar(tf.time_us) ||
            !r.scalar(tf.frame.generation) || !tf.frame.generation ||
            !r.scalar(tf.frame.tick_id) || !r.scalar(tf.frame.scene_flags) ||
            !read_v2_world_and_cam(r, tf.frame))
            return false;
        // Everything that looks a time up here relies on the order.
        if (k > 0 && tf.time_us < decoded.back().time_us) return false;

        if (is_key) {
            std::uint32_t n{};
            const std::size_t min_ent_bytes = is_compressed ? 98 : 90;
            if (!r.scalar(n) || n > max_v2_entities || std::size_t(n) > r.left / min_ent_bytes) return false;
            active.clear();
            for (std::uint32_t i = 0; i < n; ++i) {
                FlatEntity e;
                const bool ok = is_compressed
                    ? read_full_entity_v3(r, e, with_appearance, with_paint_ext, with_wheels)
                    : read_full_entity_v2(r, e);
                if (!ok) return false;
                active.emplace(e.stable_id, std::move(e));
            }
        } else {
            std::uint32_t n_created{}, n_deleted{}, n_updated{};
            if (!r.scalar(n_created) || !r.scalar(n_deleted) || !r.scalar(n_updated) ||
                n_created > max_v2_entities || n_deleted > max_v2_entities || n_updated > max_v2_entities)
                return false;
            std::vector<FlatEntity> newly_created;
            newly_created.reserve(n_created);
            for (std::uint32_t i = 0; i < n_created; ++i) {
                FlatEntity e;
                const bool ok = is_compressed
                    ? read_full_entity_v3(r, e, with_appearance, with_paint_ext, with_wheels)
                    : read_full_entity_v2(r, e);
                if (!ok) return false;
                newly_created.push_back(std::move(e));
            }
            for (std::uint32_t i = 0; i < n_deleted; ++i) {
                std::uint64_t id{};
                if (!r.scalar(id)) return false;
                active.erase(id);
            }
            for (auto& e : newly_created) active[e.stable_id] = std::move(e);
            for (std::uint32_t i = 0; i < n_updated; ++i) {
                std::uint64_t id{};
                if (!r.scalar(id)) return false;
                auto it = active.find(id);
                if (it == active.end()) return false;
                const bool ok = is_compressed
                    ? read_delta_update_v3(r, it->second, with_appearance, with_paint_ext, with_wheels)
                    : read_delta_update_v2(r, it->second);
                if (!ok) return false;
            }
        }

        for (const auto& kv : active)
            decoded_bytes += sizeof(Vehicle) + kv.second.qts_bones.size() * sizeof(BoneQts);
        if (decoded_bytes > max_block_decoded_bytes) return false;
        std::vector<FlatEntity> flat;
        flat.reserve(active.size());
        for (const auto& kv : active) flat.push_back(kv.second);
        unflatten_entities(flat, &handles, tf.frame);
        decoded.push_back(std::move(tf));
    }
    if (r.left) return false;
    out = std::move(decoded);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

bool SceneTrack::get_block_cached(std::size_t block_index,
                                  std::shared_ptr<const std::vector<TimedFrame>>& out) const {
    if (cache_) {
        std::lock_guard lock(cache_->mutex);
        for (auto& slot : cache_->slots) {
            if (slot.block_index == block_index && slot.frames) {
                slot.used = ++cache_->clock;
                out = slot.frames;
                return true;
            }
        }
    }
    auto decoded = std::make_shared<std::vector<TimedFrame>>();
    if (!decode_block(block_index, *decoded) || decoded->empty()) return false;
    mend_joint_gaps(*decoded, &Frame::characters);
    mend_joint_gaps(*decoded, &Frame::vehicles);
    if (cache_) {
        std::lock_guard lock(cache_->mutex);
        // Another thread may have been quicker with the same block.
        for (auto& there : cache_->slots) {
            if (there.block_index == block_index && there.frames) {
                there.used = ++cache_->clock;
                out = there.frames;
                return true;
            }
        }
        auto& slot = *std::min_element(cache_->slots.begin(), cache_->slots.end(),
            [](const auto& a, const auto& b) { return a.used < b.used; });
        slot.block_index = block_index;
        slot.frames = decoded;
        slot.used = ++cache_->clock;
    }
    out = std::move(decoded);
    return true;
}

bool SceneTrack::sample_at(std::uint64_t time_us, Frame& out, bool* discontinuity) const {
    if (empty()) return false;
    if (discontinuity) *discontinuity = false;

    // Binary search for the latest block whose start_time_us <= time_us.
    auto it = std::upper_bound(blocks_.begin(), blocks_.end(), time_us,
        [](std::uint64_t t, const BlockEntry& b) { return t < b.start_time_us; });
    const std::size_t blk_idx = (it == blocks_.begin()) ? 0 : static_cast<std::size_t>(it - blocks_.begin() - 1);

    std::shared_ptr<const std::vector<TimedFrame>> frames_ptr;
    if (!get_block_cached(blk_idx, frames_ptr) || !frames_ptr || frames_ptr->empty()) return false;
    const auto& frames = *frames_ptr;

    if (time_us <= frames.front().time_us) {
        out = frames.front().frame;
        return true;
    }

    auto upper = std::upper_bound(frames.begin(), frames.end(), time_us,
        [](std::uint64_t t, const TimedFrame& f) { return t < f.time_us; });

    if (upper == frames.end()) {
        // Possibly between the last frame of blk_idx and first frame of blk_idx + 1.
        if (blk_idx + 1 < blocks_.size()) {
            std::shared_ptr<const std::vector<TimedFrame>> next_blk_ptr;
            if (get_block_cached(blk_idx + 1, next_blk_ptr) && next_blk_ptr && !next_blk_ptr->empty()) {
                const auto& prev = frames.back();
                const auto& next = next_blk_ptr->front();
                if (time_us < next.time_us && next.time_us > prev.time_us) {
                    const std::uint64_t dt = next.time_us - prev.time_us;
                    const float alpha = static_cast<float>(double(time_us - prev.time_us) / double(dt));
                    return interpolate_frames(prev.frame, next.frame, alpha, dt, out, discontinuity);
                }
            }
        }
        out = frames.back().frame;
        return true;
    }

    const auto& prev = *(upper - 1);
    const auto& next = *upper;
    if (time_us <= prev.time_us || next.time_us <= prev.time_us) {
        out = prev.frame;
        return true;
    }
    const std::uint64_t dt = next.time_us - prev.time_us;
    const float alpha = static_cast<float>(double(time_us - prev.time_us) / double(dt));
    return interpolate_frames(prev.frame, next.frame, alpha, dt, out, discontinuity);
}

void SceneTrack::prefetch(std::uint64_t time_us) const {
    if (empty() || !cache_) return;
    const auto it = std::upper_bound(blocks_.begin(), blocks_.end(), time_us,
        [](std::uint64_t t, const BlockEntry& b) { return t < b.start_time_us; });
    std::shared_ptr<const std::vector<TimedFrame>> ignored;
    (void)get_block_cached(it == blocks_.begin() ? 0 : static_cast<std::size_t>(it - blocks_.begin() - 1), ignored);
}

void SceneTrack::forget_decoded() const {
    if (!cache_) return;
    decltype(cache_->slots) gone; // freed outside the lock
    std::lock_guard lock(cache_->mutex);
    gone.swap(cache_->slots);
}

bool SceneTrack::ready(std::uint64_t time_us, std::uint64_t reach_us) const {
    if (empty() || !cache_) return true;
    // Between the last sample of a block and the next one both are needed.
    constexpr std::uint64_t seam_us = max_interp_gap_us;
    const auto block = [&](std::uint64_t t) {
        const auto it = std::upper_bound(blocks_.begin(), blocks_.end(), t,
            [](std::uint64_t v, const BlockEntry& b) { return v < b.start_time_us; });
        return it == blocks_.begin() ? std::size_t(0) : static_cast<std::size_t>(it - blocks_.begin() - 1);
    };
    const auto first = block(time_us > reach_us ? time_us - reach_us : 0), last = block(time_us + reach_us + seam_us);
    std::lock_guard lock(cache_->mutex);
    for (auto b = first; b <= last; ++b)
        if (std::none_of(cache_->slots.begin(), cache_->slots.end(),
                         [&](const auto& s) { return s.block_index == b && s.frames; })) return false;
    return true;
}

bool SceneTrack::frames_around(std::uint64_t time_us, Around& out) const {
    if (empty()) return false;
    const auto it = std::upper_bound(blocks_.begin(), blocks_.end(), time_us,
        [](std::uint64_t t, const BlockEntry& b) { return t < b.start_time_us; });
    const std::size_t index = it == blocks_.begin() ? 0 : static_cast<std::size_t>(it - blocks_.begin() - 1);
    if (!get_block_cached(index, out.keep[0]) || out.keep[0]->empty()) return false;
    const auto& frames = *out.keep[0];
    const auto upper = std::upper_bound(frames.begin(), frames.end(), time_us,
        [](std::uint64_t t, const TimedFrame& f) { return t < f.time_us; });
    const TimedFrame* before = upper == frames.begin() ? &frames.front() : &*(upper - 1);
    const TimedFrame* after = upper == frames.end() ? before : &*upper;
    if (upper == frames.end() && index + 1 < blocks_.size() &&
        get_block_cached(index + 1, out.keep[1]) && !out.keep[1]->empty() &&
        out.keep[1]->front().time_us > before->time_us)
        after = &out.keep[1]->front();
    out.before = &before->frame;
    out.after = &after->frame;
    out.mix = after->time_us > before->time_us && time_us > before->time_us
        ? std::min(1.f, static_cast<float>(double(time_us - before->time_us) / double(after->time_us - before->time_us)))
        : 0.f;
    return true;
}

double SceneTrack::step_seconds(double current_seconds, bool forward) const {
    if (empty()) return current_seconds + (forward ? 1.0 : -1.0) / 30.0;
    const auto us = static_cast<std::uint64_t>(std::max<long long>(0, std::llround(current_seconds * 1e6)));
    auto it = std::upper_bound(blocks_.begin(), blocks_.end(), us,
        [](std::uint64_t t, const BlockEntry& b) { return t < b.start_time_us; });
    std::size_t blk_idx = (it == blocks_.begin()) ? 0 : static_cast<std::size_t>(it - blocks_.begin() - 1);
    std::shared_ptr<const std::vector<TimedFrame>> frames_ptr;
    if (!get_block_cached(blk_idx, frames_ptr) || !frames_ptr || frames_ptr->empty()) return current_seconds;
    const auto& frames = *frames_ptr;
    if (forward) {
        auto next = std::upper_bound(frames.begin(), frames.end(), us,
            [](std::uint64_t t, const TimedFrame& f) { return t < f.time_us; });
        if (next != frames.end()) return next->time_us * 1e-6;
        if (blk_idx + 1 < blocks_.size()) return blocks_[blk_idx + 1].start_time_us * 1e-6;
        return frames.back().time_us * 1e-6;
    }
    auto prev = std::lower_bound(frames.begin(), frames.end(), us,
        [](const TimedFrame& f, std::uint64_t t) { return f.time_us < t; });
    if (prev != frames.begin()) return std::prev(prev)->time_us * 1e-6;
    if (blk_idx > 0) {
        std::shared_ptr<const std::vector<TimedFrame>> prior_ptr;
        if (get_block_cached(blk_idx - 1, prior_ptr) && prior_ptr && !prior_ptr->empty())
            return prior_ptr->back().time_us * 1e-6;
    }
    return 0.0;
}
} // namespace replay::tracks
