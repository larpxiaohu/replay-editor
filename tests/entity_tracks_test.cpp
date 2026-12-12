// SPDX-License-Identifier: GPL-3.0-only
#include "replay/reader_track_source.hpp"
#include "replay/clip_format.hpp"
#include "replay/snapshot_file_sink.hpp"
#include <cassert>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>

using namespace replay;
using namespace replay::tracks;
namespace {
struct Snapshot {
    std::map<std::uint64_t,std::vector<std::uint8_t>> data;
    unsigned reads{};
    template<class T> void put(std::uint64_t at,const T& item) {
        auto& bytes=data[at];
        bytes.resize(sizeof(item));
        std::memcpy(bytes.data(),&item,sizeof(item));
    }
    static bool copy(void* context,std::uint64_t at,void* dst,std::size_t size) {
        auto& self=*static_cast<Snapshot*>(context);
        ++self.reads;
        auto it=self.data.find(at);
        if (it==self.data.end() || it->second.size()!=size) return false;
        std::memcpy(dst,it->second.data(),size);
        return true;
    }
};
void codec() {
    Frame f{};
    f.generation=9;
    auto& c=f.characters.emplace().emplace_back();
    c.handle=0x60001; c.transform.position={-10,20,30}; c.outfit=0;
    auto& bone=c.bones.emplace_back();
    bone.index=1234; bone.rows[3]={4,5,6};
    auto& v=f.vehicles.emplace().emplace_back();
    v.handle=0x60002; v.lights=std::uint8_t{0xf0};
    auto& part=v.parts.emplace_back();
    part.id=vehicles::Part::wheel_lf; part.pose.rotation={0,0,0,1};
    part.pose.translation={-1,0,3}; part.pose.scale={1,2,3};
    f.world.clock=world::Clock{2,3,4,2026,12,34,56,789};
    f.world.weather=world::Weather{3,1,-1,4,7,true};
    f.props.emplace();
    std::uint8_t buffer[4096];
    std::size_t n;
    assert(encode(f,buffer,sizeof(buffer),n));
    Frame r;
    assert(decode(buffer,n,r));
    assert(r.generation==9 && !r.camera && r.props && r.props->empty());
    const auto& rc=r.characters->at(0);
    assert(rc.handle==c.handle && rc.transform.position==c.transform.position && rc.outfit==0u);
    assert(rc.bones.at(0).index==bone.index && rc.bones.at(0).rows==bone.rows);
    const auto& rv=r.vehicles->at(0);
    assert(rv.handle==v.handle && rv.lights==0xf0 && rv.parts.at(0).id==part.id &&
           rv.parts.at(0).pose.scale==part.pose.scale && rv.parts.at(0).pose.translation==part.pose.translation);
    assert(r.world.clock->millisecond==789 && r.world.weather->forced_type==-1 && r.world.weather->frozen);
    assert(!decode(buffer,n-1,r) && r.generation==9);
    // First subtrack starts at 14. Corrupt its character count.
    // An unfamiliar channel can be skipped, even with a nonempty payload.
    std::vector<std::uint8_t> future(buffer,buffer+n);
    future.insert(future.end(),{'N','E','X','T',2,0,1,0,0,0,99});
    assert(decode(future.data(),future.size(),r) && r.characters->size()==1);
    // A second known collection in a single frame is ambiguous.
    future.insert(future.end(),{'P','E','D','S',1,0,4,0,0,0,0,0,0,0});
    assert(!decode(future.data(),future.size(),r) && r.characters->size()==1);
    const auto saved=buffer[24]; buffer[24]=255;
    assert(!decode(buffer,n,r) && r.characters->size()==1);
    buffer[24]=saved;
    std::size_t written=1;
    assert(!encode(f,buffer,n-1,written) && !written);
    c.transform.position[0]=std::numeric_limits<float>::infinity();
    assert(!encode(f,buffer,sizeof(buffer),written) && !written);
}
void record(const std::filesystem::path& destination) {
    Snapshot snapshot;
    constexpr std::uint64_t base=0x1000000, pool=0x2000, storage=0x3000, slots=0x4000;
    snapshot.put(base+0xabbe2e8,pool); snapshot.put(pool,storage);
    snapshot.put(pool+8,0x110u); snapshot.put(pool+12,2u);
    snapshot.put(pool+0x28,slots); snapshot.put(pool+0x30,0x1ffffu);
    snapshot.put(slots,std::array<std::uint32_t,2>{0,0x7ffff});
    std::array<float,16> transform{1,0,0,0,0,1,0,0,0,0,1,0,5,6,7,0};
    std::int16_t sectors[]={-1,2};
    std::memcpy(&transform[15],sectors,4);
    snapshot.put(storage+0x110+0x40,transform);
    SnapshotView view{};
    view.generation=10; view.original_title_blake3=replay_editor::camera::title_hash;
    view.prop_memory={&snapshot,Snapshot::copy}; view.title_base=base;
    auto& viewport=view.viewport.emplace();
    viewport.matrix[0][0]=viewport.matrix[1][1]=viewport.matrix[2][2]=1;
    viewport.planes_fov_aspect[0]=0.1f; viewport.planes_fov_aspect[1]=100;
    viewport.planes_fov_aspect[2]=75; viewport.planes_fov_aspect[3]=1.5f;
    ReaderTrackSource source(view);
    std::uint8_t bytes[4096]; std::size_t n=7;
    assert(!source.capture(bytes,sizeof(bytes),n) && !n && !snapshot.reads);
    view.confirmed_local=true;
    Recorder recorder(16384,4096,[]{return std::uint64_t(1);});
    assert(recorder.tick(100000,source)==RecordResult::ok);
    view.viewport->matrix[3][0]=12;
    assert(recorder.tick(140000,source)==RecordResult::ok);
    auto sink=make_snapshot_file_sink(destination);
    assert(recorder.save_recent(140000,*sink)==RecordResult::ok);
    format::Clip clip; std::string error;
    assert(format::load(destination,clip,error) && clip.tracks.size()==1);
    const auto& track=clip.tracks.front();
    assert(track.tag==format::fourcc('S','N','A','P') && track.version==1);
    std::size_t offset=0;
    for (int i=0;i<2;++i) {
        std::uint64_t timestamp; std::uint32_t size;
        assert(offset+12<=track.payload.size());
        std::memcpy(&timestamp,track.payload.data()+offset,8);
        std::memcpy(&size,track.payload.data()+offset+8,4);
        assert(timestamp==std::uint64_t(40000*i) && size<=track.payload.size()-offset-12);
        Frame f;
        assert(decode(track.payload.data()+offset+12,size,f));
        assert(!f.characters && !f.vehicles && f.generation==10 && f.camera &&
               f.camera->position[0]==12*i && f.camera->vertical_fov_degrees==75);
        auto& p=f.props->at(0);
        assert(p.handle==0x60001 && p.transform.position[0]==-27 && p.transform.position[1]==70);
        offset+=12+size;
    }
    assert(offset==track.payload.size());
    assert(recorder.toggle_manual(make_snapshot_file_sink(destination))==RecordResult::ok);
    assert(recorder.tick(180000,source)==RecordResult::ok);
    assert(recorder.toggle_manual()==RecordResult::ok);
    assert(format::load(destination,clip,error) && clip.tracks.size()==1);
    const auto& manual=clip.tracks[0].payload;
    assert(manual.size()>12);
    Frame manual_frame;
    assert(decode(manual.data()+12,manual.size()-12,manual_frame));
    assert(manual_frame.props->at(0).handle==0x60001 && manual_frame.camera->position[0]==12);
    snapshot.put(slots,std::array<std::uint32_t,2>{0x1ffff,0x7ffff});
    Frame partial;
    assert(source.capture(bytes,sizeof(bytes),n) && decode(bytes,n,partial));
    assert(partial.camera && partial.props && partial.props->size()==1 &&
           partial.props->front().handle==0x60001);
    snapshot.data.erase(storage+0x110+0x40);
    assert(source.capture(bytes,sizeof(bytes),n) && decode(bytes,n,partial));
    assert(partial.camera && !partial.props);
    snapshot.put(slots,std::array<std::uint32_t,2>{0,0});
    assert(source.capture(bytes,sizeof(bytes),n) && decode(bytes,n,partial));
    assert(partial.camera && partial.props && partial.props->empty());
    snapshot.data.erase(base+0xabbe2e8);
    assert(source.capture(bytes,sizeof(bytes),n) && decode(bytes,n,partial));
    assert(partial.camera && partial.camera->position[0]==12 && !partial.props);
    view.viewport.reset();
    assert(!source.capture(bytes,sizeof(bytes),n) && !n);
}
}
int main(int argc,char** argv) {
    assert(argc==2);
    codec();
    record(argv[1]);
}
