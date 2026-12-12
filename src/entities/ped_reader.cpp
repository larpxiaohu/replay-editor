// SPDX-License-Identifier: GPL-3.0-only
#include "replay/ped_reader.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace replay::peds {
namespace {
bool copy(Memory mem, Address base, Address offset, void* dest, std::size_t size) {
    constexpr auto limit = std::numeric_limits<Address>::max();
    return mem.copy && base && offset <= limit - base && size <= limit - base - offset
        && mem.copy(mem.context, base + offset, dest, size);
}

struct Signature { unsigned rva, size, hash; };
constexpr Signature signatures[] = {
    // Recorded x64 runtime function entries for the skeleton and appearance paths.
    {0xabd0ecc, 12, 0xe851d235},
    {0xabd1748, 12, 0x199987d8},
    {0xacfbee8, 12, 0xac931682},
    {0xae7cf8c, 12, 0xbf7feb30},
    {0x5028560, 8, 0x25a6ec6c},
    {0x282e388, 32, 0x524fbd19},
    {0x4e2abe4, 63, 0x9b2cd552},
    {0x47acad6, 38, 0xeb1b4497},
    {0xfb6647, 45, 0xf6d2c80e},
    {0xfb698f, 14, 0x36d463c6},
    {0x1d811e6, 38, 0xdc5b0f18},
    {0x16cbec1, 9, 0x4dbdffa2},
    {0x16cbef0, 11, 0xd159dca4},
    {0x14cb, 56, 0xa0132a29}, {0x282e230, 64, 0x5c562abb},
    {0x282e300, 58, 0x9db1d7b3}, {0x40656, 12, 0x3b2ab0bd},
    {0x4e7d40f, 71, 0x171cc786}, {0x6159c90, 16, 0xb0c86ca5},
    {0x47e31, 48, 0xa65ad523}, {0x55ae0, 66, 0x09c466f7},
    {0x4e2af63, 46, 0x19b8f991}, {0x4e258d0, 17, 0xef8082e6},
    {0x4e25a00, 13, 0x7a6f3ba7}, {0x179bca6, 39, 0x49bb99d0},
    {0x4ec0a93, 86, 0x04c5006c}, {0x4ec0b7c, 43, 0x56a512ca},
    {0x2633007, 13, 0xd09d0929}, {0x2633052, 22, 0xea8d4bc0},
    {0x4e59150, 75, 0x78c42e78}, {0xb4aec0, 18, 0xa7e51254},
    {0x2630144, 19, 0x6dc5abe1}, {0x262fe50, 40, 0xbb59742f}
};
struct Pool {
    Address storage;
    std::uint32_t stride, capacity, used, padding;
    Address allocator, free_head, flags;
    std::uint32_t active_mask;
};
static_assert(offsetof(Pool, active_mask) == 0x30);
struct Transform {
    float axes[3][4], position[3];
    std::int16_t sectors[2];
};
static_assert(sizeof(Transform) == 64);
template<class T> bool finite(const T& values) {
    return std::all_of(values.begin(), values.end(), [](float x) { return std::isfinite(x); });
}
}

bool Reader::bind(Memory memory, Address base) {
    base_ = 0;
    memory_ = {};
    std::array<unsigned char, 96> bytes{};
    for (const auto& signature : signatures) {
        if (!copy(memory, base, signature.rva, bytes.data(), signature.size)) return false;
        std::uint32_t hash = 2166136261u;
        for (unsigned i = 0; i < signature.size; ++i) hash = (hash ^ bytes[i]) * 16777619u;
        if (hash != signature.hash) return false;
    }
    memory_ = memory;
    base_ = base;
    return true;
}

bool Reader::capture(std::vector<Ped>& output) const {
    output.clear();
    Address pool_address{};
    Pool pool{};
    if (!copy(memory_, base_, 0xabb6918, &pool_address, sizeof pool_address) ||
        !copy(memory_, pool_address, 0, &pool, 0x34) ||
        pool.capacity > 0x1fffe || pool.used > pool.capacity || pool.active_mask != 0x1ffff ||
        pool.stride != 0x100 || !pool.storage || !pool.flags) return false;

    std::vector<std::uint32_t> flags(pool.capacity);
    if (!flags.empty() && !copy(memory_, pool.flags, 0, flags.data(), flags.size() * 4)) return false;
    std::vector<Ped> frame;
    frame.reserve(pool.used);
    for (unsigned index = 0; index < flags.size(); ++index) {
        const auto flag = flags[index];
        if ((flag & pool.active_mask) != pool.active_mask) continue;
        const Address offset = Address(index) * pool.stride;
        Transform transform{};
        if (offset > UINT32_MAX || !copy(memory_, pool.storage, offset + 0x40, &transform, sizeof transform))
            return false;
        Ped ped{};
        ped.handle = index | (flag & 0x07fe0000u);
        ped.address = pool.storage + offset;
        for (unsigned row = 0; row < 3; ++row) {
            std::copy_n(transform.axes[row], 3, ped.axes[row].begin());
            if (!finite(ped.axes[row])) return false;
        }
        std::copy_n(transform.position, 3, ped.position.begin());
        for (unsigned i = 0; i < 2; ++i) ped.position[i] += 32.f * transform.sectors[i];
        if (!finite(ped.position)) return false;
        frame.push_back(ped);
    }
    if (frame.size() != pool.used) return false;
    output.swap(frame);
    return true;
}

bool Reader::cached_bone(const Ped& ped, unsigned index, BoneMatrix& output) const {
    Address holder{}, pose{}, buffer{};
    struct { std::int32_t total, mapped; } counts{};
    if (!copy(memory_, ped.address, 0xf0, &holder, sizeof holder) ||
        !copy(memory_, holder, 0x10, &pose, sizeof pose) ||
        !copy(memory_, pose, 0x1d4, &counts, sizeof counts) ||
        counts.total <= 0 || counts.total > 65535 || index >= unsigned(counts.total) ||
        counts.mapped <= 0 || counts.mapped > counts.total ||
        !copy(memory_, pose, 0, &buffer, sizeof buffer)) return false;

    std::int16_t mapped_index{};
    const Address map = 96ull * counts.mapped + 0x30;
    if (!copy(memory_, buffer, map + index * 2u, &mapped_index, sizeof mapped_index) ||
        mapped_index < 0 || mapped_index >= counts.mapped) return false;

    struct { float rotation[4], translation[4], scale[4]; } transform{};
    const Address entry = 48ull * (counts.mapped + 1 + mapped_index);
    if (!copy(memory_, buffer, entry, &transform, sizeof transform)) return false;
    const auto [x, y, z, w] = transform.rotation;
    BoneMatrix bone{};
    bone.rows[0] = {1 - 2*(y*y + z*z), 2*(x*y + z*w), 2*(x*z - y*w)};
    bone.rows[1] = {2*(x*y - z*w), 1 - 2*(x*x + z*z), 2*(y*z + x*w)};
    bone.rows[2] = {2*(x*z + y*w), 2*(y*z - x*w), 1 - 2*(x*x + y*y)};
    for (unsigned row = 0; row < 3; ++row)
        for (auto& component : bone.rows[row]) component *= transform.scale[row];
    std::copy_n(transform.translation, 3, bone.rows[3].begin());
    for (const auto& row : bone.rows) if (!finite(row)) return false;
    output = bone;
    return true;
}

bool Reader::clothing_id(Address record, std::uint32_t& id) const {
    std::uint32_t value{};
    Address vtable{};
    if (!copy(memory_, record, 0, &vtable, sizeof vtable) ||
        vtable < base_ || vtable - base_ != 0x6203840 ||
        !copy(memory_, record, 0x6c, &value, sizeof value) || !value) return false;
    id = value;
    return true;
}

bool Reader::equipped_clothing_id(const Ped& ped, std::uint32_t& id) const {
    std::uint32_t key{}, columns{};
    Address lookup{}, descriptors{};
    constexpr unsigned column = 0x12;
    if (!base_ || !copy(memory_, ped.address, 0x9c, &key, sizeof key) ||
        (key & 0x3e0000) != 0x60000 ||
        !copy(memory_, base_, 0xabbeecc, &columns, sizeof columns) || columns <= column ||
        !copy(memory_, base_, 0xabbeed8, &lookup, sizeof lookup) ||
        !copy(memory_, base_, 0xabbeee8, &descriptors, sizeof descriptors)) return false;

    const Address cell = Address(key & 0x1ffff) * columns + column;
    std::uint16_t index{};
    Address storage{}, stride{};
    if (cell > UINT32_MAX || !copy(memory_, lookup, cell * 2, &index, sizeof index) ||
        index == 0xffff || !copy(memory_, descriptors, 0x120, &storage, sizeof storage) ||
        !storage || !copy(memory_, descriptors, 0x128, &stride, sizeof stride) ||
        stride < 0x58 || (index && stride > (UINT64_MAX - storage) / index)) return false;

    const Address component = storage + index * stride;
    Address override_record{};
    std::uint32_t effective{};
    if (!copy(memory_, component, 0x50, &override_record, sizeof override_record)) return false;
    if (override_record && !copy(memory_, override_record, 0xc, &effective, sizeof effective)) return false;
    if (!effective && !copy(memory_, component, 0x40, &effective, sizeof effective)) return false;
    if (!effective) return false;
    id = effective;
    return true;
}

bool Reader::dynamic_outfit_id(unsigned index, std::uint32_t& id) const {
    std::uint32_t count{}, value{};
    if (!copy(memory_, base_, 0xab56a2c, &count, sizeof count) ||
        count != 192 || index >= count ||
        !copy(memory_, base_, 0xab56a30 + index * 4u, &value, sizeof value) || !value) return false;
    id = value;
    return true;
}

bool Reader::bone_record(const Ped& ped, unsigned component, unsigned index, Address& address) const {
    Address holder{}, visual{}, skeletons{}, descriptor{};
    std::uint32_t components{};
    if (!copy(memory_, ped.address, 0xd8, &holder, sizeof holder) ||
        !copy(memory_, holder, 0x80, &visual, sizeof visual) ||
        !copy(memory_, visual, 0x40, &skeletons, sizeof skeletons) ||
        !copy(memory_, skeletons, 0x14, &components, sizeof components) ||
        components > 64 || component >= components ||
        !copy(memory_, skeletons, 0x18 + component * 8u, &descriptor, sizeof descriptor)) return false;
    std::uint16_t count{};
    Address records{};
    if (!copy(memory_, descriptor, 0x6c, &count, sizeof count) || index >= count ||
        !copy(memory_, descriptor, 0x28, &records, sizeof records) || !records) return false;
    const Address offset = Address(index) * 0x50;
    if (offset > std::numeric_limits<Address>::max() - records) return false;
    address = records + offset;
    return true;
}

bool Reader::bone_name(const Ped& ped, unsigned component, unsigned index, std::string& output) const {
    Address record{}, label{};
    if (!bone_record(ped, component, index, record) ||
        !copy(memory_, record, 0x30, &label, sizeof label)) return false;
    std::string name;
    for (unsigned i = 0; i < 256; ++i) {
        char c{};
        if (!copy(memory_, label, i, &c, 1)) return false;
        if (c == 0) {
            if (name.empty()) return false;
            output.swap(name);
            return true;
        }
        name.push_back(c);
    }
    return false;
}

bool Reader::bone_definition(const Ped& ped, unsigned component, unsigned index, BoneDefinition& output) const {
    Address record{};
    BoneDefinition bone{};
    if (!bone_record(ped, component, index, record) ||
        !copy(memory_, record, 0, bone.rotation.data(), 16) ||
        !copy(memory_, record, 0x10, bone.translation.data(), 12) ||
        !finite(bone.rotation) || !finite(bone.translation)) return false;
    output = bone;
    return true;
}
}
