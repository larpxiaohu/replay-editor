// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// A made-up game with three groups of animations, for the tests.
#include "replay/director_anims.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

// The first place of a ready-made animation.
inline replay::director::AnimCandidate ready_made(const char* id) {
    std::size_t count = 0;
    const auto* p = replay::director::anim_presets(count);
    for (std::size_t i = 0; i < count; ++i)
        if (!std::strcmp(p[i].id, id)) return p[i].candidates[0];
    return {};
}

struct FakeAnims {
    std::map<uint32_t, std::vector<XiaohuAnimClipInfo>> groups;
    std::map<uint64_t, XiaohuAnimStatus> running;
    std::vector<XiaohuAnimRequest> played;
    uint32_t asked{};
    int polls{}, stops{}, listCalls{};

    void reset() {
        *this = {};
        const auto clip = [](const char* name, float length) {
            XiaohuAnimClipInfo c{};
            c.clip_hash = replay::director::anim_hash(name);
            c.length_s = length;
            std::snprintf(c.name, sizeof(c.name), "%s", name);
            return c;
        };
        using replay::director::anim_hash;
        auto wave = clip("wave_a", 2.5f);
        wave.clip_hash = ready_made("wave").clip;
        groups[ready_made("wave").dict] = {wave, clip("wave_b", 3.0f)};
        groups[ready_made("handsup").dict] = {clip("somebody_else", 1.0f)}; // the hands-up clip is not in it
        groups[anim_hash("odd@group")] = {clip("odd_clip", 4.0f)};
    }
};
inline FakeAnims g_anims;

inline void install_fake_anims(XiaohuModApiV4& api) {
    g_anims.reset();
    api.scene_capabilities |= XIAOHU_SCENE_PUPPET_ANIM | XIAOHU_SCENE_ANIM_CATALOGUE;
    api.puppet_play_clip = [](uint64_t, uint64_t puppet, const XiaohuAnimRequest* r) -> int32_t {
        if (!r || r->size != sizeof(*r)) return -static_cast<int32_t>(XIAOHU_ANIM_BAD_REQUEST);
        g_anims.played.push_back(*r);
        XiaohuAnimStatus s{};
        s.size = sizeof(s);
        s.dict_hash = r->dict_hash;
        s.clip_hash = r->clip_hash;
        s.state = XIAOHU_ANIM_REFUSED;
        s.refusal = XIAOHU_ANIM_NO_SUCH_DICT;
        if (const auto it = g_anims.groups.find(r->dict_hash); it != g_anims.groups.end()) {
            s.refusal = XIAOHU_ANIM_NO_SUCH_CLIP;
            for (const auto& c : it->second) {
                if (c.clip_hash != r->clip_hash) continue;
                s.state = XIAOHU_ANIM_LOADING;
                s.refusal = 0;
                s.length_s = c.length_s;
            }
        }
        g_anims.running[puppet] = s;
        return 1;
    };
    api.puppet_stop_clip = [](uint64_t, uint64_t puppet, float) -> int32_t {
        ++g_anims.stops;
        return g_anims.running.erase(puppet) ? 1 : 0;
    };
    api.puppet_clip_status = [](uint64_t, uint64_t puppet, XiaohuAnimStatus* out) -> int32_t {
        XiaohuAnimStatus s{};
        s.size = sizeof(s);
        if (const auto it = g_anims.running.find(puppet); it != g_anims.running.end()) {
            s = it->second;
            if (it->second.state == XIAOHU_ANIM_LOADING) {
                it->second.state = XIAOHU_ANIM_PLAYING;
                it->second.phase = 0.25f;
            }
        }
        if (out) *out = s;
        return s.state;
    };
    api.anim_dict_exists = [](uint32_t d) -> int32_t { return g_anims.groups.count(d) ? 1 : 0; };
    api.anim_list_dicts = [](uint32_t* out, uint32_t capacity) -> uint32_t {
        ++g_anims.listCalls;
        uint32_t n = 0;
        for (const auto& g : g_anims.groups) {
            if (out && n < capacity) out[n] = g.first;
            ++n;
        }
        return n;
    };
    api.anim_list_clips = [](uint32_t d, XiaohuAnimClipInfo* out, uint32_t capacity, uint32_t* total) -> int32_t {
        if (total) *total = 0;
        if (g_anims.asked != d) {
            g_anims.asked = d;
            g_anims.polls = 0;
        }
        const auto it = g_anims.groups.find(d);
        if (it == g_anims.groups.end()) return -static_cast<int32_t>(XIAOHU_ANIM_NO_SUCH_DICT);
        if (++g_anims.polls < 3) return 0;
        if (total) *total = static_cast<uint32_t>(it->second.size());
        if (out) std::copy_n(it->second.begin(), std::min<size_t>(capacity, it->second.size()), out);
        return 1;
    };
}
