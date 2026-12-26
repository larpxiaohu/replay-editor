// SPDX-License-Identifier: GPL-3.0-only
#include "replay/props.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace replay::props {

static_assert(kind_prop == XIAOHU_ACTOR_PROP);
static_assert(static_cast<int>(AttachSlot::right_hand) == XIAOHU_ATTACH_RIGHT_HAND);
static_assert(static_cast<int>(AttachSlot::left_hand) == XIAOHU_ATTACH_LEFT_HAND);
static_assert(static_cast<int>(AttachSlot::head) == XIAOHU_ATTACH_HEAD);
static_assert(static_cast<int>(AttachSlot::chest) == XIAOHU_ATTACH_CHEST);
static_assert(static_cast<int>(AttachSlot::body) == XIAOHU_ATTACH_BODY);

const char* attach_slot_word(AttachSlot slot) noexcept {
    switch (slot) {
    case AttachSlot::none: return "none";
    case AttachSlot::right_hand: return "right_hand";
    case AttachSlot::left_hand: return "left_hand";
    case AttachSlot::head: return "head";
    case AttachSlot::chest: return "chest";
    case AttachSlot::body: return "body";
    }
    return "none";
}

std::optional<AttachSlot> parse_attach_slot(std::string_view word) noexcept {
    for (const AttachSlot slot : attach_slots)
        if (word == attach_slot_word(slot)) return slot;
    return std::nullopt;
}

bool valid_attach_slot(std::int32_t slot) noexcept {
    return std::any_of(attach_slots.begin(), attach_slots.end(),
                       [slot](AttachSlot s) { return static_cast<std::int32_t>(s) == slot; });
}

Label attach_slot_label(AttachSlot slot) noexcept {
    switch (slot) {
    case AttachSlot::right_hand: return {"props.slot.right_hand", "Right hand"};
    case AttachSlot::left_hand: return {"props.slot.left_hand", "Left hand"};
    case AttachSlot::head: return {"props.slot.head", "Head"};
    case AttachSlot::chest: return {"props.slot.chest", "Chest"};
    case AttachSlot::body: return {"props.slot.body", "Middle of the body"};
    case AttachSlot::none: break;
    }
    return {"props.slot.none", "Nowhere"};
}

const std::vector<CatalogEntry>& catalog() {
    static const std::vector<CatalogEntry> entries{
#include "prop_catalog.inc"
    };
    return entries;
}

const CatalogEntry* find_known(std::uint64_t model_hash) noexcept {
    for (const auto& e : catalog())
        if (e.model_hash == model_hash) return &e;
    return nullptr;
}

std::string default_label(std::uint64_t model_hash) {
    if (const auto* known = find_known(model_hash)) return known->english;
    char text[32];
    std::snprintf(text, sizeof(text), "Prop %08llX",
                  static_cast<unsigned long long>(model_hash >> 32));
    return text;
}

std::array<float, 3> degrees_from_axes(const std::array<std::array<float, 3>, 3>& axes) noexcept {
    constexpr float to_deg = 57.29577951308232f;
    const auto& right = axes[0];
    const auto& forward = axes[1];
    const auto& up = axes[2];
    const float pitch = std::asin(std::clamp(forward[2], -1.0f, 1.0f));
    float roll = 0.0f, heading = 0.0f;
    if (std::fabs(std::cos(pitch)) > 1e-4f) {
        roll = std::atan2(-right[2], up[2]);
        heading = std::atan2(-forward[0], forward[1]);
    } else {
        heading = std::atan2(right[1], right[0]);
    }
    std::array<float, 3> out{pitch * to_deg, roll * to_deg, heading * to_deg};
    for (float& v : out) if (!std::isfinite(v)) v = 0.0f;
    return out;
}

std::optional<std::size_t> prop_in_view(const tracks::Frame& frame,
                                        const std::array<float, 3>& camera_position,
                                        const std::array<float, 3>& camera_forward,
                                        float max_distance) noexcept {
    if (!frame.props) return std::nullopt;
    const float len = std::sqrt(camera_forward[0] * camera_forward[0] +
                                camera_forward[1] * camera_forward[1] +
                                camera_forward[2] * camera_forward[2]);
    if (!std::isfinite(len) || len < 1e-4f) return std::nullopt;
    std::optional<std::size_t> best;
    float best_score = 0.0f;
    for (std::size_t i = 0; i < frame.props->size(); ++i) {
        const auto& p = (*frame.props)[i];
        if (!p.model_hash || tracks::at_recorded_camera(frame, p)) continue;
        float along = 0.0f, dist2 = 0.0f;
        for (unsigned k = 0; k < 3; ++k) {
            // A prop's own point is mostly at its foot: aim half a metre above it.
            const float d = p.transform.position[k] + (k == 2 ? 0.5f : 0.0f) - camera_position[k];
            along += d * camera_forward[k] / len;
            dist2 += d * d;
        }
        const float dist = std::sqrt(dist2);
        if (!std::isfinite(dist) || dist > max_distance || along <= 0.3f) continue;
        const float off = std::sqrt(std::max(0.0f, dist2 - along * along));
        const float angle = off / along;
        if (angle > 0.45f) continue; // about 24 degrees off the middle
        // Of two in line the nearer one is meant.
        const float score = angle + 0.01f * dist;
        if (!best || score < best_score) {
            best = i;
            best_score = score;
        }
    }
    return best;
}

} // namespace replay::props
