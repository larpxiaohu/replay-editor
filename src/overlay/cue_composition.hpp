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
            title.fade_in_us=uint64_t(cue.style.fade_in_ms)*1000;
            title.fade_out_us=uint64_t(cue.style.fade_out_ms)*1000;
            title.x=cue.style.x; title.y=cue.style.y;
            title.height=cue.style.height;
            title.rgba=cue.style.rgba;
            title.card_rgba=cue.style.card_rgba;
            title.align=static_cast<uint8_t>(cue.style.align);
            title.shadow=cue.style.shadow;
            content.text.push_back(std::move(title));
        } else {
            constexpr TransitionKind fades[]={
                TransitionKind::ToBlack,TransitionKind::FromBlack,
                TransitionKind::ToWhite,TransitionKind::FromWhite,
                TransitionKind::Dissolve,
                TransitionKind::DipToBlack,TransitionKind::DipToWhite,
                TransitionKind::WipeLeft,TransitionKind::WipeRight,
                TransitionKind::WipeUp,TransitionKind::WipeDown,
                TransitionKind::IrisIn,TransitionKind::IrisOut,
                TransitionKind::LetterboxIn
            };
            const unsigned idx = unsigned(cue.kind) - 1;
            if (idx < std::size(fades))
                content.transitions.push_back({fades[idx],begin,end});
        }
    }
    return content;
}
}
