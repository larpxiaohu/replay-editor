// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace replay::vehicles {
using Address = std::uint64_t;
struct Memory {
    void* context;
    // Copy exactly size bytes or return false. Addresses are host process VAs.
    bool (*copy)(void*, Address, void*, std::size_t);
};
struct Pose {
    std::array<std::array<float, 3>, 3> axes;
    std::array<float, 3> position;
};
enum class Part : std::uint32_t {
    wheel_lf = 0xc5632281, wheel_rf = 0x07f7a965, wheel_lr = 0x6512e1d6, wheel_rr = 0x638be088,
    hub_lf = 0xe7f1360d, hub_rf = 0x8924db8a, hub_lr = 0x0d6280ef, hub_rr = 0xb79f3882,
    door_dside_f = 0x6801c9cc, door_pside_f = 0x98303b0f,
    door_dside_r = 0xe179bcee, door_pside_r = 0x41628d75,
    headlight_l = 0x8f403980, headlight_r = 0xe7acea50,
    taillight_l = 0xb356fc4d, taillight_r = 0x367d8298
};
struct PartPose {
    std::array<float, 4> rotation; // XYZW in the title cache
    std::array<float, 3> translation, scale;
};
// All vectors use the cache frame. Capture neutral at zero steer and a known spin phase.
struct WheelCalibration {
    std::array<float, 4> neutral_xyzw;
    std::array<float, 3> steering_axis, neutral_axle;
};
struct WheelAngles { float steering_radians, spin_phase_radians; };
enum class Result { sampled, absent, unavailable };

// Bind again after title reload. Sample only during a coherent local-game read window.
class Reader {
public:
    bool bind(Memory memory, Address image_base);
    Result occupied_vehicle(Address current_ped, Address& frame_local_vehicle) const;
    // Input must already be identified as a vehicle in this same read window.
    Result pose(Address current_vehicle, Pose& output) const;
    Result cached_part_pose(Address vehicle, Part part, PartPose& output) const;
    Result wheel_angles(Address vehicle, Part wheel, const WheelCalibration& calibration,
                        WheelAngles& output) const;
    // Normalized keyed state matched to this model's named side-door bone.
    Result door_open_ratio(Address vehicle, Part door, float& output) const;
    // Opaque per-instance VehicleLights record byte. Its value has no verified beam mapping.
    Result lights_record_byte(Address vehicle, std::uint8_t& output) const;
private:
    Memory memory_{};
    Address base_{};
};
}
