// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include "replay/ped_reader.hpp"
#include "replay/recorder.hpp"

namespace replay::tracks {
// All pointers including reader memory callbacks refer to a single immutable,
// host-verified local simulation snapshot. Reconstruct this view for each tick.
struct SnapshotView {
    bool confirmed_local{};
    std::uint64_t generation{};
    const peds::Reader* characters{};
    const vehicles::Reader* vehicles{};
    const world::Reader* world{};
    // Sparse indices selected by the gather plan, unique, ascending.
    std::vector<std::uint16_t> bone_indices;
    void* context{};
    // Convert a snapshot VA to a generation-bearing title vehicle handle.
    bool (*vehicle_handle)(void*, vehicles::Address, std::uint32_t&){};
    // Immutable memory containing both image roots and pooled object data.
    peds::Memory prop_memory{};
    std::uint64_t title_base{};
    std::string_view original_title_blake3;
    // Snapshot RVA callback and owner-thread TLS flags for the camera reader.
    replay_editor::camera::ReadRva camera_memory{};
    std::optional<std::uint32_t> camera_tls_flags;
    // Alternatively supply a viewport already copied within the same lease.
    std::optional<replay_editor::camera::Viewport> viewport;
    // Authority token captured with this lease, distinct from the entity pool generation.
    std::uint64_t local_session_epoch{};
};

class ReaderTrackSource final : public EntitySource {
public:
    explicit ReaderTrackSource(const SnapshotView& view) : view_(view) {}
    ReaderTrackSource(SnapshotView&&) = delete;
    bool capture(std::uint8_t* dst, std::size_t capacity, std::size_t& used) override;
private:
    const SnapshotView& view_;
};
} // namespace replay::tracks
