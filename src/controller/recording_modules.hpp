// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"
#include "replay/reader_track_source.hpp"
#include <filesystem>
#include <future>

namespace replay::controller {
std::filesystem::path default_clip_directory();
inline constexpr auto game_audio_tag = format::fourcc('W','A','V','E');

// Supply a stable, caller-owned view updated between Present callbacks.
class RecordingModules : public Modules, private EntitySource {
public:
    RecordingModules(std::filesystem::path directory, LocalRecordingEpoch,
                     const tracks::SnapshotView* = nullptr);
    bool needs_submission() const override { return true; }
    std::optional<PlaybackExport> playback_export(const ui::Command&, const ui::Snapshot&, unsigned = 60) override;
    EntitySource* entities() override { return this; }
    std::unique_ptr<ClipSink> new_clip() override;
    std::unique_ptr<ClipSink> new_manual_clip() override;
    void bind_pictures(picture::Track& track) override { pictures_ = &track; }
    void snapshot(ui::Snapshot&) override;
    const char* save_status() const override { return "Saving clip."; }
private:
    bool capture(uint8_t*, size_t, size_t&) override;
    std::string write(uint64_t session, uint64_t origin, uint64_t end, format::Clip clip);
    std::filesystem::path directory_;
    LocalRecordingEpoch epoch_;
    const tracks::SnapshotView* view_;
    picture::Track* pictures_ = nullptr;
    std::array<std::future<std::string>, 2> pending_;
};
}
