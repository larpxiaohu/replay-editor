// SPDX-License-Identifier: GPL-3.0-only
#include "replay/reader_track_source.hpp"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <new>
#include <unordered_map>

namespace replay::tracks {
namespace {
using Address = std::uint64_t;
bool copy(peds::Memory m, Address base, Address offset, void* dst,std::size_t count) {
    return m.copy && base && offset<=UINT64_MAX-base && count<=UINT64_MAX-(base+offset) &&
           m.copy(m.context,base+offset,dst,count);
}
bool consume(std::size_t& budget,std::size_t bytes) {
    if (bytes>budget) return false;
    budget-=bytes;
    return true;
}
bool read_props(const SnapshotView& v,std::vector<Prop>& out,std::size_t& budget) {
    if (v.original_title_blake3!=replay_editor::camera::title_hash) return false;
    auto m=v.prop_memory;
    Address pool{},storage{},flags{};
    std::uint32_t stride{},count{},mask{};
    if (!copy(m,v.title_base,0xabbe2e8,&pool,8) || !copy(m,pool,0,&storage,8) ||
        !copy(m,pool,8,&stride,4) || stride!=0x110 || !copy(m,pool,12,&count,4) ||
        count>0x20000 || !copy(m,pool,0x28,&flags,8) || !copy(m,pool,0x30,&mask,4) ||
        mask!=0x1ffff || !storage || !flags) return false;
    std::vector<std::uint32_t> slots(count);
    if (count && !copy(m,flags,0,slots.data(),count*4)) return false;
    bool occupied = false;
    for (std::uint32_t i=0;i<count;++i) {
        if ((slots[i]&mask)!=mask) continue;
        occupied = true;
        std::uint8_t raw[64];
        if (!copy(m,storage,Address(i)*stride+0x40,raw,sizeof(raw))) continue;
        Prop p{};
        p.handle=i|(slots[i]&0x07fe0000);
        for (unsigned row=0;row<3;++row) std::memcpy(p.transform.axes[row].data(),raw+16*row,12);
        std::memcpy(p.transform.position.data(),raw+48,12);
        std::int16_t sectors[2];
        std::memcpy(sectors,raw+60,4);
        for (unsigned axis=0;axis<2;++axis) p.transform.position[axis]+=32.f*sectors[axis];
        const auto finite = [](const auto& xyz) {
            return std::all_of(xyz.begin(), xyz.end(), [](float f) { return std::isfinite(f); });
        };
        if (!finite(p.transform.position) ||
            !std::all_of(p.transform.axes.begin(), p.transform.axes.end(), finite)) continue;
        if (!consume(budget,52)) return false;
        out.push_back(p);
    }
    return !occupied || !out.empty();
}
constexpr vehicles::Part parts[]={
    vehicles::Part::wheel_lf,vehicles::Part::wheel_rf,vehicles::Part::wheel_lr,vehicles::Part::wheel_rr,
    vehicles::Part::door_dside_f,vehicles::Part::door_pside_f,vehicles::Part::door_dside_r,vehicles::Part::door_pside_r,
    vehicles::Part::headlight_l,vehicles::Part::headlight_r,vehicles::Part::taillight_l,vehicles::Part::taillight_r
};
bool gather(const SnapshotView& v, Frame& frame, std::size_t budget) {
    frame.generation=v.generation;
    if (v.world) frame.world=v.world->capture(v.confirmed_local);
    auto viewport=v.viewport;
    if (!viewport && v.camera_memory && v.camera_tls_flags)
        viewport=replay_editor::camera::read_viewport(v.original_title_blake3,*v.camera_tls_flags,
                                                       v.context,v.camera_memory);
    if (viewport) frame.camera=replay_editor::camera::decode(*viewport);
    if (v.prop_memory.copy) {
        auto remaining = budget;
        if (read_props(v, frame.props.emplace(), remaining)) budget = remaining;
        else frame.props.reset();
    }
    if (!v.characters) return true;
    if (!std::is_sorted(v.bone_indices.begin(),v.bone_indices.end()) ||
        std::adjacent_find(v.bone_indices.begin(),v.bone_indices.end())!=v.bone_indices.end()) return false;
    std::vector<peds::Ped> peds;
    if (!v.characters->capture(peds) || peds.size()>budget/57) return false;
    auto& characters=frame.characters.emplace();
    if (v.vehicles && v.vehicle_handle) frame.vehicles.emplace();
    std::unordered_map<std::uint32_t,Address> seen;
    for (const auto& ped:peds) {
        if (!consume(budget,57)) return false;
        Character c;
        c.handle=ped.handle;
        c.transform={ped.axes,ped.position};
        std::uint32_t outfit{};
        if (v.characters->equipped_clothing_id(ped,outfit)) c.outfit=outfit;
        for (auto index:v.bone_indices) {
            peds::BoneMatrix matrix{};
            if (!v.characters->cached_bone(ped,index,matrix)) continue;
            if (!consume(budget,50)) return false;
            c.bones.push_back({index,matrix.rows});
        }
        characters.push_back(std::move(c));
        if (!frame.vehicles) continue;
        Address address{};
        auto result=v.vehicles->occupied_vehicle(ped.address,address);
        if (result==vehicles::Result::absent) continue;
        Vehicle vehicle;
        if (result!=vehicles::Result::sampled || !v.vehicle_handle(v.context,address,vehicle.handle)) {
            frame.vehicles.reset();
            continue;
        }
        auto entry=seen.emplace(vehicle.handle,address);
        if (!entry.second) {
            if (entry.first->second!=address) return false;
            continue;
        }
        if (v.vehicles->pose(address,vehicle.transform)!=vehicles::Result::sampled) {
            frame.vehicles.reset();
            continue;
        }
        if (!consume(budget,57)) return false;
        std::uint8_t lights{};
        if (v.vehicles->lights_record_byte(address,lights)==vehicles::Result::sampled) vehicle.lights=lights;
        for (auto part:parts) {
            vehicles::PartPose pose{};
            if (v.vehicles->cached_part_pose(address,part,pose)!=vehicles::Result::sampled) continue;
            if (!consume(budget,44)) return false;
            vehicle.parts.push_back({part,pose});
        }
        frame.vehicles->push_back(std::move(vehicle));
    }
    return true;
}
}
bool ReaderTrackSource::capture(std::uint8_t* dst,std::size_t capacity,std::size_t& used) try {
    used=0;
    if (!dst || !view_.confirmed_local || !view_.generation) return false;
    Frame frame;
    if (!gather(view_,frame,capacity)) return false;
    if (!frame.characters && !frame.vehicles && !frame.props &&
        !frame.world.clock && !frame.world.weather && !frame.camera) return false;
    return encode(frame,dst,capacity,used);
} catch (const std::bad_alloc&) {
    used=0;
    return false;
}
} // namespace replay::tracks
