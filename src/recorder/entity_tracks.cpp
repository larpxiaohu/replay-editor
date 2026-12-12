// SPDX-License-Identifier: GPL-3.0-only
#include "replay/entity_tracks.hpp"
#include "replay/clip_format.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace replay::tracks {
namespace {
using format::fourcc;
constexpr auto magic = fourcc('E','T','R','K');
constexpr auto peds = fourcc('P','E','D','S'), vehs = fourcc('V','E','H','S');
constexpr auto props = fourcc('P','R','O','P'), world_tag = fourcc('W','R','L','D');
constexpr auto camera_tag = fourcc('C','A','M','R');
constexpr std::size_t max_entities = 131072, max_pose_items = 65535;
static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
struct Writer {
    std::uint8_t* next;
    std::size_t left;
    template<class T> bool scalar(T value) {
        if (sizeof(T)>left) return false;
        // Supported targets use little-endian scalar representations.
        std::memcpy(next,&value,sizeof(T));
        next+=sizeof(T); left-=sizeof(T);
        return true;
    }
    template<class T, class F> bool optional(const std::optional<T>& v,F body) {
        return scalar(std::uint8_t(v.has_value())) && (!v || body(*v));
    }
    template<class T, class F> bool list(const std::vector<T>& v,std::size_t max,std::size_t,F body) {
        if (v.size()>max || !scalar(std::uint32_t(v.size()))) return false;
        for (const auto& item:v) if (!body(item)) return false;
        return true;
    }
    template<class F> bool section(std::uint32_t tag,F body) {
        if (!scalar(tag) || !scalar(std::uint16_t(1))) return false;
        Writer length=*this;
        if (!scalar(std::uint32_t(0))) return false;
        auto start=left;
        if (!body() || start-left>UINT32_MAX) return false;
        return length.scalar(std::uint32_t(start-left));
    }
};
struct Reader {
    const std::uint8_t* next;
    std::size_t left;
    template<class T> bool scalar(T& value) {
        if (sizeof(T)>left) return false;
        std::memcpy(&value,next,sizeof(T));
        next+=sizeof(T); left-=sizeof(T);
        return true;
    }
    template<class T, class F> bool optional(std::optional<T>& v,F body) {
        std::uint8_t present;
        if (!scalar(present) || present>1) return false;
        return !present || body(v.emplace());
    }
    template<class T, class F> bool list(std::vector<T>& v,std::size_t max,std::size_t minimum,F body) {
        std::uint32_t count;
        if (!scalar(count) || count>max || count>left/minimum) return false;
        v.resize(count);
        for (auto& item:v) if (!body(item)) return false;
        return true;
    }
};
template<class A,class V> bool floats(A& a,V& values) {
    for (auto& v:values) if (!a.scalar(v) || !std::isfinite(v)) return false;
    return true;
}
template<class A,class T> bool transform(A& a,T& t) {
    for (auto& row:t.axes) if (!floats(a,row)) return false;
    return floats(a,t.position);
}
template<class A,class L> bool characters(A& a,L& list) {
    return a.list(list,max_entities,57,[&](auto& c) {
        return a.scalar(c.handle) && transform(a,c.transform) &&
            a.optional(c.outfit,[&](auto& id){return a.scalar(id);}) &&
            a.list(c.bones,max_pose_items,50,[&](auto& b){
                if (!a.scalar(b.index)) return false;
                for (auto& row:b.rows) if (!floats(a,row)) return false;
                return true;
            });
    });
}
template<class A,class L> bool vehicles_list(A& a,L& list) {
    return a.list(list,max_entities,57,[&](auto& v){
        return a.scalar(v.handle) && transform(a,v.transform) &&
            a.optional(v.lights,[&](auto& byte){return a.scalar(byte);}) &&
            a.list(v.parts,max_pose_items,44,[&](auto& p){
                return a.scalar(p.id) && floats(a,p.pose.rotation) &&
                       floats(a,p.pose.translation) && floats(a,p.pose.scale);
            });
    });
}
template<class A,class L> bool prop_list(A& a,L& list) {
    return a.list(list,max_entities,52,[&](auto& p){return a.scalar(p.handle) && transform(a,p.transform);});
}
bool frozen(Reader& a,bool& f) {
    std::uint8_t byte{};
    if (!a.scalar(byte) || byte>1) return false;
    f=byte!=0;
    return true;
}
bool frozen(Writer& a,bool f) { return a.scalar(std::uint8_t(f)); }
template<class A,class W> bool world_sample(A& a,W& w) {
    return a.optional(w.clock,[&](auto& c){
        return a.scalar(c.weekday) && a.scalar(c.day) && a.scalar(c.month_zero_based) &&
               a.scalar(c.year) && a.scalar(c.hour) && a.scalar(c.minute) &&
               a.scalar(c.second) && a.scalar(c.millisecond);
    }) && a.optional(w.weather,[&](auto& s){
        return a.scalar(s.season_set) && a.scalar(s.cycle) && a.scalar(s.forced_type) &&
               a.scalar(s.transition_from) && a.scalar(s.transition_target) && frozen(a,s.frozen);
    });
}
template<class A,class C> bool camera(A& a,C& c) {
    return floats(a,c.right) && floats(a,c.up) && floats(a,c.back) &&
           floats(a,c.position) && a.scalar(c.vertical_fov_degrees) && replay_editor::camera::valid(c);
}
}
bool encode(const Frame& f,std::uint8_t* dst,std::size_t capacity,std::size_t& used) {
    used=0;
    Writer a{dst,capacity};
    if (!dst || !f.generation || !a.scalar(magic) || !a.scalar(std::uint16_t(1)) ||
        !a.scalar(f.generation)) return false;
    if (f.characters && !a.section(peds,[&]{return characters(a,*f.characters);})) return false;
    if (f.vehicles && !a.section(vehs,[&]{return vehicles_list(a,*f.vehicles);})) return false;
    if (f.props && !a.section(props,[&]{return prop_list(a,*f.props);})) return false;
    if ((f.world.clock || f.world.weather) && !a.section(world_tag,[&]{return world_sample(a,f.world);})) return false;
    if (f.camera && !a.section(camera_tag,[&]{return camera(a,*f.camera);})) return false;
    used=capacity-a.left;
    return true;
}
bool decode(const std::uint8_t* src,std::size_t size,Frame& output) try {
    Reader a{src,size};
    Frame f;
    std::uint32_t tag;
    std::uint16_t version;
    if (!src || !a.scalar(tag) || tag!=magic || !a.scalar(version) || version!=1 ||
        !a.scalar(f.generation) || !f.generation) return false;
    bool has_world=false;
    while (a.left) {
        std::uint32_t bytes;
        if (!a.scalar(tag) || !a.scalar(version) || !a.scalar(bytes) || bytes>a.left) return false;
        Reader body{a.next,bytes};
        a.next+=bytes; a.left-=bytes;
        if (version!=1) continue;
        switch (tag) {
        case peds: if (f.characters || !characters(body,f.characters.emplace())) return false; break;
        case vehs: if (f.vehicles || !vehicles_list(body,f.vehicles.emplace())) return false; break;
        case props: if (f.props || !prop_list(body,f.props.emplace())) return false; break;
        case world_tag:
            if (has_world || !world_sample(body,f.world)) return false;
            has_world=true; break;
        case camera_tag: if (f.camera || !camera(body,f.camera.emplace())) return false; break;
        default: continue;
        }
        if (body.left) return false;
    }
    output=std::move(f);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}
} // namespace replay::tracks
