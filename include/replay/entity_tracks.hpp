// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include "replay/vehicle_reader.hpp"
#include "replay/world_reader.hpp"
#include "replay_editor/camera.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace replay::tracks {
using Transform = vehicles::Pose;

inline constexpr std::uint32_t scene_track_tag = format::fourcc('E','T','R','K');
inline constexpr std::uint16_t scene_track_version_v2 = 2;
inline constexpr std::uint16_t scene_track_version_v3 = 3;
inline constexpr std::uint16_t scene_track_version = 4;
inline constexpr std::uint32_t default_keyframe_interval_ms = 2000;

// Persistent semantic bone IDs for TargetBinding::bone (CMRK v1).
inline constexpr std::uint64_t bone_id_pelvis     = 1;
inline constexpr std::uint64_t bone_id_spine      = 2;
inline constexpr std::uint64_t bone_id_head       = 3;
inline constexpr std::uint64_t bone_id_hand_l     = 4;
inline constexpr std::uint64_t bone_id_hand_r     = 5;
inline constexpr std::uint64_t bone_id_index_base = 0x10000ULL;
inline constexpr std::uint16_t bone_index_invalid = 0xFFFFu;

struct BoneLayout {
    std::uint64_t layout_id{};
    std::uint16_t bone_count{};   // total QTS entries in entity slice (M or 2*M+1)
    std::uint16_t mapped_count{}; // active Bank 2 bone count M
    std::uint16_t pelvis_index{bone_index_invalid};
    std::uint16_t spine_index{bone_index_invalid};
    std::uint16_t head_index{bone_index_invalid};
    std::uint16_t hand_l_index{bone_index_invalid};
    std::uint16_t hand_r_index{bone_index_invalid};
};

struct Bone { std::uint16_t index{}; std::array<std::array<float,3>,4> rows{}; };
struct BoneQts {
    std::array<float, 4> quat{0, 0, 0, 1}; // XYZW unit quaternion
    std::array<float, 3> trans{0, 0, 0};   // XYZ translation
    std::array<float, 3> scale{1, 1, 1};   // XYZ signed scale
};
struct EntityAppearance {
    std::uint32_t appear_flags{};          // XiaohuAppearanceFlags bitmask
    std::uint8_t  primary_color{};
    std::uint8_t  secondary_color{};
    std::uint8_t  lights_byte{};
    std::uint8_t  door_present_mask{};
    std::uint32_t custom_color_rgba{};
    float         dirt_level{};
    std::array<float, 6> door_open_ratios{};
    std::uint32_t tyre_burst_flags{};
    std::uint32_t ped_outfit_id{};

    bool operator==(const EntityAppearance& o) const noexcept {
        return appear_flags == o.appear_flags &&
               primary_color == o.primary_color &&
               secondary_color == o.secondary_color &&
               lights_byte == o.lights_byte &&
               door_present_mask == o.door_present_mask &&
               custom_color_rgba == o.custom_color_rgba &&
               dirt_level == o.dirt_level &&
               door_open_ratios == o.door_open_ratios &&
               tyre_burst_flags == o.tyre_burst_flags &&
               ped_outfit_id == o.ped_outfit_id;
    }
    bool operator!=(const EntityAppearance& o) const noexcept { return !(*this == o); }
};
struct VehiclePaintExt {
    static constexpr std::size_t max_mods = 24;
    std::uint32_t paint_flags{};       // XiaohuVehiclePaintExtFlags bitmask
    std::uint8_t  color_combo_idx{};
    std::uint8_t  paint_byte0{};
    std::uint8_t  paint_byte2{};
    std::int8_t   livery_index{-1};
    std::uint16_t entity_seed{};
    std::uint8_t  mod_count{};
    std::uint8_t  color_combo_count{};
    std::uint32_t variation_seed{};
    std::uint32_t palette_row_idx{};
    std::uint32_t kit_hash{};
    std::uint32_t preset_hash{};
    float         tint_scalar{};
    std::array<float, 3> tint_vec_a{};
    std::array<float, 3> tint_vec_b{};
    float         livery_blend{};
    std::array<std::uint32_t, max_mods> mod_hashes{};

    bool operator==(const VehiclePaintExt& o) const noexcept {
        if (paint_flags != o.paint_flags ||
            color_combo_idx != o.color_combo_idx ||
            paint_byte0 != o.paint_byte0 ||
            paint_byte2 != o.paint_byte2 ||
            livery_index != o.livery_index ||
            entity_seed != o.entity_seed ||
            mod_count != o.mod_count ||
            color_combo_count != o.color_combo_count ||
            variation_seed != o.variation_seed ||
            palette_row_idx != o.palette_row_idx ||
            kit_hash != o.kit_hash ||
            preset_hash != o.preset_hash ||
            tint_scalar != o.tint_scalar ||
            tint_vec_a != o.tint_vec_a ||
            tint_vec_b != o.tint_vec_b ||
            livery_blend != o.livery_blend)
            return false;
        const std::size_t n = std::min<std::size_t>(mod_count, max_mods);
        for (std::size_t i = 0; i < n; ++i) {
            if (mod_hashes[i] != o.mod_hashes[i]) return false;
        }
        return true;
    }
    bool operator!=(const VehiclePaintExt& o) const noexcept { return !(*this == o); }
};
struct VehicleWheelState {
    static constexpr std::size_t max_wheels = 8;
    std::uint8_t wheel_count{};
    std::uint8_t wheel_flags{}; // XiaohuVehicleWheelFlags bitmask
    std::array<float, max_wheels> steer_rad{};
    std::array<float, max_wheels> spin_rad{};
    float angular_vel{};

    bool operator==(const VehicleWheelState& o) const noexcept {
        if (wheel_count != o.wheel_count || wheel_flags != o.wheel_flags || angular_vel != o.angular_vel)
            return false;
        const std::size_t n = std::min<std::size_t>(wheel_count, max_wheels);
        for (std::size_t i = 0; i < n; ++i) {
            if (steer_rad[i] != o.steer_rad[i] || spin_rad[i] != o.spin_rad[i]) return false;
        }
        return true;
    }
    bool operator!=(const VehicleWheelState& o) const noexcept { return !(*this == o); }
};
struct Character {
    std::uint32_t handle{};
    Transform transform{};
    std::vector<Bone> bones;
    std::optional<std::uint32_t> outfit;
    // ETRK v2/v3 metadata (zero/empty in v1 frames).
    std::uint64_t stable_id{};
    std::uint64_t model_hash{};
    std::uint32_t entity_flags{};
    std::uint64_t parent_id{};
    std::int32_t seat_or_slot{-3};
    std::uint64_t bone_layout_id{};
    std::vector<BoneQts> qts_bones;
    std::optional<EntityAppearance> appearance;
};
struct Part { vehicles::Part id{}; vehicles::PartPose pose{}; };
struct Vehicle {
    std::uint32_t handle{};
    Transform transform{};
    std::vector<Part> parts;
    std::optional<std::uint8_t> lights;
    // ETRK v2/v3 metadata (zero/empty in v1 frames).
    std::uint64_t stable_id{};
    std::uint64_t model_hash{};
    std::uint32_t outfit_or_flags{};
    std::uint32_t entity_flags{};
    std::uint64_t parent_id{};
    std::int32_t seat_or_slot{-3};
    std::uint64_t bone_layout_id{};
    std::vector<BoneQts> qts_bones;
    std::optional<EntityAppearance> appearance;
    std::optional<VehiclePaintExt> paint_ext;
    std::optional<VehicleWheelState> wheel_state;
};
struct Prop {
    std::uint32_t handle{};
    Transform transform{};
    // ETRK v2/v3 metadata (zero/empty in v1 frames).
    std::uint64_t stable_id{};
    std::uint64_t model_hash{};
    std::uint32_t outfit_or_flags{};
    std::uint32_t entity_flags{};
    std::uint64_t parent_id{};
    std::int32_t seat_or_slot{-3};
    std::uint64_t bone_layout_id{};
    std::vector<BoneQts> qts_bones;
    std::optional<EntityAppearance> appearance;
};
struct Frame {
    std::uint64_t generation{}; // Host identity epoch for all pools. Nonzero.
    std::optional<std::vector<Character>> characters;
    std::optional<std::vector<Vehicle>> vehicles;
    std::optional<std::vector<Prop>> props;
    world::Sample world;
    std::optional<replay_editor::camera::Pose> camera;
    // ETRK v2/v3 metadata (zero/false in v1 frames).
    std::uint64_t tick_id{};
    std::uint32_t scene_flags{};
    std::uint32_t weather_from{};
    std::uint32_t weather_to{};
    float weather_blend{};
    std::uint32_t capture_cost_us{};
    std::uint16_t prop_count{};
    std::uint16_t parked_vehicle_count{};
    bool has_v2_scene{};
};

struct TimedFrame {
    std::uint64_t time_us{};
    Frame frame;
};

// The title keeps an unseen object at its own camera, in every recording so far; it must never
// become a prop.
inline constexpr std::uint64_t camera_rig_model = 0xc6fa8aa85abc6724ull;
inline bool at_recorded_camera(const Frame& frame, const Prop& prop) noexcept {
    if (prop.model_hash == camera_rig_model) return true;
    if (!frame.camera) return false;
    float d2 = 0.0f;
    for (unsigned k = 0; k < 3; ++k) {
        const float d = prop.transform.position[k] - frame.camera->position[k];
        d2 += d * d;
    }
    return d2 < 0.3f * 0.3f;
}

// Bone layout and Bank 2 (accumulated object-space) helpers.
std::uint64_t fallback_bone_layout_id(std::uint64_t model_hash, std::uint32_t kind,
                                      std::uint32_t bone_count, std::uint32_t scene_flags) noexcept;
void accum_bones_span(const std::vector<BoneQts>& qts_bones, std::uint32_t scene_flags,
                      std::size_t& out_offset, std::size_t& out_count) noexcept;
BoneLayout infer_bone_layout(std::uint64_t layout_id, const std::vector<BoneQts>& qts_bones,
                             std::uint32_t scene_flags) noexcept;

// Encode directly into Recorder scratch. On failure used is zero.
// Encodes ETRK v1 unless f.has_v2_scene is true (in which case encodes ETRK v4).
// Decode supports ETRK v1, v2, v3, and v4 and preserves the previous output on error.
bool encode(const Frame&, std::uint8_t*, std::size_t, std::size_t& used);
bool encode_v2(const Frame&, std::uint8_t*, std::size_t, std::size_t& used);
bool encode_v3(const Frame&, std::uint8_t*, std::size_t, std::size_t& used);
bool encode_v4(const Frame&, std::uint8_t*, std::size_t, std::size_t& used);
bool decode(const std::uint8_t*, std::size_t, Frame&);

// Rotation and transform interpolation helpers (row-vector convention matching bone_space).
std::array<float, 4> basis_to_quat(const std::array<std::array<float, 3>, 3>& axes);
std::array<std::array<float, 3>, 3> quat_to_basis(const std::array<float, 4>& quat);
std::array<float, 4> slerp_quat(const std::array<float, 4>& a, const std::array<float, 4>& b, float alpha);
Transform interpolate_transform(const Transform& a, const Transform& b, float alpha);
// Interpolate two ETRK v2/v3/v4 frames at alpha in [0, 1]. Cuts on teleport, spawn, layout change, generation change or large gap.
bool interpolate_frames(const Frame& a, const Frame& b, float alpha, std::uint64_t dt_us,
                        Frame& out, bool* cut = nullptr);

// Build a clip-level ETRK v4 track (with ~2 s keyframe blocks, quantized bone deltas, bone layouts, appearance, vehicle paint ext, wheels, and seek index) and asset manifest.
bool build_scene_track(const std::vector<TimedFrame>& frames,
                       format::Track& out_track,
                       std::vector<format::AssetEntry>& out_assets,
                       std::uint32_t keyframe_interval_ms = default_keyframe_interval_ms,
                       const std::vector<BoneLayout>* custom_layouts = nullptr);
// Build a legacy clip-level ETRK v3 track (for backward-compatibility tests).
bool build_scene_track_v3(const std::vector<TimedFrame>& frames,
                          format::Track& out_track,
                          std::vector<format::AssetEntry>& out_assets,
                          std::uint32_t keyframe_interval_ms = default_keyframe_interval_ms,
                          const std::vector<BoneLayout>* custom_layouts = nullptr);
// Build a legacy clip-level ETRK v2 track (uncompressed QTS bones) for backward-compatibility tests.
bool build_scene_track_v2(const std::vector<TimedFrame>& frames,
                          format::Track& out_track,
                          std::vector<format::AssetEntry>& out_assets,
                          std::uint32_t keyframe_interval_ms = default_keyframe_interval_ms);
// Extract ETRK v2/v3/v4 frames from a clip's SNAP track and build an ETRK v4 track + asset manifest.
bool build_scene_track_from_snap(const format::Clip& clip,
                                 format::Track& out_track,
                                 std::vector<format::AssetEntry>& out_assets,
                                 std::uint32_t keyframe_interval_ms = default_keyframe_interval_ms);

// One self-contained keyframe block, compressed while playing. Sample times stay
// absolute until the block is written into a clip.
struct SceneBlock {
    std::uint64_t generation{};
    std::uint64_t first_us{}, last_us{};
    std::uint32_t frames{};
    format::Bytes data;                       // the block exactly as an ETRK v4 track stores it
    std::vector<std::uint32_t> time_offsets;  // where each frame's u64 timestamp sits in data
    std::vector<format::AssetEntry> assets;
    std::vector<BoneLayout> layouts;
    // Set instead of data for a block that lies in a mapped file.
    const std::uint8_t* mapped{};
    std::size_t mapped_bytes{};
    const std::uint8_t* begin() const noexcept { return mapped ? mapped : data.data(); }
    std::size_t size() const noexcept { return mapped ? mapped_bytes : data.size(); }
    std::size_t bytes() const noexcept {
        return data.capacity() + time_offsets.capacity() * 4 + assets.capacity() * sizeof(format::AssetEntry) +
               layouts.capacity() * sizeof(BoneLayout) + sizeof(SceneBlock);
    }
};
// Compresses samples one at a time and keeps only the last one uncompressed.
class SceneBlockBuilder {
public:
    SceneBlockBuilder();
    ~SceneBlockBuilder();
    // False leaves the block as it was: other generation, time running back, or malformed sample.
    bool add(std::uint64_t time_us, const Frame& frame);
    bool empty() const noexcept;
    std::uint64_t first_us() const noexcept;
    std::uint64_t last_us() const noexcept;
    std::size_t bytes() const noexcept;
    bool finish(SceneBlock& out); // Hands the block over and starts a new one.
private:
    struct State;
    std::unique_ptr<State> state_;
};
// Track header, manifest and seek index for the blocks in order. The payload of the
// ETRK v4 track is this head followed by each block passed through rebase_scene_block.
bool scene_track_head(const std::vector<const SceneBlock*>& blocks, std::uint64_t origin_us,
                      format::Bytes& head, std::vector<format::AssetEntry>& assets);
// Shift the block's timestamps so that origin_us becomes zero (earlier samples clamp to zero).
void rebase_scene_block(const SceneBlock& block, std::uint64_t origin_us, format::Bytes& out);
// Random-access reader for clip-level ETRK v2 and v3 tracks with ~2 s keyframe blocks.
class SceneTrack {
public:
    struct BlockEntry {
        std::uint64_t start_time_us{};
        std::uint32_t byte_offset{};
        std::uint32_t byte_size{};
    };
    struct ActorSummary {
        std::uint64_t stable_id{};
        std::uint64_t model_hash{};
        std::uint32_t kind{};         // 1=ped, 2=vehicle, 3=prop
        std::uint32_t entity_flags{}; // XiaohuEntityFlags bitmask (bit 0 = local player)
        std::uint64_t first_us{};
        std::uint64_t last_us{};
        std::uint32_t sample_count{};
    };

    // What a recorded prop did during the clip. Most stand still from beginning to end and
    // are in the live world anyway; only the others need a double in 3D Replay.
    struct PropMotion {
        bool moved{};
        bool camera_rig{}; // not a thing but the title's own helper at the camera
        Transform last{};  // where it was seen last
    };
    using PropMotionMap = std::unordered_map<std::uint64_t, PropMotion>; // by stable_id

    static bool has_scene_track(const format::Clip& clip) noexcept;
    static bool inspect_file_has_scene_track(const std::filesystem::path& clip_path) noexcept;
    static bool parse(const format::Clip& clip, SceneTrack& out);
    static bool parse_payload(const format::Bytes& payload, SceneTrack& out);

    bool empty() const noexcept { return blocks_.empty() || total_frames_ == 0; }
    std::uint16_t version() const noexcept { return version_; }
    std::uint64_t generation() const noexcept { return generation_; }
    std::uint64_t duration_us() const noexcept { return duration_us_; }
    std::uint32_t keyframe_interval_ms() const noexcept { return keyframe_interval_ms_; }
    std::size_t block_count() const noexcept { return blocks_.size(); }
    std::size_t frame_count() const noexcept { return total_frames_; }
    const std::vector<format::AssetEntry>& assets() const noexcept { return assets_; }
    const std::vector<BoneLayout>& bone_layouts() const noexcept { return bone_layouts_; }
    std::optional<BoneLayout> find_bone_layout(std::uint64_t layout_id) const noexcept;
    const std::vector<BlockEntry>& blocks() const noexcept { return blocks_; }

    // Summarize every recorded actor across the track (player first, then peds, vehicles, props)
    // with kind, model hash, entity flags, and time alive [first_us, last_us].
    std::vector<ActorSummary> list_actors() const;
    // Worked out once per track (list_actors does it on the side) and shared by its copies.
    std::shared_ptr<const PropMotionMap> prop_motion() const;
    // Takes over what another copy of the same track has worked out already.
    void share_prop_motion(const SceneTrack& same) const;

    // Decode a single ~2 s keyframe block into its constituent timed frames.
    bool decode_block(std::size_t block_index, std::vector<TimedFrame>& out) const;
    // Instant random-access sample with root/bone interpolation. Seek equals play bit-for-bit.
    bool sample_at(std::uint64_t time_us, Frame& out, bool* discontinuity = nullptr) const;
    // Decodes the block of this moment, unless it is there already, for those who read it next.
    // Ten to sixty milliseconds in a full street: for a worker, so that Present need not.
    void prefetch(std::uint64_t time_us) const;
    // Lets go of what is decoded, up to a few hundred megabytes. It is made again when it is needed.
    void forget_decoded() const;
    // Whether everything within `reach_us` of this moment is decoded and there.
    bool ready(std::uint64_t time_us, std::uint64_t reach_us = 0) const;
    // The recorded frames around a time, unblended: `mix` runs from `before` to `after`.
    // Much cheaper than sample_at for one actor. The frames live as long as `keep` does.
    struct Around {
        std::array<std::shared_ptr<const std::vector<TimedFrame>>, 2> keep;
        const Frame* before{};
        const Frame* after{};
        float mix{};
    };
    bool frames_around(std::uint64_t time_us, Around& out) const;
    // Step to the next or previous recorded sample timestamp in seconds.
    double step_seconds(double current_seconds, bool forward) const;

private:
    struct BlockCache;
    bool get_block_cached(std::size_t block_index, std::shared_ptr<const std::vector<TimedFrame>>& out) const;

    std::uint16_t version_{scene_track_version};
    std::uint16_t track_flags_{};
    std::uint64_t generation_{};
    std::uint64_t duration_us_{};
    std::uint32_t keyframe_interval_ms_{default_keyframe_interval_ms};
    std::uint32_t total_frames_{};
    std::vector<format::AssetEntry> assets_;
    std::vector<BoneLayout> bone_layouts_;
    std::vector<BlockEntry> blocks_;
    format::Bytes payload_;
    std::shared_ptr<BlockCache> cache_;
};
} // namespace replay::tracks
