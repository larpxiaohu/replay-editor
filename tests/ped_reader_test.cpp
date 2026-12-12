// SPDX-License-Identifier: GPL-3.0-only
// Standalone offline exercise. Pass the cached title PE file as the only argument.
#include "replay/ped_reader.hpp"
#include <cassert>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>
using namespace replay::peds;

namespace {
constexpr Address base = 0x180000000ull;
constexpr Address root = base + 0xabb6918;
constexpr Address pool = 0x400000, storage = 0x500000, flags = 0x600000;
// Four 12-byte .pdata entries from the recorded dump identified in ped-capture.md.
struct RuntimeEntry { Address rva; std::array<unsigned char, 12> bytes; };
constexpr RuntimeEntry recorded_entries[] = {
    {0xabd0ecc, {0xc0, 0x7d, 0x04, 0x00, 0x61, 0x7e, 0x04, 0x00, 0xe4, 0x0c, 0x7a, 0x06}},
    {0xabd1748, {0xe0, 0x5a, 0x05, 0x00, 0x22, 0x5b, 0x05, 0x00, 0x0c, 0x10, 0x7a, 0x06}},
    {0xacfbee8, {0x50, 0xfe, 0x62, 0x02, 0x6c, 0x01, 0x63, 0x02, 0x64, 0x0d, 0x7a, 0x06}},
    {0xae7cf8c, {0x70, 0x0a, 0xec, 0x04, 0xf2, 0x0b, 0xec, 0x04, 0x78, 0xb4, 0x7a, 0x06}},
};
struct Fixture {
    std::ifstream image;
    std::map<Address, std::vector<unsigned char>> regions;
    bool corrupt = false;
    template<class T> void put(Address where, const T& value) {
        auto entry = std::prev(regions.upper_bound(where));
        auto offset = where - entry->first;
        assert(offset + sizeof value <= entry->second.size());
        std::memcpy(entry->second.data() + offset, &value, sizeof value);
    }
    static bool copy(void* ctx, Address where, void* dst, std::size_t size) {
        auto& f = *static_cast<Fixture*>(ctx);
        if (where >= base + 0x1000 && where < base + 0x67e2000) {
            auto rva = where - base;
            f.image.seekg(rva - (rva < 0x5f41000 ? 0xc00 : 0x1200));
            if (!f.image.read(static_cast<char*>(dst), size)) return false;
            if (f.corrupt && rva == 0x282e300) static_cast<unsigned char*>(dst)[0] ^= 1;
            return true;
        }
        auto entry = f.regions.upper_bound(where);
        if (entry == f.regions.begin()) return false;
        --entry;
        auto offset = where - entry->first;
        if (offset > entry->second.size() || size > entry->second.size() - offset) return false;
        std::memcpy(dst, entry->second.data() + offset, size);
        return true;
    }
};
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    Fixture f{};
    f.image.open(argv[1], std::ios::binary);
    assert(f.image);
    for (const auto& entry : recorded_entries) {
        // Compare the loaded capture with the same .pdata entry in the cached PE.
        std::array<unsigned char, 12> disk{};
        f.image.seekg(0x6e03a00 + (entry.rva - 0xabcf000));
        assert(f.image.read(reinterpret_cast<char*>(disk.data()), disk.size()));
        assert(disk == entry.bytes);
        f.regions[base + entry.rva] = {entry.bytes.begin(), entry.bytes.end()};
    }
    Reader reader;
    assert(reader.bind({&f, Fixture::copy}, base));
    f.regions[root].resize(8);
    f.regions[pool].resize(0x34);
    f.regions[storage].resize(0x400);
    f.regions[flags].resize(8);
    f.put(root, pool);
    f.put(pool, storage);
    f.put(pool+8, 0x100u);
    f.put(pool+12, 2u);
    f.put(pool+16, 1u);
    f.put(pool+0x28, flags);
    f.put(pool+0x30, 0x1ffffu);
    f.put(flags+4, 0x7ffffu);
    const Address ped = storage+0x100;
    f.put(ped+0x40, 1.f); f.put(ped+0x54, 1.f); f.put(ped+0x68, 1.f);
    f.put(ped+0x70, 1.f); f.put(ped+0x74, 2.f); f.put(ped+0x78, 3.f);
    f.put(ped+0x7c, std::int16_t(-2)); f.put(ped+0x7e, std::int16_t(4));
    std::vector<Ped> frame;
    assert(reader.capture(frame) && frame.size()==1 && frame[0].address==ped);
    assert(frame[0].handle==0x60001 && frame[0].position[0]==-63.f);
    assert(frame[0].position[1]==130.f && frame[0].position[2]==3.f);
    assert(frame[0].axes[0][0]==1.f && frame[0].axes[2][2]==1.f);

    constexpr Address holder=0x700000, pose=0x800000, buffer=0x900000;
    f.regions[holder].resize(0x20); f.regions[pose].resize(0x200); f.regions[buffer].resize(0x100);
    f.put(ped+0xf0,holder); f.put(holder+0x10,pose); f.put(pose,buffer);
    f.put(pose+0x1d4,2); f.put(pose+0x1d8,1);
    f.put(buffer+144,std::int16_t(-1)); f.put(buffer+146,std::int16_t(0));
    f.put(buffer+96+12,1.f); f.put(buffer+96+16,42.f);
    f.put(buffer+96+32,2.f); f.put(buffer+96+36,3.f); f.put(buffer+96+40,4.f);
    BoneMatrix matrix{};
    assert(reader.cached_bone(frame[0],1,matrix) && matrix.rows[3][0]==42.f);
    assert(matrix.rows[0][0]==2.f && matrix.rows[1][1]==3.f && matrix.rows[2][2]==4.f);
    assert(!reader.cached_bone(frame[0],0,matrix) && !reader.cached_bone(frame[0],2,matrix));

    constexpr Address descriptor=0xa00000;
    f.regions[descriptor].resize(0x70);
    constexpr Address visual=0xb00000, skeletons=0xc00000;
    f.regions[visual].resize(0x48); f.regions[skeletons].resize(0x20);
    f.regions[holder].resize(0x88);
    f.put(ped+0xd8,holder); f.put(holder+0x80,visual); f.put(visual+0x40,skeletons);
    f.put(skeletons+0x14,1u); f.put(skeletons+0x18,descriptor);
    f.put(descriptor+0x6c,std::uint16_t(1)); f.put(descriptor+0x28,buffer+96);
    BoneDefinition def{};
    assert(reader.bone_definition(frame[0],0,0,def) && def.translation[0]==42.f);
    assert(!reader.bone_definition(frame[0],0,1,def));
    constexpr Address label = 0xd00000;
    f.put(buffer+96+0x30,label);
    f.regions[label] = {'H','e','a','d',0};
    std::string name;
    assert(reader.bone_name(frame[0],0,0,name) && name=="Head");
    f.regions[label].pop_back();
    assert(!reader.bone_name(frame[0],0,0,name) && name=="Head");
    f.regions[label].resize(256,'x');
    assert(!reader.bone_name(frame[0],0,0,name));
    assert(!reader.bone_name(frame[0],1,0,name));
    std::uint32_t id{};
    assert(!reader.clothing_id(holder,id));
    f.put(descriptor,base+0x6203840); f.put(descriptor+0x6c,1234u);
    assert(reader.clothing_id(descriptor,id) && id==1234u);
    constexpr Address lookup = 0xd00000, tables = 0xe00000, components = 0xf00000;
    constexpr Address override_record = 0x1000000;
    f.regions[base+0xabbeecc].resize(0x24);
    f.regions[lookup].resize(0x200);
    f.regions[tables].resize(0x130);
    f.regions[components].resize(0x400);
    f.regions[override_record].resize(0x10);
    f.put(ped+0x9c, 0x460003u); // Distinct from the ped pool handle.
    f.put(base+0xabbeecc, 0x20u);
    f.put(base+0xabbeed8, lookup);
    f.put(base+0xabbeee8, tables);
    constexpr Address cell = lookup + 2*(3*0x20 + 0x12);
    f.put(cell, std::uint16_t(1));
    f.put(tables+0x120, components);
    f.put(tables+0x128, Address(0x200));
    f.put(components+0x240, 55u);
    assert(reader.equipped_clothing_id(frame[0],id) && id==55);
    f.put(components+0x250, override_record);
    assert(reader.equipped_clothing_id(frame[0],id) && id==55);
    f.put(override_record+0xc, 81u);
    assert(reader.equipped_clothing_id(frame[0],id) && id==81);
    f.put(components+0x250, Address(0x1100000));
    assert(!reader.equipped_clothing_id(frame[0],id) && id==81);
    f.put(components+0x250, Address(0));
    f.put(cell, std::uint16_t(0xffff));
    assert(!reader.equipped_clothing_id(frame[0],id));
    f.put(cell, std::uint16_t(1));
    f.put(tables+0x128, UINT64_MAX);
    assert(!reader.equipped_clothing_id(frame[0],id));
    f.put(tables+0x128, Address(0x200));
    f.put(ped+0x9c, 0x20003u);
    assert(!reader.equipped_clothing_id(frame[0],id));
    f.regions[base+0xab56a2c].resize(4+192*4);
    f.put(base+0xab56a2c,192u); f.put(base+0xab56a30+4*191,0x12345678u);
    assert(reader.dynamic_outfit_id(191,id) && id==0x12345678u);
    assert(!reader.dynamic_outfit_id(192,id));
    assert(!reader.dynamic_outfit_id(0,id) && id==0x12345678u);
    f.put(pool+16,2u);
    assert(!reader.capture(frame) && frame.empty());
    f.put(pool+16,0u); f.put(flags+4,0x00080000u);
    assert(reader.capture(frame) && frame.empty());
    for (const auto& entry : recorded_entries) {
        auto& bytes = f.regions.at(base + entry.rva);
        bytes.back() ^= 1;
        assert(!reader.bind({&f,Fixture::copy},base) && !reader.capture(frame));
        bytes.back() ^= 1;
        assert(reader.bind({&f,Fixture::copy},base));
    }
    f.corrupt=true;
    assert(!reader.bind({&f,Fixture::copy},base) && !reader.capture(frame));
}
