// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include <algorithm>
#include <stdexcept>

namespace replay::format {
enum class CueKind { title, toBlack, fromBlack, toWhite, fromWhite, dissolve };
struct Cue {
    CueKind kind{};
    uint32_t begin_ms{}, end_ms{};
    std::string text;
};
inline constexpr auto overlay_tag=fourcc('O','V','L','Y');
inline void validate_cues(const std::vector<Cue>& cues) {
    if (cues.size()>512) throw std::invalid_argument("Too many overlay cues.");
    std::vector<std::pair<uint32_t,uint32_t>> fades;
    for (const auto& c:cues) {
        if (c.kind<CueKind::title || c.kind>CueKind::dissolve || c.begin_ms>=c.end_ms || c.text.size()>4096)
            throw std::invalid_argument("Invalid overlay cue.");
        if (c.kind!=CueKind::title) fades.emplace_back(c.begin_ms,c.end_ms);
    }
    std::sort(fades.begin(),fades.end());
    for (size_t i=1;i<fades.size();++i) if (fades[i].first<fades[i-1].second)
        throw std::invalid_argument("Fade intervals overlap.");
}
inline void store_cues(std::vector<Track>& tracks,const std::vector<Cue>& cues) {
    validate_cues(cues);
    Track t{overlay_tag,1,{}};
    auto put=[&](uint32_t value){for(unsigned i=0;i<4;++i) t.payload.push_back(uint8_t(value>>(8*i)));};
    for (const auto& c:cues) {
        put(uint32_t(c.kind)); put(c.begin_ms); put(c.end_ms); put(uint32_t(c.text.size()));
        t.payload.insert(t.payload.end(),c.text.begin(),c.text.end());
    }
    auto i=std::find_if(tracks.begin(),tracks.end(),[](auto& x){return x.tag==overlay_tag;});
    if (i==tracks.end()) {
        if (tracks.size()>=128) throw std::invalid_argument("Too many edit tracks.");
        tracks.push_back(std::move(t));
    }
    else if (i->version==1) *i=std::move(t);
    else throw std::invalid_argument("Unsupported overlay track.");
}
// Missing segment track inherits the source. A present empty track overrides it.
inline bool read_cues(const std::vector<Track>& tracks,std::vector<Cue>& cues) {
    for (const auto& t:tracks) if (t.tag==overlay_tag) {
        if (t.version!=1) throw std::invalid_argument("Unsupported overlay track.");
        size_t pos=0;
        auto get=[&](){
            if (t.payload.size()-pos<4) throw std::invalid_argument("Truncated overlay track.");
            uint32_t value=0;
            for (unsigned i=0;i<4;++i) value|=uint32_t(t.payload[pos++])<<(8*i);
            return value;
        };
        std::vector<Cue> out;
        while(pos<t.payload.size()) {
            if(out.size()==512) throw std::invalid_argument("Too many overlay cues.");
            auto kind=get(),begin=get(),end=get(),size=get();
            if(kind>uint32_t(CueKind::dissolve) || size>4096 || size>t.payload.size()-pos)
                throw std::invalid_argument("Invalid overlay cue.");
            out.push_back({CueKind(kind),begin,end,std::string(t.payload.begin()+pos,t.payload.begin()+pos+size)});
            pos+=size;
        }
        validate_cues(out);
        cues.swap(out); return true;
    }
    return false;
}
}
