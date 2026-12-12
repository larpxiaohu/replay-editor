// SPDX-License-Identifier: GPL-3.0-only
#include "replay/vehicle_reader.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace replay::vehicles {
namespace {
bool copy(Memory m, Address base, Address offset, void* dst, std::size_t size) {
    constexpr Address max = std::numeric_limits<Address>::max();
    return m.copy && base && offset <= max - base && size - 1 <= max - base - offset &&
           m.copy(m.context, base + offset, dst, size);
}

template<class T>
bool read(Memory m, Address base, Address offset, T& value) {
    return copy(m, base, offset, &value, sizeof(value));
}

struct Signature { unsigned rva, length, hash; };
constexpr Signature signatures[] = {
    {0x4aac070, 96, 0xd4602c49u},
    {0x4f1bf10, 75, 0xefa76fa7u},
    {0x51f88f0, 29, 0xcdbe74abu},
    {0x165c97, 34, 0x030159b5u},
    {0x4ec0763, 27, 0xbfd3a9dfu},
    {0x4e25990, 101, 0x54275ecf}, {0x4e25940, 70, 0x3944eeea},
    {0x4e258f0, 69, 0x96847168},
    {0x4db7b80, 101, 0xc729332d}, {0x252c30, 50, 0x42de269a},
    {0xe6d2df, 43, 0x66691bfc}, {0x4ec8d42, 26, 0x5de227b8},
    {0x4e258a0, 65, 0x9fe52b3e}, {0x4e25a00, 13, 0x7a6f3ba7},
    {0x746f0, 125, 0x81de7141}, {0x47dc0, 128, 0x792f960a},
    {0x47e40, 33, 0x7c2fa301}, {0x4ec0a93, 74, 0xd6bd2fb4},
    {0x4dd7540, 75, 0xe22f443du},
    {0x4e58980, 33, 0x4f28a212u},
    {0x4e589b0, 33, 0x4eed87a3u},
    {0x9ad487, 15, 0x6b7c6397u},
    {0x3c2fb2f, 15, 0x8131c85eu},
    {0x3501d6, 14, 0x50ddf6b9u},
    {0x4dc3790, 36, 0xb8882da0u},
    {0x6159c90, 16, 0xb0c86ca5u},
    {0x9ad568, 15, 0x6d8f0681u},
};

bool matches(Memory m, Address base, Signature signature) {
    std::array<std::uint8_t, 128> bytes{};
    if (signature.length > bytes.size() ||
        !copy(m, base, signature.rva, bytes.data(), signature.length)) return false;
    std::uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < signature.length; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash == signature.hash;
}
}

bool Reader::bind(Memory memory, Address base) {
    base_ = 0;
    memory_ = {};
    for (auto signature : signatures)
        if (!matches(memory, base, signature)) return false;
    base_ = base;
    memory_ = memory;
    return true;
}

Result Reader::occupied_vehicle(Address ped, Address& vehicle) const {
    vehicle = 0;
    std::uint32_t id, columns;
    Address indices, descriptors;
    if (!read(memory_, ped, 0x9c, id) || (id & 0x3e0000) != 0x60000 ||
        !read(memory_, base_, 0xabbeecc, columns) || columns <= 0x47 ||
        !read(memory_, base_, 0xabbeed8, indices) ||
        !read(memory_, base_, 0xabbeee8, descriptors)) return Result::unavailable;

    Address index = Address(id & 0x1ffff) * columns + 0x47;
    std::uint16_t slot;
    if (index > 0xffffffffu || !read(memory_, indices, index * 2, slot)) return Result::unavailable;
    if (slot == 0xffff) return Result::absent;

    Address records, stride;
    if (!read(memory_, descriptors, 0x470, records) || !records ||
        !read(memory_, descriptors, 0x478, stride) || stride < 0x8f0 ||
        (slot && stride > (std::numeric_limits<Address>::max() - records) / slot))
        return Result::unavailable;
    Address record = records + slot * stride;
    std::uint32_t flags;
    if (!read(memory_, record, 0x10, flags)) return Result::unavailable;
    if (!(flags & 0x820)) return Result::absent;
    Address candidate;
    if (!read(memory_, record, flags & 0x20 ? 0x898 : 0x8e8, candidate))
        return Result::unavailable;
    if (!candidate) return Result::absent;
    std::uint8_t kind;
    if (!read(memory_, candidate, 0x30, kind) || (kind & 0xfeu) != 2) return Result::unavailable;
    vehicle = candidate;
    return Result::sampled;
}

Result Reader::pose(Address vehicle, Pose& output) const {
    struct Raw { float axes[3][4], local[3]; std::int16_t cell[2]; } raw;
    static_assert(sizeof(raw) == 64);
    std::uint8_t kind;
    if (!read(memory_, vehicle, 0x30, kind) || (kind & 0xfeu) != 2 ||
        !read(memory_, vehicle, 0x40, raw)) return Result::unavailable;
    Pose pose{};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            if (!std::isfinite(raw.axes[i][j])) return Result::unavailable;
            pose.axes[i][j] = raw.axes[i][j];
        }
        pose.position[i] = raw.local[i];
        if (i < 2) pose.position[i] += 32.0f * raw.cell[i];
        if (!std::isfinite(pose.position[i])) return Result::unavailable;
    }
    output = pose;
    return Result::sampled;
}
namespace {
Result component_record(Memory memory, Address image, Address vehicle, unsigned component_slot,
                        unsigned minimum_stride, Address& owner) {
    unsigned id;
    std::uint8_t kind;
    if (!read(memory, vehicle, 0x30, kind) || (kind & 0xfe) != 2 ||
        !read(memory, vehicle, 0x9c, id)) return Result::unavailable;
    Address pool_offset = 0xabbf3b0 + 0x238ull * ((id >> 17) & 31);
    unsigned columns;
    std::uint8_t column;
    Address indices, layouts;
    if (!read(memory, image, pool_offset+0x14, columns) ||
        !read(memory, image, pool_offset+component_slot, column)) return Result::unavailable;
    if (!columns || column == 0xff) return Result::absent;
    if (column >= columns || !read(memory, image, pool_offset+0x20, indices) ||
        !read(memory, image, pool_offset+0x30, layouts)) return Result::unavailable;
    Address index = Address(id & 0x1ffff) * columns + column;
    std::uint16_t slot;
    if (index > UINT32_MAX || !read(memory, indices, 2*index, slot)) return Result::unavailable;
    if (slot == 0xffff) return Result::absent;

    Address base, stride;
    if (!read(memory, layouts, 16u*column, base) || !base ||
        !read(memory, layouts, 16u*column+8, stride) || stride < minimum_stride ||
        (slot && stride > (UINT64_MAX-base)/slot)) return Result::unavailable;
    owner = base + stride*slot;
    return Result::sampled;
}

bool active_cache(Memory memory, Address image, Address vehicle, Address& cache) {
    Address record, visual{};
    auto result = component_record(memory, image, vehicle, 0x61, 0x20, record);
    if (result == Result::unavailable) return false;
    if (result == Result::sampled) {
        if (!read(memory, record, 0x18, visual)) return false;
    } else {
        std::uint8_t flags;
        if (!read(memory, vehicle, 0xb0, flags) ||
            ((flags & 0x10) && !read(memory, vehicle, 0x38, visual))) return false;
    }
    cache = 0;
    if (visual) {
        Address instance;
        if (!read(memory, visual, 0x170, instance)) return false;
        if (!instance) {
            if (!read(memory, visual, 0x1a0, cache)) return false;
        } else {
            Address drawable;
            if (!read(memory, instance, 0x100, drawable) ||
                !read(memory, drawable, 0x1a0, cache)) return false;
            if (!cache) {
                Address alternate;
                if (!read(memory, instance, 0x468, alternate) ||
                    (!alternate && !read(memory, instance, 0x4a0, alternate))) return false;
                if (alternate && (!read(memory, alternate, 0x100, drawable) ||
                                  !read(memory, drawable, 0x1a0, cache))) return false;
            }
        }
    }
    if (cache) return true;
    Address holder;
    return read(memory, vehicle, 0xf0, holder) && read(memory, holder, 0x10, cache) && cache;
}

// Look up a named bone in one descriptor, including the single-bone compact layout.
Result named_bone(Memory memory, Address descriptor, std::uint32_t name,
                  unsigned bones, std::uint32_t& index) {
    unsigned used;
    if (!read(memory, descriptor, 0x1c, used)) return Result::unavailable;
    if (!used) {
        if (bones != 1) return Result::absent; // Part hashes exceed any direct index.
        Address records;
        unsigned only_name;
        if (!read(memory, descriptor, 0x28, records) ||
            !read(memory, records, 0x1c, only_name)) return Result::unavailable;
        index = 0;
        return name == only_name ? Result::sampled : Result::absent;
    }
    unsigned capacity;
    Address table;
    if (!read(memory, descriptor, 0x18, capacity) || used > capacity ||
        capacity > 131072 || (capacity & (capacity - 1)) ||
        !read(memory, descriptor, 0x20, table)) return Result::unavailable;
    unsigned slot = name & (capacity - 1);
    for (unsigned probe = 0; probe < capacity; ++probe) {
        struct { unsigned key, value; } entry;
        if (!read(memory, table, 8ull * slot, entry)) return Result::unavailable;
        if (entry.key == 0xffffffffu) return Result::absent;
        if (entry.key == name) {
            index = entry.value;
            return index < bones ? Result::sampled : Result::unavailable;
        }
        slot = (slot + 1) & (capacity - 1);
    }
    return Result::unavailable;
}

Result locate_part(Memory memory, Address base, Address vehicle, Part part,
                   Address& cache, unsigned& index, int& mapped) {
    Address vtable, accessor;
    std::uint8_t kind;
    if (!read(memory, vehicle, 0x30, kind) || (kind & 0xfe) != 2 ||
        !read(memory, vehicle, 0, vtable) || !read(memory, vtable, 0xa8, accessor) ||
        accessor < base || accessor - base != 0x4e258a0 ||
        !active_cache(memory, base, vehicle, cache))
        return Result::unavailable;
    int groups, total;
    if (!read(memory, cache, 0x14, groups) || groups < 0 || groups > (0x1d4 - 0x18) / 8 ||
        !read(memory, cache, 0x1d4, total) || total < 0 || total > 65535 ||
        !read(memory, cache, 0x1d8, mapped) || mapped < 0 || mapped > total)
        return Result::unavailable;
    unsigned first = 0;
    for (int group = 0; group < groups; ++group) {
        Address descriptor;
        std::uint16_t count;
        if (!read(memory, cache, 0x18 + 8ull * group, descriptor) ||
            !read(memory, descriptor, 0x6c, count) || first + count > unsigned(total))
            return Result::unavailable;
        unsigned local = 0;
        auto result = named_bone(memory, descriptor, static_cast<unsigned>(part), count, local);
        if (result == Result::unavailable) return result;
        if (result == Result::sampled) {
            index = first + local;
            return Result::sampled;
        }
        first += count;
    }
    return Result::absent;
}
}

Result Reader::cached_part_pose(Address vehicle, Part part, PartPose& output) const {
    Address cache;
    unsigned index;
    int mapped;
    auto result = locate_part(memory_, base_, vehicle, part, cache, index, mapped);
    if (result != Result::sampled) return result;
    Address buffer;
    std::int16_t slot;
    if (!read(memory_, cache, 0, buffer) ||
        !read(memory_, buffer, 96ull * mapped + 48 + 2ull * index, slot) ||
        slot < 0 || slot >= mapped) return Result::unavailable;
    std::array<float, 12> raw;
    if (!read(memory_, buffer, 48ull * (mapped + 1 + slot), raw)) return Result::unavailable;
    PartPose sample;
    std::copy_n(raw.begin(), 4, sample.rotation.begin());
    std::copy_n(raw.begin()+4, 3, sample.translation.begin());
    std::copy_n(raw.begin()+8, 3, sample.scale.begin());
    auto finite = [](float v) { return std::isfinite(v); };
    if (!std::all_of(sample.rotation.begin(), sample.rotation.end(), finite) ||
        !std::all_of(sample.translation.begin(), sample.translation.end(), finite) ||
        !std::all_of(sample.scale.begin(), sample.scale.end(), finite)) return Result::unavailable;
    output = sample;
    return Result::sampled;
}

namespace {
using Vec = std::array<float, 3>;
using Quat = std::array<float, 4>;
float dot(const Vec& a, const Vec& b) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}
Vec cross(const Vec& a, const Vec& b) {
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
bool normalize_rotation(Quat& q) {
    float square = 0;
    for (float x : q) square += x*x;
    if (!std::isfinite(square) || std::abs(square - 1) > 0.02f) return false;
    float norm = std::sqrt(square);
    for (float& x : q) x /= norm;
    return true;
}
Vec rotate(const Quat& q, const Vec& v, bool inverse) {
    Vec xyz{q[0], q[1], q[2]};
    Vec tangent = cross(xyz, v);
    Vec correction = cross(xyz, tangent);
    Vec result{};
    float w = inverse ? -q[3] : q[3];
    for (unsigned i = 0; i < 3; ++i) result[i] = v[i] + 2*(w*tangent[i] + correction[i]);
    return result;
}
}
Result Reader::wheel_angles(Address vehicle, Part wheel, const WheelCalibration& calibration,
                            WheelAngles& output) const {
    if (wheel != Part::wheel_lf && wheel != Part::wheel_rf &&
        wheel != Part::wheel_lr && wheel != Part::wheel_rr) return Result::unavailable;
    const Vec& axis = calibration.steering_axis;
    const Vec& axle = calibration.neutral_axle;
    Quat neutral = calibration.neutral_xyzw;
    if (!(std::abs(dot(axis, axis)-1) < 0.0001f && std::abs(dot(axle, axle)-1) < 0.0001f &&
          std::abs(dot(axis, axle)) < 0.0001f) || !normalize_rotation(neutral))
        return Result::unavailable;

    PartPose pose;
    auto result = cached_part_pose(vehicle, wheel, pose);
    if (result != Result::sampled) return result;
    if (!normalize_rotation(pose.rotation)) return Result::unavailable;
    // For D = current * inverse(neutral), spin leaves the axle fixed and steer
    // leaves the steering axis fixed. D*axle and inverse(D)*axis isolate each angle.
    Vec turned = rotate(pose.rotation, rotate(neutral, axle, true), false);
    if (std::abs(dot(turned, axis)) > 0.001f) return Result::unavailable;
    Vec rolled = rotate(neutral, rotate(pose.rotation, axis, true), false);
    Vec tangent = cross(axis, axle);
    output = {std::atan2(dot(turned, tangent), dot(turned, axle)),
              std::atan2(dot(rolled, tangent), dot(rolled, axis))};
    return Result::sampled;
}

Result Reader::door_open_ratio(Address vehicle, Part door, float& output) const {
    if (door != Part::door_dside_f && door != Part::door_dside_r &&
        door != Part::door_pside_f && door != Part::door_pside_r) return Result::unavailable;
    Address cache;
    unsigned bone;
    int mapped;
    auto result = locate_part(memory_, base_, vehicle, door, cache, bone, mapped);
    if (result != Result::sampled) return result;

    std::uint8_t subtype;
    unsigned id, columns;
    if (!read(memory_, vehicle, 0xfa, subtype) || !read(memory_, vehicle, 0x9c, id))
        return Result::unavailable;
    if (subtype > 14 || !(0x707fu & (1u << subtype)) || (id & 0x3e0000) != 0x40000)
        return Result::absent;
    Address indices, layouts;
    if (!read(memory_, base_, 0xabbdfe4, columns) || columns <= 15 ||
        !read(memory_, base_, 0xabbdff0, indices) || !read(memory_, base_, 0xabbe000, layouts))
        return Result::unavailable;
    const Address cell = Address(id & 0x1ffff) * columns + 15;
    std::uint16_t slot;
    if (cell > UINT32_MAX || !read(memory_, indices, cell * 2, slot)) return Result::unavailable;
    if (slot == 0xffff) return Result::absent;
    Address owners, stride;
    if (!read(memory_, layouts, 0xf0, owners) || !owners ||
        !read(memory_, layouts, 0xf8, stride) || stride < 0x38 ||
        (slot && stride > (UINT64_MAX - owners) / slot)) return Result::unavailable;
    const Address owner = owners + slot * stride;
    int count;
    if (!read(memory_, owner, 0x24, count) || count < 0 || count > 256) return Result::unavailable;
    if (!count) return Result::absent;
    Address records;
    if (!read(memory_, owner, 0x30, records)) return Result::unavailable;
    for (int i = 0; i < count; ++i) {
        Address state;
        unsigned record_bone;
        if (!read(memory_, records, 0xc0ull * i + 8, state) ||
            !read(memory_, state, 0x30, record_bone)) return Result::unavailable;
        if (record_bone != bone) continue;
        float value;
        if (!read(memory_, state, 8, value) || !std::isfinite(value)) return Result::unavailable;
        output = std::clamp(value, 0.0f, 1.0f);
        return Result::sampled;
    }
    return Result::absent;
}

Result Reader::lights_record_byte(Address vehicle, std::uint8_t& output) const {
    Address owner;
    auto result = component_record(memory_, base_, vehicle, 0x4d, 0x168, owner);
    if (result != Result::sampled) return result;
    unsigned count;
    Address entries{};
    if (!read(memory_, owner, 0x15c, count) || count > 4096 ||
        (count && !read(memory_, owner, 0x160, entries))) return Result::unavailable;
    for (unsigned i = 0; i < count; ++i) {
        Address entry;
        unsigned hash;
        if (!read(memory_, entries, 8ull*i, entry) ||
            !read(memory_, entry, 8, hash)) return Result::unavailable;
        if (hash == 0x9a9f9dd0) {
            std::uint8_t value;
            if (!read(memory_, entry, 0x18, value)) return Result::unavailable;
            output = value;
            return Result::sampled;
        }
    }
    // The title may return a shared default. This API samples instance data only.
    return Result::unavailable;
}
}
