// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace replay::format {
enum class CueKind {
    title = 0, toBlack = 1, fromBlack = 2, toWhite = 3, fromWhite = 4, dissolve = 5,
    dipToBlack = 6, dipToWhite = 7, wipeLeft = 8, wipeRight = 9, wipeUp = 10, wipeDown = 11,
    irisIn = 12, irisOut = 13, letterboxIn = 14
};
inline constexpr uint32_t max_cue_kind = static_cast<uint32_t>(CueKind::letterboxIn);
enum class TextAlign : uint8_t { left = 0, center = 1, right = 2 };
struct CueStyle {
    float x = 0.08f;
    float y = 0.80f;
    float height = 0.05f;
    uint32_t rgba = 0xffffffffu;
    uint32_t card_rgba = 0u;
    uint32_t fade_in_ms = 0u;
    uint32_t fade_out_ms = 0u;
    TextAlign align = TextAlign::left;
    bool shadow = false;
    bool operator==(const CueStyle& o) const noexcept {
        return x == o.x && y == o.y && height == o.height && rgba == o.rgba &&
               card_rgba == o.card_rgba && fade_in_ms == o.fade_in_ms &&
               fade_out_ms == o.fade_out_ms && align == o.align && shadow == o.shadow;
    }
    bool operator!=(const CueStyle& o) const noexcept { return !(*this == o); }
};
struct Cue {
    CueKind kind{};
    uint32_t begin_ms{}, end_ms{};
    std::string text;
    CueStyle style{};
};
inline constexpr auto overlay_tag=fourcc('O','V','L','Y');
inline void validate_cues(const std::vector<Cue>& cues) {
    if (cues.size()>512) throw std::invalid_argument("Too many overlay cues.");
    std::vector<std::pair<uint32_t,uint32_t>> fades;
    for (const auto& c:cues) {
        if (c.kind<CueKind::title || uint32_t(c.kind)>max_cue_kind || c.begin_ms>=c.end_ms || c.text.size()>4096)
            throw std::invalid_argument("Invalid overlay cue.");
        if (!std::isfinite(c.style.x) || c.style.x < 0.f || c.style.x > 1.f ||
            !std::isfinite(c.style.y) || c.style.y < 0.f || c.style.y > 1.f ||
            !std::isfinite(c.style.height) || c.style.height < 0.01f || c.style.height > 0.30f ||
            uint8_t(c.style.align) > uint8_t(TextAlign::right))
            throw std::invalid_argument("Invalid overlay cue style.");
        if (c.kind!=CueKind::title) fades.emplace_back(c.begin_ms,c.end_ms);
    }
    std::sort(fades.begin(),fades.end());
    for (size_t i=1;i<fades.size();++i) if (fades[i].first<fades[i-1].second)
        throw std::invalid_argument("Fade intervals overlap.");
}
inline void store_cues(std::vector<Track>& tracks,const std::vector<Cue>& cues) {
    validate_cues(cues);
    const CueStyle defaultStyle{};
    bool needsV2 = false;
    for (const auto& c : cues) {
        if (uint32_t(c.kind) > uint32_t(CueKind::dissolve) || c.style != defaultStyle) {
            needsV2 = true;
            break;
        }
    }
    Track t{overlay_tag, uint16_t(needsV2 ? 2 : 1), {}};
    auto put=[&](uint32_t value){for(unsigned i=0;i<4;++i) t.payload.push_back(uint8_t(value>>(8*i)));};
    auto putf=[&](float value){ uint32_t bits = 0; std::memcpy(&bits, &value, 4); put(bits); };
    for (const auto& c:cues) {
        put(uint32_t(c.kind)); put(c.begin_ms); put(c.end_ms); put(uint32_t(c.text.size()));
        t.payload.insert(t.payload.end(),c.text.begin(),c.text.end());
        if (needsV2) {
            putf(c.style.x); putf(c.style.y); putf(c.style.height);
            put(c.style.rgba); put(c.style.card_rgba);
            put(c.style.fade_in_ms); put(c.style.fade_out_ms);
            const uint32_t flags = uint32_t(c.style.align) | (c.style.shadow ? 4u : 0u);
            put(flags);
        }
    }
    auto i=std::find_if(tracks.begin(),tracks.end(),[](auto& x){return x.tag==overlay_tag;});
    if (i==tracks.end()) {
        if (tracks.size()>=128) throw std::invalid_argument("Too many edit tracks.");
        tracks.push_back(std::move(t));
    }
    else if (i->version==1 || i->version==2) *i=std::move(t);
    else throw std::invalid_argument("Unsupported overlay track.");
}
// Missing segment track inherits the source. A present empty track overrides it.
inline bool read_cues(const std::vector<Track>& tracks,std::vector<Cue>& cues) {
    for (const auto& t:tracks) if (t.tag==overlay_tag) {
        if (t.version!=1 && t.version!=2) throw std::invalid_argument("Unsupported overlay track.");
        size_t pos=0;
        auto get=[&](){
            if (t.payload.size()-pos<4) throw std::invalid_argument("Truncated overlay track.");
            uint32_t value=0;
            for (unsigned i=0;i<4;++i) value|=uint32_t(t.payload[pos++])<<(8*i);
            return value;
        };
        auto getf=[&](){ uint32_t bits = get(); float v = 0.f; std::memcpy(&v, &bits, 4); return v; };
        std::vector<Cue> out;
        while(pos<t.payload.size()) {
            if(out.size()==512) throw std::invalid_argument("Too many overlay cues.");
            auto kind=get(),begin=get(),end=get(),size=get();
            const uint32_t maxKind = t.version == 1 ? uint32_t(CueKind::dissolve) : max_cue_kind;
            if(kind>maxKind || size>4096 || size>t.payload.size()-pos)
                throw std::invalid_argument("Invalid overlay cue.");
            Cue cue{CueKind(kind),begin,end,std::string(t.payload.begin()+pos,t.payload.begin()+pos+size),{}};
            pos+=size;
            if (t.version == 2) {
                cue.style.x = getf();
                cue.style.y = getf();
                cue.style.height = getf();
                cue.style.rgba = get();
                cue.style.card_rgba = get();
                cue.style.fade_in_ms = get();
                cue.style.fade_out_ms = get();
                const uint32_t flags = get();
                if ((flags & ~7u) != 0 || (flags & 3u) > uint32_t(TextAlign::right))
                    throw std::invalid_argument("Invalid overlay cue flags.");
                cue.style.align = static_cast<TextAlign>(flags & 3u);
                cue.style.shadow = (flags & 4u) != 0;
            }
            out.push_back(std::move(cue));
        }
        validate_cues(out);
        cues.swap(out); return true;
    }
    return false;
}
}
