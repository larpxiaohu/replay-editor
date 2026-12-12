// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "composition.h"
#include "replay/overlay_track.hpp"

namespace replay::overlay {
// Source-time intervals are half-open, including when two fades share an endpoint.
inline Composition cue_composition(const std::vector<format::Cue>& cues,uint64_t time_us) {
    Composition content;
    for (const auto& cue:cues) {
        const uint64_t begin=uint64_t(cue.begin_ms)*1000,end=uint64_t(cue.end_ms)*1000;
        if (time_us<begin || time_us>=end) continue;
        if (cue.kind==format::CueKind::title) {
            TextCue title;
            title.begin_us=begin; title.end_us=end; title.text=cue.text;
            title.x=.08f; title.y=.8f;
            content.text.push_back(std::move(title));
        } else {
            constexpr TransitionKind fades[]={TransitionKind::ToBlack,TransitionKind::FromBlack,
                TransitionKind::ToWhite,TransitionKind::FromWhite,TransitionKind::Dissolve};
            content.transitions.push_back({fades[unsigned(cue.kind)-1],begin,end});
        }
    }
    return content;
}
}
