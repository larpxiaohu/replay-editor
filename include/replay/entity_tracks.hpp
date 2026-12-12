// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/vehicle_reader.hpp"
#include "replay/world_reader.hpp"
#include "replay_editor/camera.hpp"
#include <optional>
#include <vector>

namespace replay::tracks {
using Transform = vehicles::Pose;
struct Bone { std::uint16_t index{}; std::array<std::array<float,3>,4> rows{}; };
struct Character {
    std::uint32_t handle{};
    Transform transform{};
    std::vector<Bone> bones;
    std::optional<std::uint32_t> outfit;
};
struct Part { vehicles::Part id{}; vehicles::PartPose pose{}; };
struct Vehicle {
    std::uint32_t handle{};
    Transform transform{};
    std::vector<Part> parts;
    std::optional<std::uint8_t> lights;
};
struct Prop { std::uint32_t handle{}; Transform transform{}; };
struct Frame {
    std::uint64_t generation{}; // Host identity epoch for all pools. Nonzero.
    std::optional<std::vector<Character>> characters;
    std::optional<std::vector<Vehicle>> vehicles;
    std::optional<std::vector<Prop>> props;
    world::Sample world;
    std::optional<replay_editor::camera::Pose> camera;
};
// Encode directly into Recorder scratch. On failure used is zero.
// Decode preserves the previous output on error.
bool encode(const Frame&, std::uint8_t*, std::size_t, std::size_t& used);
bool decode(const std::uint8_t*, std::size_t, Frame&);
} // namespace replay::tracks
