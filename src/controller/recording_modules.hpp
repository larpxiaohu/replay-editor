// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"
#include "recorder/take.hpp"
#include "replay/reader_track_source.hpp"
#include "replay/scene_history.hpp"
#include <array>
#include <condition_variable>
#include <filesystem>
#include <future>
#include "replay/movies.hpp"
#include <memory>
#include <mutex>

namespace replay::controller {
std::filesystem::path default_clip_directory();
inline constexpr auto game_audio_tag = format::fourcc('W','A','V','E');

// Supply a stable, caller-owned view updated between Present callbacks.
class RecordingModules : public Modules, private EntitySource {
public:
    RecordingModules(std::filesystem::path directory, LocalRecordingEpoch,
                     const tracks::SnapshotView* = nullptr);
    ~RecordingModules() override;
    bool needs_submission() const override { return true; }
    void submission_available(bool enabled) override { submissionEnabled_ = enabled; }
    std::filesystem::path frozen_export_directory() const override {
        return directory_.empty() ? std::filesystem::path{} : movies::exports_directory(directory_.parent_path());
    }
    bool still_capture_available() const override { return !directory_.empty() && submissionEnabled_; }
    bool request_still_capture(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE, ui::Snapshot&) override;
    void frame_submitted(uint64_t frame, ID3D12CommandQueue* queue) override;
    void frame_retired(uint64_t frame, bool success) override;
    std::vector<StillCaptureEvent> take_still_capture_events() override;
    std::optional<PlaybackExport> playback_export(const ui::Command&, const ui::Snapshot&, unsigned = 60) override;
    EntitySource* entities() override { return this; }
    SampleHistory* history() override { return &history_; }
    std::shared_ptr<const SceneSample> sample() override;
    std::unique_ptr<ClipSink> new_clip() override;
    std::unique_ptr<ClipSink> new_manual_clip() override;
    void recording_clock(uint64_t now_us, bool rolling, bool manual) override;
    void configure_recording(unsigned seconds, unsigned megabytes) override;
    std::string recording_stats() override;
    bool recording_news() override;
    // Turn takes of a game that ended without a stop into clips, in the background.
    void recover_takes();
    tracks::SceneHistory& scene_history() { return history_; }
    void bind_pictures(picture::Track& track) override { pictures_ = &track; }
    void bind_scene_capture(scene::SceneCaptureBuffer& buffer) override { sceneCapture_ = &buffer; }
    void snapshot(ui::Snapshot&) override;
    std::vector<SaveEvent> take_save_events() override;
    void flush_saves(ui::Snapshot&) override;
    const char* save_status() const override { return "Saving clip."; }
private:
    struct PendingStill;
    bool capture(uint8_t*, size_t, size_t&) override;
    class RollingSink;
    class TakeSink;
    bool save_window(uint64_t origin, uint64_t end);
    SaveEvent write_window(uint64_t session, uint64_t origin, uint64_t end);
    take::Limits take_limits() const;
    void post(SaveEvent event);
    void collect_events(ui::Snapshot&);
    void balance() noexcept; // worker: shares the memory limit out
    std::filesystem::path directory_;
    LocalRecordingEpoch epoch_;
    const tracks::SnapshotView* view_;
    picture::Track* pictures_ = nullptr;
    bool submissionEnabled_{false};
    std::mutex stillMutex_;
    std::shared_ptr<PendingStill> activeStill_;
    std::future<StillCaptureEvent> stillJob_;
    std::vector<StillCaptureEvent> stillEvents_;
    scene::SceneCaptureBuffer* sceneCapture_ = nullptr;
    std::vector<SaveEvent> saveEvents_;
    std::vector<uint8_t> scratch_;
    std::mutex postMutex_;
    std::vector<SaveEvent> posted_;
    std::atomic<uint64_t> nowUs_{0};
    std::atomic<bool> rolling_{false}, manual_{false}, sceneSeen_{false}, cancel_{false};
    std::atomic<unsigned> seconds_{60}, megabytes_{0}, squeeze_{0};
    std::atomic<uint64_t> squeezedAt_{0};
    unsigned notedDetail_ = 0, notedSqueeze_ = 0;
    bool noteDue_ = false;
    tracks::SceneHistory history_;
    // Threads that use everything above; destroyed first.
    std::array<std::future<void>, 2> pending_;
    std::vector<std::unique_ptr<take::Take>> takes_;
    std::thread recovery_;
};
// What the rolling record may take on a PC with this much memory.
unsigned automatic_buffer_megabytes(uint64_t physical_bytes) noexcept;
}
