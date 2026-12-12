// SPDX-License-Identifier: GPL-3.0-only
#include "replay/clip_format.hpp"
#include "replay/snapshot_file_sink.hpp"
#include <cassert>
#include <chrono>

int main() {
    using namespace replay;
    namespace fs = std::filesystem;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = fs::temp_directory_path() / ("snapshot-" + std::to_string(stamp) + ".vclip");
    const format::Bytes sample{0xab, 0xcd};
    auto writer = make_snapshot_file_sink(path, 14);
    assert(writer->begin());
    assert(writer->append(1001, sample.data(), sample.size()));
    assert(writer->commit());

    // A later over-budget recording must leave the committed clip intact.
    assert(writer->begin());
    assert(writer->append(0, sample.data(), sample.size()));
    assert(!writer->append(1, sample.data(), sample.size()));
    writer->abort();

    format::Clip clip;
    std::string error;
    assert(format::load(path, clip, error));
    assert(clip.duration_ms == 2 && clip.tracks.size() == 1);
    const auto& track = clip.tracks.front();
    assert(track.tag == format::fourcc('S','N','A','P') && track.version == 1);
    const format::Bytes expected{0xe9,3,0,0,0,0,0,0,2,0,0,0,0xab,0xcd};
    assert(track.payload == expected);
    assert(fs::remove(path));
}
