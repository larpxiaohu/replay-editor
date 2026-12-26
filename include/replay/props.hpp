// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Props (street furniture, crates, things in a hand) in Director mode and 3D Replay.
namespace replay::props {

inline constexpr std::uint32_t kind_prop = 3;
// The host holds at most this many props in one scene (of 128 puppets).
inline constexpr std::uint32_t max_host_props = 64;

// Same numbers as XiaohuAttachSlot and as written in .vdir files.
enum class AttachSlot : std::int32_t {
    none = 0,
    right_hand = 1,
    left_hand = 2,
    head = 3,
    chest = 4,
    body = 5,
};
inline constexpr std::array<AttachSlot, 5> attach_slots{
    AttachSlot::right_hand, AttachSlot::left_hand, AttachSlot::head,
    AttachSlot::chest, AttachSlot::body};

// Stable words for test scripts and logs ("right_hand" ...).
const char* attach_slot_word(AttachSlot slot) noexcept;
std::optional<AttachSlot> parse_attach_slot(std::string_view word) noexcept;
bool valid_attach_slot(std::int32_t slot) noexcept;
// Key and English text of the label shown to the player.
struct Label { const char* key; const char* english; };
Label attach_slot_label(AttachSlot slot) noexcept;

// Props known by sight: each hash was recorded in the game, and what stands there was looked
// up in the picture of the same moment. The host is still asked before one is offered.
struct CatalogEntry {
    std::uint64_t model_hash;
    const char* key;     // editor/lang key
    const char* english;
};
const std::vector<CatalogEntry>& catalog();
const CatalogEntry* find_known(std::uint64_t model_hash) noexcept;
std::string default_label(std::uint64_t model_hash);

// Angles in degrees {pitch, roll, heading} of a basis; the inverse of director::actor_transform.
std::array<float, 3> degrees_from_axes(const std::array<std::array<float, 3>, 3>& axes) noexcept;

// The prop the camera looks at: the one closest to the middle of the picture, in front of the
// camera, within `max_distance` metres. Its index in `frame.props`.
std::optional<std::size_t> prop_in_view(const tracks::Frame& frame,
                                        const std::array<float, 3>& camera_position,
                                        const std::array<float, 3>& camera_forward,
                                        float max_distance = 25.0f) noexcept;

} // namespace replay::props
