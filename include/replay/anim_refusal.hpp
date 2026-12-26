// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "xiaohu_mod_api_v4.h"
#include <cstdint>

namespace replay::director {

// Why a clip does not play, for the player (translation key + English text).
struct AnimRefusalText {
    const char* key;
    const char* text;
};

inline AnimRefusalText anim_refusal_text(std::uint32_t refusal) noexcept {
    switch (refusal) {
    case XIAOHU_ANIM_NO_SUCH_DICT:
        return {"director.anim_no.dict", "This game does not have that group of animations."};
    case XIAOHU_ANIM_NO_SUCH_CLIP:
        return {"director.anim_no.clip", "That animation is not in its group."};
    case XIAOHU_ANIM_LOAD_TIMEOUT:
        return {"director.anim_no.timeout", "The game took too long to load it. Try again."};
    case XIAOHU_ANIM_NOT_A_PERSON:
        return {"director.anim_no.person", "Only people can play an animation."};
    case XIAOHU_ANIM_IN_VEHICLE:
        return {"director.anim_no.vehicle", "This actor sits in a vehicle. Take them out first."};
    case XIAOHU_ANIM_ACTOR_GONE:
        return {"director.anim_no.gone", "This actor is not in the scene."};
    case XIAOHU_ANIM_TITLE_SAID_NO:
        return {"director.anim_no.title", "The game did not start it for this actor."};
    case XIAOHU_ANIM_TOO_MANY:
        return {"director.anim_no.many", "At most 32 actors can play an animation at a time."};
    case XIAOHU_ANIM_UNSUPPORTED:
        return {"director.anim_no.host", "This version of the game layer cannot play animations."};
    case XIAOHU_ANIM_BAD_REQUEST:
    default:
        return {"director.anim_no.bad", "These settings are not possible for an animation."};
    }
}

} // namespace replay::director
