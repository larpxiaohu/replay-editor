// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include "replay/clip_format.hpp"
#include "replay_editor/markers.hpp"
#include <map>
#include <cstring>

namespace replay::controller {
namespace markers=replay_editor::markers;
namespace ui=replay_editor::ui;

// Index offsets instead of borrowing payload pointers. Saving edits can move tracks.
class RecordedTargets {
    struct Record { uint64_t us; uint32_t offset, bytes; };
    std::vector<Record> records_;
    size_t track_{}, cached_=SIZE_MAX;
    std::optional<replay_editor::camera::Pose> camera_;
    std::map<ui::Id,markers::Transform> transforms_;
    std::vector<ui::CameraTarget> names_;

    static markers::Transform transform(const replay_editor::camera::Pose& p) {
        const auto& b=p.back;
        const float h=std::hypot(b[0],b[1]);
        constexpr float deg=57.2957795f;
        freecam::Vec3 angles{deg*std::atan2(-b[2],h),0,0};
        if (h>.00001f) {
            angles.z=deg*std::atan2(b[0],-b[1]);
            angles.y=deg*std::atan2(-p.right[2],p.up[2]);
        } else angles.z=deg*std::atan2(p.right[1],p.right[0]);
        return {{p.position[0],p.position[1],p.position[2]},angles};
    }
    // Binding must be reproducible after reopening the clip, even after a pool
    // reset reuses the same handle. Hash little-endian identity fields explicitly.
    static ui::Id identity(uint64_t generation,unsigned channel,uint32_t handle) {
        uint64_t h=14695981039346656037ull;
        for (auto v:{generation,uint64_t(channel),uint64_t(handle)}) {
            for (unsigned i=0;i<8;++i) {h^=uint8_t(v>>(8*i)); h*=1099511628211ull;}
        }
        return h;
    }
    template<class Entries>
    void add(const Entries& entries,uint64_t generation,unsigned channel,const char* name) {
        if (!entries) return;
        for (const auto& e:*entries) {
            const auto& axes=e.transform.axes;
            // Title entity axes are right, forward, up. Camera rows are right, up, back.
            replay_editor::camera::Pose pose{axes[0],axes[2],{-axes[1][0],-axes[1][1],-axes[1][2]},e.transform.position,60};
            if (!replay_editor::camera::valid(pose)) continue;
            auto id=identity(generation,channel,e.handle);
            if (!id || !transforms_.emplace(id,transform(pose)).second) continue;
            names_.push_back({{id,std::string(name)+" "+std::to_string(e.handle)},{}});
        }
    }
public:
    void index(const format::Clip& clip) {
        *this={};
        for (size_t i=0;i<clip.tracks.size();++i) {
            const auto& t=clip.tracks[i];
            if (t.tag!=format::fourcc('S','N','A','P') || t.version!=1) continue;
            track_=i;
            const auto& bytes=t.payload;
            for (size_t pos=0;pos<bytes.size();) {
                if (bytes.size()-pos<12) {records_.clear();break;}
                uint64_t us; uint32_t len;
                std::memcpy(&us,bytes.data()+pos,8); std::memcpy(&len,bytes.data()+pos+8,4);
                pos+=12;
                if (len>bytes.size()-pos || (!records_.empty() && us<records_.back().us)) {records_.clear();break;}
                // Unknown snapshots still mark a sample boundary. Do not
                // carry an actor or camera across a gap in the recorded data.
                bool known=len>=14 && !std::memcmp(bytes.data()+pos,"ETRK",4);
                if (known || records_.empty() || records_.back().bytes)
                    records_.push_back({us,uint32_t(pos),known ? len : 0});
                pos+=len;
            }
            break;
        }
    }
    void sample(const format::Clip& clip,double seconds,ui::Snapshot& snapshot) {
        auto us=uint64_t(std::llround(seconds*1000000));
        auto next=std::upper_bound(records_.begin(),records_.end(),us,
            [](uint64_t t,const Record& r){return t<r.us;});
        size_t current=next==records_.begin() ? SIZE_MAX : size_t(next-records_.begin()-1);
        if (current==cached_) return;
        cached_=current;
        camera_.reset(); transforms_.clear(); names_.clear();
        if (current!=SIZE_MAX) {
            const auto& r=records_[current];
            tracks::Frame frame;
            if (r.bytes && tracks::decode(clip.tracks[track_].payload.data()+r.offset,r.bytes,frame)) {
                camera_=frame.camera;
                add(frame.characters,frame.generation,1,"Character");
                add(frame.vehicles,frame.generation,2,"Vehicle");
                add(frame.props,frame.generation,3,"Prop");
            }
        }
        snapshot.recordedCamera=scene().recorded;
        snapshot.cameraTargets=names_;
        for (auto& entry:snapshot.cameraTargets) {
            const auto& frame=transforms_.at(entry.entity.id);
            const auto p=frame.position;
            entry.rotation=frame.rotation;
            entry.position=std::array<double,3>{p.x,p.y,p.z};
        }
    }
    auto camera() const {return camera_;}
    double step(double seconds,bool forward) const {
        if (records_.empty()) return seconds+(forward ? 1. : -1.)/30.;
        auto us=uint64_t(std::llround(seconds*1000000));
        if (forward) {
            auto it=std::upper_bound(records_.begin(),records_.end(),us,[](auto t,const Record& r){return t<r.us;});
            return it==records_.end() ? seconds : it->us*.000001;
        }
        auto it=std::lower_bound(records_.begin(),records_.end(),us,[](const Record& r,auto t){return r.us<t;});
        return it==records_.begin() ? 0. : std::prev(it)->us*.000001;
    }
    std::optional<markers::Transform> target(ui::TargetBinding binding) const {
        auto found=transforms_.find(binding.entity);
        // Cached bone rows have no verified world-space transform.
        if (binding.bone || found==transforms_.end()) return {};
        return found->second;
    }
    markers::Scene scene() {
        markers::Scene out;
        if(camera_) out.recorded=transform(*camera_);
        out.target=[](void* ctx,ui::TargetBinding b,double){return static_cast<RecordedTargets*>(ctx)->target(b);};
        out.context=this;
        return out;
    }
};
}
