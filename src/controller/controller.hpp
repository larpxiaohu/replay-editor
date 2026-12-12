// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <filesystem>
#include "export_worker.hpp"
#include "picture/track.hpp"
#include <future>
struct XiaohuViewPose;
#include "overlay/host_overlay.h"
#include "replay/hotkeys.hpp"
#include "replay/freecam/controller.hpp"
#include "replay/recorder.hpp"
#include "replay_editor/markers.hpp"

namespace replay::controller {
namespace ui = replay_editor::ui;

// A playback provider binds the selected timeline to its renderer and clock.
// Duration is the edited presentation duration (including trims and retiming).
struct PlaybackExport {
    uint64_t duration_us{};
    std::filesystem::path outputDirectory, ffmpeg, gameAudioWav;
    exporting::Clock clock;
    decltype(exporting::Settings::openPictures) openPictures;
    overlay::Composition composition;
    std::function<overlay::IncomingPicture(uint64_t)> incoming;
};

// Present-thread adapters. Methods must return without waiting for disk/GPU work.
// capture_scene records copies only; submission/drain belongs to the export worker.
class Modules {
public:
    virtual ~Modules() = default;
    // Called before attach so frame count and output extension can follow the selected format.
    exporting::Settings exportDefaults;
    virtual EntitySource* entities() { return nullptr; }
    virtual std::unique_ptr<ClipSink> new_clip() { return {}; }
    // Resolvers are borrowed for one Present and sampled at clip-relative time.
    virtual replay_editor::markers::Scene marker_scene() { return {}; }
    virtual void playback_sample(const std::optional<replay_editor::markers::Sample>&) {}
    virtual std::unique_ptr<ClipSink> new_manual_clip() { return new_clip(); }
    virtual void capture_scene(const XiaohuPresent&) {}
    // Called only for an active dissolve. The playback renderer owns the next
    // clip image and descriptor through this frame's submission.
    virtual overlay::IncomingPicture preview_incoming(const XiaohuPresent&,const ui::Snapshot&) { return {}; }
    virtual void snapshot(ui::Snapshot&) {}
    // The clip writer may snapshot completed pictures on its worker.
    virtual void edit(const ui::Command&, ui::Snapshot&) {}
    virtual void bind_pictures(picture::Track&) {}
    virtual const char* save_status() const { return "Clip saved."; }
    virtual bool picture_recording() const { return false; }
    virtual bool needs_submission() const { return false; }
    virtual void submission_available(bool) {}
    virtual std::optional<PlaybackExport> playback_export(const ui::Command&, const ui::Snapshot&, unsigned outputFps) { return {}; }
    virtual std::optional<ExportPlan> export_plan(const ui::Command&, ui::Snapshot&);
    // Override when the host supplies explicit swapchain colour metadata.
    virtual DXGI_COLOR_SPACE_TYPE color_space(const XiaohuPresent& p) {
        return color::legacySpace(static_cast<DXGI_FORMAT>(p.format));
    }
    virtual std::optional<uint64_t> rendered_index(const XiaohuPresent&) { return {}; }
};

std::unique_ptr<Modules> make_modules();

class EditingService;
std::filesystem::path default_edit_root();
class Controller final : private ui::Services {
public:
    Controller(std::unique_ptr<Modules>, LocalRecordingEpoch, std::filesystem::path root={});
    ~Controller();
    // ABI v1 may retain callbacks even on partial registration. Keep this
    // object alive through process exit after any attach attempt.
    void loadSettings(const std::filesystem::path& dll);
    bool attach(const XiaohuModApi&);
    // Borrow the main view before culling, on the camera thread.
    bool prepare_view(freecam::camera::Viewport&, std::string_view digest,
                      const freecam::Input&, const freecam::Settings&, float elapsed);
private:
    settings::Values* settingsDraft() override { return settingsPath_.empty() ? nullptr : &draft_; }
    void saveSettings() override;
    const char* label(const char*, const char*) const override;
    std::filesystem::path settingsPath_;
    settings::Values activeSettings_, draft_;
    std::future<settings::Result> settingsWrite_;
public:
    // Queue an editor action on the Present thread.
    void submit(const ui::Command&) override;
private:
    std::optional<ui::DollyPreview> dollyPreview() override;
    std::optional<replay_editor::markers::Sample> evaluate_camera(
        std::optional<ui::DollyPreview>* preview = nullptr);
    void record(bool save);
    void export_selection(const ui::Command&);
    void visible(bool);
    overlay::Ui prepare(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE&);
    void sample_playback();
    std::mutex marker_mutex_;
    std::optional<replay_editor::camera::Pose> marker_pose_;
    std::atomic<uint64_t> marker_epoch_{0};
    std::unique_ptr<Modules> modules_;
    std::unique_ptr<EditingService> editing_;
    LocalRecordingEpoch epoch_;
    PTP_WORK audio_work_ = nullptr;
    std::mutex audio_mutex_;
    uint64_t armed_audio_epoch_ = 0;
    std::unique_ptr<ExportWorker> exporter_;
    std::unique_ptr<picture::Track> pictures_;
    uint64_t export_epoch_ = 0;
    bool export_uses_pictures_{};
    std::optional<exporting::Progress> export_progress_;
    std::optional<Recorder> recorder_;
    EntitySource* source_ = nullptr;
    input::Hotkeys hotkeys_;
    struct FrozenExport {
        std::vector<ui::Marker> markers;
        ui::SplineSettings spline;
        double start{}, secondsPerFrame{};
        std::atomic<uint64_t> index{0};
        uint64_t generation{};
    };
    std::optional<freecam::camera::Pose> playback_pose(uint64_t epoch);
    std::atomic<bool> resumeNative_{false};
    bool frozen_view(uint64_t frame, XiaohuViewPose&);
    bool recent_view() const;
    bool release_freeze();
    void toggle_freeze();
    bool configure_frozen_export(ExportPlan&, const ui::Command&);
    decltype(XiaohuModApi::set_clock) clock_{};
    std::atomic<uint64_t> verifiedViewEpoch_{}, generation_{}, frozenEpoch_{}, lastViewMs_{};
    std::atomic<bool> viewFailed_{};
    uint64_t nextGeneration_{}, cameraGeneration_{};
    unsigned freezeFocus_{};
    std::chrono::steady_clock::time_point previousView_;
    std::mutex viewMutex_;
    freecam::Controller flight_;
    std::shared_ptr<FrozenExport> frozenExport_;
    std::mutex frozenSampleMutex_;
    ui::Marker flightMarker_{};
    uint64_t sampleGeneration_{};
    // The producer may prepare several camera views ahead of Present.
    struct RenderedView {
        std::weak_ptr<FrozenExport> job;
        uint64_t frame{}, index{};
    };
    std::array<RenderedView,64> frozenViews_{};
    ui::EditorUi editor_;
    ui::Snapshot model_;
    overlay::HostOverlay overlay_;
    overlay::Overlay content_;
    std::atomic<uint64_t> editingEpoch_{};
    std::atomic<bool> ready_{false};
    std::vector<ui::Command> edits_, dispatching_;
    bool visible_ = false, help_ = false, wants_text_ = false;
    uint64_t now_ = 0, session_ = 0, bufferSavedUntil_ = 0;
};
}
