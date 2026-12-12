// SPDX-License-Identifier: GPL-3.0-only
// Manual offline test. Pass the documented title PE as the only argument.
#include "replay/vehicle_reader.hpp"
#include <cassert>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>
using namespace replay::vehicles;
constexpr Address image = 0x140000000;
struct Fixture {
    std::ifstream file;
    std::map<Address, unsigned char> memory;
    template<class T> void put(Address a, T value) {
        auto p = reinterpret_cast<unsigned char*>(&value);
        for(size_t i=0;i<sizeof(T);++i) memory[a+i]=p[i];
    }
    static bool copy(void* ctx, Address a, void* dst, size_t n) {
        auto& f = *static_cast<Fixture*>(ctx);
        auto out = static_cast<unsigned char*>(dst);
        if (f.memory.count(a)) {
            for(size_t i=0;i<n;++i) {
                auto it = f.memory.find(a+i);
                if(it == f.memory.end()) return false;
                out[i]=it->second;
            }
            return true;
        }
        if (a<image+0x1000 || a>=image+0x67e2000) return false;
        auto r=a-image;
        f.file.seekg(r-(r<0x5f41000 ? 0xc00 : 0x1200));
        return bool(f.file.read(static_cast<char*>(dst),n));
    }
};
int main(int argc,char** argv) {
    assert(argc==2);
    Fixture f{std::ifstream(argv[1], std::ios::binary),{}};
    Reader r;
    assert(r.bind({&f,Fixture::copy},image));
    constexpr Address ped=0x10000, descriptors=0x20000, indices=0x30000, record=0x40000, car=0x50000;
    f.put(ped+0x9c,0x60001u); f.put(image+0xabbeecc,80u);
    f.put(image+0xabbeed8,indices); f.put(image+0xabbeee8,descriptors);
    f.put(indices+(80+0x47)*2,std::uint16_t(1));
    f.put(descriptors+0x470,record-0x900); f.put(descriptors+0x478,Address(0x900));
    f.put(car+0x30,std::uint8_t(2)); f.put(record+0x898,car);
    Address v;
    f.put(record+0x10,0x820u); assert(r.occupied_vehicle(ped,v)==Result::sampled && v==car);
    f.put(record+0x10,0x800u); f.put(record+0x8e8,car); assert(r.occupied_vehicle(ped,v)==Result::sampled && v==car);
    f.put(record+0x10,0u); assert(r.occupied_vehicle(ped,v)==Result::absent && v==0);
    float mat[16]={1,0,0,0,0,1,0,0,0,0,1,0,1,2,3,0};
    for (int i=0;i<16;++i) f.put(car+0x40+i*4,mat[i]);
    f.put(car+0x7c,std::int16_t(-4)); f.put(car+0x7e,std::int16_t(3));
    Pose pose;
    assert(r.pose(car,pose)==Result::sampled && pose.position[0]==-127 && pose.position[1]==98 && pose.position[2]==3 && pose.axes[2][2]==1);
    f.put(car+0x70,NAN); assert(r.pose(car,pose)==Result::unavailable && pose.position[0]==-127);
    constexpr Address vtable=0x61000, holder=0x62000, cache=0x63000, single=0x64000;
    constexpr Address compound=0x65000, records=0x66000, table=0x67000, buffer=0x68000;
    constexpr Address pool=image+0xabbf3b0+2*0x238, layout=0x69000, owner=0x70000;
    f.put(car+0x9c,0x40001u);
    f.put(pool+0x14,7u);
    f.put(pool+0x61,std::uint8_t(0xff));
    f.put(car+0xb0,std::uint8_t(0));
    f.put(car,vtable);
    f.put(vtable+0xa8,image+0x4e258a0);
    f.put(car+0xf0,holder);
    f.put(holder+0x10,cache);
    f.put(cache,buffer);
    f.put(cache+0x14,2);
    f.put(cache+0x18,single);
    f.put(cache+0x20,compound);
    f.put(cache+0x1d4,3);
    f.put(cache+0x1d8,3);
    f.put(single+0x6c,std::uint16_t(1));
    f.put(single+0x1c,0u);
    f.put(single+0x28,records);
    f.put(records+0x1c,Part::headlight_l);
    f.put(compound+0x6c,std::uint16_t(2));
    f.put(compound+0x18,4u);
    f.put(compound+0x1c,2u);
    f.put(compound+0x20,table);
    // Both wheel hashes select bucket one. Put the second at bucket two.
    f.put(table+8,Part::wheel_rf);
    f.put(table+12,1u);
    f.put(table+16,Part::wheel_lf);
    f.put(table+20,0u);
    f.put(table,Address(0xffffffffu));
    f.put(table+24,Address(0xffffffffu));
    for (unsigned i=0;i<3;++i) {
        f.put(buffer+336+2*i,std::int16_t(2-i));
        std::array<float,12> transform{0,0,0,1,float(i),2,3,NAN,1,1,1,NAN};
        f.put(buffer+192+48*i,transform);
    }
    PartPose sample{};
    assert(r.cached_part_pose(car,Part::wheel_lf,sample)==Result::sampled && sample.translation[0]==1);
    assert(r.cached_part_pose(car,Part::headlight_l,sample)==Result::sampled && sample.translation[0]==2);
    // Rebuild the hashed descriptor with the door in its title-defined home bucket.
    f.put(compound+0x1c,3u);
    f.put(table,Part::door_dside_f);
    f.put(table+4,1u);
    assert(r.cached_part_pose(car,Part::door_dside_f,sample)==Result::sampled && sample.translation[0]==0);
    assert(r.cached_part_pose(car,Part::door_pside_f,sample)==Result::absent);
    f.put(records+0x1c,Part::hub_lf);
    assert(r.cached_part_pose(car,Part::hub_lf,sample)==Result::sampled && sample.translation[0]==2);
    f.put(records+0x1c,Part::headlight_l);
    // Rest pose includes a quarter turn about Y. Current is Rz(steer)*Rx(spin)*rest.
    const float half = std::sqrt(0.5f), steer = -0.4f, spin = 2.1f;
    WheelCalibration calibration{{0,half,0,half},{0,0,1},{1,0,0}};
    const float a = std::sin(spin/2)*std::cos(steer/2);
    const float b = std::sin(spin/2)*std::sin(steer/2);
    const float c = std::cos(spin/2)*std::sin(steer/2);
    const float w = std::cos(spin/2)*std::cos(steer/2);
    const std::array<float,4> rotation{half*(a-c),half*(b+w),half*(c+a),half*(w-b)};
    f.put(buffer+240,rotation);
    WheelAngles angles{};
    assert(r.wheel_angles(car,Part::wheel_lf,calibration,angles)==Result::sampled);
    assert(std::abs(angles.steering_radians-steer)<1e-5f && std::abs(angles.spin_phase_radians-spin)<1e-5f);
    f.put(buffer+240,std::array<float,4>{0,0,0,1});
    assert(r.wheel_angles(car,Part::wheel_lf,calibration,angles)==Result::unavailable);
    calibration.neutral_axle = calibration.steering_axis;
    assert(r.wheel_angles(car,Part::wheel_lf,calibration,angles)==Result::unavailable);
    assert(std::abs(angles.spin_phase_radians-spin)<1e-5f);

    constexpr Address door_records=0x80000, door_state=0x81000;
    f.put(car+0xfa,std::uint8_t(2));
    f.put(image+0xabbdfe4,32u);
    f.put(image+0xabbdff0,indices);
    f.put(image+0xabbe000,layout);
    f.put(indices+2*(32+15),std::uint16_t(3));
    f.put(layout+0xf0,owner-3*0x40);
    f.put(layout+0xf8,Address(0x40));
    f.put(owner+0x24,2);
    f.put(owner+0x30,door_records);
    f.put(door_records+8,door_state+0x100);
    f.put(door_state+0x130,12u);
    f.put(door_records+0xc0+8,door_state);
    f.put(door_state+0x30,2u);
    float ratio = -1;
    for (float raw : {-0.3f,0.25f,1.5f}) {
        f.put(door_state+8,raw);
        assert(r.door_open_ratio(car,Part::door_dside_f,ratio)==Result::sampled);
        assert(ratio==(raw<0 ? 0 : raw>1 ? 1 : raw));
    }
    f.put(door_state+8,NAN);
    assert(r.door_open_ratio(car,Part::door_dside_f,ratio)==Result::unavailable && ratio==1);
    f.put(door_state+0x30,0u);
    assert(r.door_open_ratio(car,Part::door_dside_f,ratio)==Result::absent && ratio==1);
    f.put(owner+0x24,257);
    assert(r.door_open_ratio(car,Part::door_dside_f,ratio)==Result::unavailable && ratio==1);
    f.put(buffer+336,std::int16_t(-1));
    assert(r.cached_part_pose(car,Part::headlight_l,sample)==Result::unavailable && sample.translation[0]==2);
    f.put(buffer+192+48+16,NAN);
    assert(r.cached_part_pose(car,Part::wheel_lf,sample)==Result::unavailable);
    f.put(vtable+0xa8,image+1);
    assert(r.cached_part_pose(car,Part::wheel_lf,sample)==Result::unavailable);
    constexpr Address list=0x71000, entry=0x72000;
    f.put(car+0x9c,0x40001u);
    f.put(pool+0x14,7u);
    f.put(pool+0x4d,std::uint8_t(2));
    f.put(pool+0x20,indices);
    f.put(pool+0x30,layout);
    f.put(indices+18,std::uint16_t(3));
    f.put(layout+32,owner-3*0x180);
    f.put(layout+40,Address(0x180));
    f.put(owner+0x15c,1u);
    f.put(owner+0x160,list);
    f.put(list,entry);
    f.put(entry+8,0x9a9f9dd0u);
    f.put(entry+0x18,std::uint8_t(7));
    std::uint8_t lights{};
    assert(r.lights_record_byte(car,lights)==Result::sampled && lights==7);
    constexpr Address visual=0x73000, instance=0x74000, drawable=0x75000;
    f.put(vtable+0xa8,image+0x4e258a0);
    f.put(car+0xf0,Address(0)); // primary path is the only usable cache
    f.put(pool+0x61,std::uint8_t(2));
    f.put(owner+0x18,visual);
    f.put(visual+0x170,instance);
    f.put(instance+0x100,drawable);
    f.put(drawable+0x1a0,cache);
    assert(r.cached_part_pose(car,Part::door_dside_f,sample)==Result::sampled);
    f.put(drawable+0x1a0,Address(0));
    assert(r.cached_part_pose(car,Part::door_dside_f,sample)==Result::unavailable);
    f.put(entry+8,0u);
    assert(r.lights_record_byte(car,lights)==Result::unavailable && lights==7);
    f.put(indices+18,std::uint16_t(0xffff));
    assert(r.lights_record_byte(car,lights)==Result::absent && lights==7);
    std::array<unsigned char,29> signature{};
    assert(Fixture::copy(&f,image+0x51f88f0,signature.data(),signature.size()));
    signature[9] ^= 1;
    f.put(image+0x51f88f0,signature);
    assert(!r.bind({&f,Fixture::copy},image));
    assert(r.door_open_ratio(car,Part::door_dside_f,ratio)==Result::unavailable && ratio==1);
    signature[9] ^= 1;
    f.put(image+0x51f88f0,signature);
    assert(r.bind({&f,Fixture::copy},image));
    f.put(image+0x3c2fb2f,std::uint8_t(0)); assert(!r.bind({&f,Fixture::copy},image));
    assert(r.pose(car,pose)==Result::unavailable);
}
