// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace replay::peds {
using Address = std::uint64_t;
struct Memory {
    void* context;
    bool (*copy)(void*, Address, void*, std::size_t); // Exact, checked VA copy.
};
struct Ped {
    std::uint32_t handle;
    Address address; // Borrowed during a single coherent capture only. Never serialize.
    std::array<std::array<float, 3>, 3> axes;
    std::array<float, 3> position;
};
struct BoneDefinition {
    std::array<float, 4> rotation;
    std::array<float, 3> translation;
};
struct BoneMatrix {
    std::array<std::array<float, 3>, 4> rows;
};
class Reader {
public:
    // Bind per title mapping. Read only from a stable single-player snapshot.
    bool bind(Memory memory, Address base);
    // Success with an empty vector means the initialized pool contains no peds.
    bool capture(std::vector<Ped>& output) const;
    // The fallback pose cache can differ from the currently selected animation path.
    bool cached_bone(const Ped& ped, unsigned index, BoneMatrix& output) const;
    // Address of the title record consumed by serializer RVA 0x262fe50.
    bool clothing_id(Address appearance_record, std::uint32_t& id) const;
    // Effective PedClothes identifier for a ped borrowed from this capture window.
    bool equipped_clothing_id(const Ped& ped, std::uint32_t& id) const;
    // Lookup in the title-wide dynamic outfit name table (independent of equipment).
    bool dynamic_outfit_id(unsigned index, std::uint32_t& id) const;
    // Only the default local rotation and translation are returned.
    bool bone_definition(const Ped& ped, unsigned component, unsigned index, BoneDefinition& output) const;
    // Diagnostic label in the selected component, copied from the same snapshot.
    bool bone_name(const Ped& ped, unsigned component, unsigned index, std::string& output) const;
private:
    bool bone_record(const Ped& ped, unsigned component, unsigned index, Address& address) const;
    Memory memory_{};
    Address base_{};
};
}
