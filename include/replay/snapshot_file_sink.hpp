// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/recorder.hpp"
#include "replay/clip_format.hpp"
#include <functional>
#include <filesystem>

namespace replay {
using SnapshotCommit = std::function<bool(std::uint64_t origin_us, std::uint64_t end_us, format::Clip&&)>;
std::unique_ptr<ClipSink> make_snapshot_sink(SnapshotCommit, std::size_t payload_budget = 96u << 20);
// SNAP v1 payload is a sequence of LE [u64 relative_us, u32 size, bytes].
// A writer that reaches its cap reports write_failed and discards the clip.
std::unique_ptr<ClipSink> make_snapshot_file_sink(std::filesystem::path destination,
                                                  std::size_t payload_budget = 96u << 20);
}
