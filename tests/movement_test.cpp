// SPDX-License-Identifier: GPL-3.0-only
// How recorded people move between their samples, on samples of a real walk.
#include "replay/entity_tracks.hpp"
#include "xiaohu_mod_api_v4.h"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace replay;
using namespace replay::tracks;
namespace {
using Vec = std::array<float, 3>;

// The player on a street at 1.75 m/s: place, the way ahead, and four joints as seen from it (hip, knee and
// two feet). The first foot stands on the ground from the first to the last of these samples.
struct Real { std::uint64_t us; float ahead_x, ahead_y; Vec place; Vec joint[4]; };
const Real walk[] = {
    {4112282, -0.9806f, 0.1958f, {-2398.3516f, -5666.2271f, 3.7224f}, {{-0.0121f, -0.0165f, -0.0185f}, {-0.1228f, 0.2546f, -0.4878f}, {-0.1205f, 0.4289f, -1.0412f}, {0.0303f, -0.5412f, -0.9883f}}},
    {4146628, -0.9806f, 0.1960f, {-2398.4089f, -5666.2158f, 3.7206f}, {{-0.0116f, -0.0160f, -0.0110f}, {-0.1258f, 0.2446f, -0.4838f}, {-0.1170f, 0.3704f, -1.0477f}, {0.0268f, -0.5747f, -0.9503f}}},
    {4212558, -0.9806f, 0.1963f, {-2398.5227f, -5666.1929f, 3.7169f}, {{-0.0141f, -0.0135f, 0.0120f}, {-0.1268f, 0.1976f, -0.4828f}, {-0.1100f, 0.2605f, -1.0496f}, {0.0332f, -0.5397f, -0.8832f}}},
    {4278338, -0.9805f, 0.1966f, {-2398.6375f, -5666.1699f, 3.7132f}, {{-0.0171f, -0.0140f, 0.0360f}, {-0.1220f, 0.1291f, -0.4836f}, {-0.1049f, 0.1599f, -1.0483f}, {0.0470f, -0.4072f, -0.8808f}}},
    {4313611, -0.9805f, 0.1967f, {-2398.6963f, -5666.1582f, 3.7113f}, {{-0.0181f, -0.0155f, 0.0465f}, {-0.1185f, 0.0921f, -0.4831f}, {-0.1029f, 0.1109f, -1.0468f}, {0.0539f, -0.3185f, -0.9022f}}},
    {4379453, -0.9804f, 0.1970f, {-2398.8086f, -5666.1357f, 3.7077f}, {{-0.0181f, -0.0180f, 0.0610f}, {-0.1110f, 0.0196f, -0.4808f}, {-0.0994f, 0.0117f, -1.0418f}, {0.0698f, -0.1079f, -0.9627f}}},
    {4444808, -0.9804f, 0.1972f, {-2398.9236f, -5666.1123f, 3.7040f}, {{-0.0161f, -0.0210f, 0.0590f}, {-0.1059f, -0.0441f, -0.4843f}, {-0.0987f, -0.0879f, -1.0387f}, {0.0869f, 0.1312f, -1.0080f}}},
    {4511751, -0.9803f, 0.1975f, {-2399.0374f, -5666.0894f, 3.7004f}, {{-0.0116f, -0.0225f, 0.0415f}, {-0.1039f, -0.1006f, -0.4943f}, {-0.0942f, -0.1932f, -1.0360f}, {0.1022f, 0.3688f, -0.9976f}}},
    {4578194, -0.9802f, 0.1978f, {-2399.1511f, -5666.0664f, 3.6968f}, {{-0.0056f, -0.0240f, 0.0205f}, {-0.1049f, -0.1481f, -0.5033f}, {-0.0904f, -0.2954f, -1.0295f}, {0.1039f, 0.5023f, -0.9502f}}},
    {4644181, -0.9802f, 0.1980f, {-2399.2649f, -5666.0435f, 3.6932f}, {{0.0004f, -0.0220f, 0.0065f}, {-0.1054f, -0.1871f, -0.5063f}, {-0.0864f, -0.4077f, -1.0151f}, {0.0839f, 0.4723f, -0.9877f}}},
};

constexpr std::uint32_t accum = XIAOHU_SNAPSHOT_HAS_BONES_ACCUM | XIAOHU_SNAPSHOT_HAS_BONE_LAYOUTS;
constexpr std::size_t foot = 2, last = std::size(walk) - 1;

std::vector<TimedFrame> samples() {
    std::vector<TimedFrame> out;
    for (const auto& r : walk) {
        TimedFrame f;
        f.time_us = r.us - walk[0].us;
        f.frame.generation = 1;
        f.frame.tick_id = out.size() + 1;
        f.frame.has_v2_scene = true;
        f.frame.scene_flags = accum;
        Character c;
        c.stable_id = 5;
        c.model_hash = 6;
        c.entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
        c.bone_layout_id = 77;
        c.transform.axes = {{{r.ahead_y, -r.ahead_x, 0}, {r.ahead_x, r.ahead_y, 0}, {0, 0, 1}}};
        c.transform.position = r.place;
        for (const auto& j : r.joint) { BoneQts q; q.trans = j; c.qts_bones.push_back(q); }
        f.frame.characters.emplace().push_back(c);
        out.push_back(std::move(f));
    }
    return out;
}
SceneTrack track_of(const std::vector<TimedFrame>& frames) {
    format::Track raw;
    std::vector<format::AssetEntry> assets;
    SceneTrack track;
    assert(build_scene_track(frames, raw, assets) && SceneTrack::parse_payload(raw.payload, track));
    return track;
}
Character at(const SceneTrack& track, std::uint64_t us, std::uint32_t* flags = nullptr) {
    Frame f;
    assert(track.sample_at(us, f) && f.characters && f.characters->size() == 1);
    if (flags) *flags = f.scene_flags;
    return f.characters->front();
}
float apart(const Vec& a, const Vec& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
Vec in_world(const Character& c, std::size_t joint) {
    Vec out = c.transform.position;
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 3; ++k) out[k] += c.qts_bones[joint].trans[r] * c.transform.axes[r][k];
    return out;
}

// Sixty pictures a second of samples 34 to 67 ms apart: the body goes on evenly, and the foot
// that stands on the ground stays there.
void a_standing_foot_stands() {
    const auto track = track_of(samples());
    constexpr std::uint64_t picture = 16667;
    auto before = at(track, 0);
    float worst_foot = 0;
    for (std::uint64_t t = picture; t <= track.duration_us(); t += picture) {
        const auto now = at(track, t);
        const float body = apart(now.transform.position, before.transform.position) / .016667f;
        assert(body > 1.6f && body < 1.9f);
        worst_foot = std::max(worst_foot, apart(in_world(now, foot), in_world(before, foot)) / .016667f);
        before = now;
    }
    std::printf("standing foot, fastest: %.3f m/s\n", worst_foot);
    assert(worst_foot < .35f);
}

// A take begins with a sample without any joints. The person is no doll in it.
void the_first_sample_has_joints() {
    auto frames = samples();
    auto& first = frames[0].frame;
    first.characters->front().qts_bones.clear();
    first.characters->front().bone_layout_id = 0;
    first.scene_flags = 0;
    const auto track = track_of(frames);
    std::uint32_t flags{};
    const auto c = at(track, 0, &flags);
    assert(c.qts_bones.size() == 4 && c.bone_layout_id == 77);
    assert(flags & XIAOHU_SNAPSHOT_HAS_BONES_ACCUM);
    assert(apart(c.qts_bones[foot].trans, walk[1].joint[foot]) < 1e-3f);
    // The recording itself is left as it is.
    std::vector<TimedFrame> raw;
    assert(track.decode_block(0, raw) && raw[0].frame.characters->front().qts_bones.empty());
}

// One sample without joints in the middle of a walk: the next two are up to 132 ms apart, and a
// swinging foot goes half a metre in that time. Blended it is much nearer to where it was than
// if the pose before stood still.
void a_lost_sample_is_blended() {
    float blended = 0, held = 0;
    for (std::size_t lost = 1; lost < last; ++lost) {
        auto frames = samples();
        frames[lost].frame.characters->front().qts_bones.clear();
        frames[lost].frame.characters->front().bone_layout_id = 0;
        const auto c = at(track_of(frames), frames[lost].time_us);
        assert(c.qts_bones.size() == 4 && c.bone_layout_id == 77);
        for (std::size_t j = 0; j < 4; ++j) {
            blended = std::max(blended, apart(c.qts_bones[j].trans, walk[lost].joint[j]));
            held = std::max(held, apart(walk[lost - 1].joint[j], walk[lost].joint[j]));
        }
    }
    std::printf("joints of a lost sample: %.3f m off, held %.3f m\n", blended, held);
    assert(blended < .10f && blended * 2 < held);
}

// Somebody who lost the joints for longer keeps none, and neither does another body.
void nothing_is_made_up() {
    auto frames = samples();
    for (std::size_t i = 0; i < last; ++i) frames[i].frame.characters->front().qts_bones.clear();
    auto track = track_of(frames);
    assert(at(track, 0).qts_bones.empty());                             // 0.5 s before the next joints
    assert(at(track, frames[last - 1].time_us).qts_bones.size() == 4);  // one sample before them
    frames = samples();
    auto& c = frames[0].frame.characters->front();
    c.qts_bones.clear();
    c.parent_id = 9; // still in a car
    c.seat_or_slot = -1;
    assert(at(track_of(frames), 0).qts_bones.empty());
}

// The title changes the detail of a body: other joints, no blend. The nearer sample counts, so
// that the joints are never a whole sample behind the body.
void other_detail_takes_the_nearer_sample() {
    auto frames = samples();
    const std::size_t from = last - 1;
    for (std::size_t i = from; i <= last; ++i) {
        auto& c = frames[i].frame.characters->front();
        c.bone_layout_id = 78;
        c.qts_bones.push_back({});
    }
    const auto track = track_of(frames);
    const auto a = frames[from - 1].time_us, b = frames[from].time_us;
    const auto early = at(track, a + (b - a) / 4), late = at(track, a + (b - a) * 3 / 4);
    assert(early.qts_bones.size() == 4 && early.bone_layout_id == 77);
    assert(late.qts_bones.size() == 5 && late.bone_layout_id == 78);
}

// The title draws a body for one picture in another detail (seen in the first recordings:
// 803, 817, 803 joints, or 198, 70, 198). That sample keeps its place, its joints come from
// the two beside it. A change that stays is a change.
void one_picture_in_another_detail_is_no_twitch() {
    auto frames = samples();
    const auto strange = [&](std::size_t i) {
        auto& c = frames[i].frame.characters->front();
        c.bone_layout_id = 78;
        c.qts_bones.assign(2, {});
    };
    strange(1); // 34 and 66 ms from its neighbours
    const auto track = track_of(frames);
    for (std::uint64_t t = 0; t < frames[2].time_us; t += 5000) assert(at(track, t).qts_bones.size() == 4);
    const auto c = at(track, frames[1].time_us);
    assert(c.bone_layout_id == 77 && apart(c.qts_bones[foot].trans, walk[1].joint[foot]) < .03f);
    assert(apart(c.transform.position, walk[1].place) < 1e-3f);
    strange(2);
    strange(3);
    assert(at(track_of(frames), frames[2].time_us).qts_bones.size() == 2);
}
}
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    a_standing_foot_stands();
    the_first_sample_has_joints();
    a_lost_sample_is_blended();
    nothing_is_made_up();
    other_detail_takes_the_nearer_sample();
    one_picture_in_another_detail_is_no_twitch();
    std::puts("movement_test ok");
}
