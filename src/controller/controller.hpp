// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <filesystem>
#include <map>
#include <set>
#include "export_worker.hpp"
#include "picture/track.hpp"
#include <future>
struct XiaohuViewPose;
struct XiaohuModApiV4;
struct XiaohuSceneSnapshot;
#include "overlay/host_overlay.h"
#include "replay/hotkeys.hpp"
#include "replay/freecam/controller.hpp"
#include "camera_path.hpp"
#include "fx/look_pass.hpp"
#include "replay/clip_world.hpp"
#include "xiaohu_present_v2.h"
#include "camera_test_script.hpp"
#include "replay/director.hpp"
#include "project_media.hpp"
#include "replay/director_anims.hpp"
#include "replay/recorder.hpp"
#include "replay_editor/markers.hpp"

namespace replay::scene {
class SceneCaptureBuffer;
class V4SceneHost;
}
namespace replay::director {
class DirectorRuntime;
}
namespace replay::tracks {
class SceneTrack;
}

namespace replay::controller {
namespace ui = replay_editor::ui;

// A playback provider binds the selected timeline to its renderer and clock.
// Duration is the edited presentation duration (including trims and retiming).
struct PlaybackExport {
    uint64_t duration_us{};
    std::vector<uint64_t> cutStarts_us; // of the clips of a project, in the film
    std::filesystem::path outputDirectory, ffmpeg, gameAudioWav;
    exporting::Clock clock;
    decltype(exporting::Settings::openPictures) openPictures;
    overlay::Composition composition;
    std::function<overlay::IncomingPicture(uint64_t)> incoming;
    bool graded{}; // openPictures hands out pictures with the colour look in them
};

// Present-thread adapters. Methods must return without waiting for disk/GPU work.
// capture_scene records copies only; submission/drain belongs to the export worker.
class Modules {
public:
    virtual ~Modules() = default;
    // Called before attach so frame count and output extension can follow the selected format.
    exporting::Settings exportDefaults;
    // The clips of the project being exported. Set before export_plan for a project.
    std::shared_ptr<const ProjectMedia> projectMedia;
    virtual EntitySource* entities() { return nullptr; }
    virtual std::unique_ptr<ClipSink> new_clip() { return {}; }
    // Resolvers are borrowed for one Present and sampled at clip-relative time.
    virtual replay_editor::markers::Scene marker_scene() { return {}; }
    virtual void playback_sample(const std::optional<replay_editor::markers::Sample>&) {}
    virtual std::unique_ptr<ClipSink> new_manual_clip() { return new_clip(); }
    virtual void capture_scene(const XiaohuPresent&) {}
    // Recording: the presentation clock of this frame, what is being recorded, and how
    // far back and how large the rolling record may be (0 MB: by the PC's memory).
    virtual void recording_clock(uint64_t /*now_us*/, bool /*rolling*/, bool /*manual*/) {}
    virtual void configure_recording(unsigned /*seconds*/, unsigned /*megabytes*/) {}
    // key=value pairs on the state of the recording, for the log and the test script.
    virtual std::string recording_stats() { return {}; }
    // True once after something worth a line in the log happened.
    virtual bool recording_news() { return false; }
    // Called only for an active dissolve. The playback renderer owns the next
    // clip image and descriptor through this frame's submission.
    virtual overlay::IncomingPicture preview_incoming(const XiaohuPresent&,const ui::Snapshot&) { return {}; }
    virtual void snapshot(ui::Snapshot&) {}
    struct SaveEvent {
        std::string status;
        std::filesystem::path path;
    };
    virtual std::vector<SaveEvent> take_save_events() { return {}; }
    virtual void flush_saves(ui::Snapshot&) {}
    // The clip writer may snapshot completed pictures on its worker.
    virtual void edit(const ui::Command&, ui::Snapshot&) {}
    virtual void bind_pictures(picture::Track&) {}
    virtual void bind_scene_capture(scene::SceneCaptureBuffer&) {}
    virtual const char* save_status() const { return "Clip saved."; }
    virtual bool picture_recording() const { return false; }
    virtual bool needs_submission() const { return false; }
    virtual void submission_available(bool) {}
    virtual std::optional<PlaybackExport> playback_export(const ui::Command&, const ui::Snapshot&, unsigned outputFps) { return {}; }
    virtual std::optional<ExportPlan> export_plan(const ui::Command&, ui::Snapshot&);
    virtual std::filesystem::path frozen_export_directory() const;
    virtual std::filesystem::path frozen_export_ffmpeg() const { return {}; }
    // Hook point owned by agent re-stills for single-frame still capture.
    struct StillCaptureEvent {
        bool ok{};
        std::filesystem::path path;
        unsigned width{}, height{};
        std::string error;
    };
    virtual bool still_capture_available() const { return false; }
    virtual bool request_still_capture(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE, ui::Snapshot&) { return false; }
    virtual void frame_submitted(uint64_t, ID3D12CommandQueue*) {}
    virtual void frame_retired(uint64_t, bool) {}
    virtual std::vector<StillCaptureEvent> take_still_capture_events() { return {}; }
    // Override when the host supplies explicit swapchain colour metadata.
    virtual DXGI_COLOR_SPACE_TYPE color_space(const XiaohuPresent& p) {
        return color::legacySpace(static_cast<DXGI_FORMAT>(p.format));
    }
    virtual std::optional<uint64_t> rendered_index(const XiaohuPresent&) { return {}; }
};

std::unique_ptr<Modules> make_modules();

class EditingService;
std::filesystem::path default_edit_root();
// What the files of a project's films begin with: its name, as far as Windows allows it.
std::wstring film_name(const ui::Snapshot&);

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
    bool settingsChanged() override { return !settings::same(draft_, activeSettings_); }
    void beginKeyCapture() override { hotkeys_.input.begin_key_capture(); }
    void cancelKeyCapture() override { hotkeys_.input.cancel_key_capture(); }
    bool keyCaptureActive() override { return hotkeys_.input.capturing_key(); }
    unsigned capturedKey() override { return hotkeys_.input.take_captured_key(); }
    settings::Values* settingsDraft() override { return settingsPath_.empty() ? nullptr : &draft_; }
    void saveSettings() override;
    void apply_active_settings(const settings::Values& values);
    const char* label(const char*, const char*) const override;
    mutable std::set<std::string> labels_;
    std::filesystem::path settingsPath_, langDir_;
    settings::Values activeSettings_, draft_;
    std::future<settings::Result> settingsWrite_;
public:
    using StillCaptureHook = std::function<bool(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE, ui::Snapshot&)>;
    // Hook point owned by agent re-stills for single-frame still capture.
    void set_still_capture_hook(StillCaptureHook hook) { stillCaptureHook_ = std::move(hook); }
    // Queue an editor action on the Present thread.
    void submit(const ui::Command&) override;
    // Receive immutable host scene snapshot from v4 on_scene_capture.
    void ingest_scene_snapshot(const XiaohuSceneSnapshot& snapshot) noexcept;
    // Configure 3D Replay puppet readiness wait timeout (ms) and budget (for tests).
    void set_scene_ready_timeout_ms(uint64_t ms) noexcept { sceneReadyTimeoutMs_ = ms; }
    void set_scene_budget(uint32_t maxNearbyPeds, uint32_t maxNearbyVehicles,
                          uint32_t maxCreatesPerFrame = 4, uint32_t maxNearbyProps = 16);
private:
    std::optional<ui::DollyPreview> dollyPreview() override;
    const ui::CameraPath* cameraPath() override;
    bool shows_camera_path() const;
    bool showCameraPath_{true};
    CameraPathBuilder cameraPath_;
    std::map<std::pair<ui::Id, ui::Id>, replay_editor::markers::Transform> cameraPathTargets_;
    std::optional<replay_editor::markers::Sample> evaluate_camera(
        std::optional<ui::DollyPreview>* preview = nullptr);
    bool record(bool save);
    bool export_selection(const ui::Command&);
    bool start_export(const ui::Command&);
    // False while the clips of the project are still being read; prepare() goes on then.
    bool project_media_ready(const ui::Command&);
    void continue_waiting_export();
    std::future<std::shared_ptr<const ProjectMedia>> mediaJob_;
    std::optional<ui::Command> waitingExport_;
    bool enter_scene_replay();
    bool exit_scene_replay();
    bool step_scene_replay(double seconds, bool forceCut);
    void scene_lost(const std::string& why);
    bool export_scene_clip();
    bool export_mixed_project();
    bool focus_scene_actor(ui::Id actorId, double playheadSeconds);
    void apply_scene_budget(const settings::Values&);
    std::optional<std::array<float, 3>> current_scene_focus();
    std::vector<uint64_t> pinned_scene_actors(const std::vector<ui::Marker>* exportMarkers = nullptr) const;
    bool director_rehearse();
    bool director_action();
    bool director_cut();
    bool director_teardown();
    bool director_step();
    void director_refresh_catalog();
    void director_refresh_saved_scenes();
    void director_update_snapshot();
    bool director_dispatch_action(const ui::Command& cmd);
    bool director_run_script_command(const CameraTestCommand& cmd, uint64_t frame, bool& editsCurrent,
                                     bool& handled, bool& keepWaiting, std::string& detail);
    void director_anim_tick();
    void director_anim_snapshot();
    bool director_anim_action(const ui::Command& cmd);
    bool director_anim_script(const CameraTestCommand& cmd, uint64_t frame, bool& keepWaiting,
                              std::string& detail);
    std::optional<world::Clock> director_live_clock() const;
    std::optional<director::WeatherSnapshot> director_live_weather() const;
    std::array<float, 3> director_seed_position();
    std::optional<freecam::camera::Pose> director_current_camera();
    void visible(bool);
    // First use: the player's way through a clip (first_use.cpp).
    void toast(std::string text, uint64_t seconds = 4);
    void say(const std::string& status);       // the plain wording of a status
    void update_first_use(uint64_t previousSession);
    void poll_scene_shortcuts();
    bool fly_camera();
    void hint_way_back();                      // which key brings the window back
    void poll_director_shortcuts();            // while flying in the Director's scene
    bool directorPlacePrev_{}, directorPadPrimed_{}, directorViewAlone_{};
    uint32_t directorPadPrev_{};
    void leave_editor(bool toTheGame);
    void set_scene_key();
    void jump_scene(double seconds);
    void play_shot();
    void stop_shot();
    void edit_now(ui::Command, bool& editsCurrent);
    bool run_first_use_step(const CameraTestCommand&, std::string& detail);
    bool dispatch_first_use(const ui::Command&, bool& editsCurrent);
    void keep_settings();
    std::atomic<bool> shotPreview_{false};
    bool shotStarted_{}, saving_{}, keepSettings_{}, quietSettings_{}, greeted_{}, leaveAfterExport_{};
    bool directorWindowBack_{}; // the window was closed for a take or a flight in the Director's scene
    uint64_t toastUntil_{}, savingUntil_{}, recordingSince_{}, shotUntil_{}, lastEditUs_{}, unsavedSinceUs_{};
    std::string toast_;
    ui::Id firstUseClip_{};
    bool scenePrev_[6]{};
    uint32_t scenePadPrev_{};
    bool scenePadPrimed_{}, sceneViewAlone_{}, frozenViewAlone_{};
    // The project played as one film (project_play.cpp).
    void play_film(double from);
    void stop_film(bool toTheEditor);
    void update_film(bool editsCurrent);
    bool follow_film_clip();
    void prepare_next_clip();
    bool run_film_step(const CameraTestCommand&, std::string& detail);
    bool filmOn_{}, filmEntered_{}, filmFlies_{}, filmFlat_{}, filmReleased_{}, filmSeen_{}, filmHadScene_{}, filmHeld_{};
    uint64_t filmAsked_{}, filmWaitSince_{};
    uint32_t filmPlayed_{};
    ui::Id filmSegment_{}, sceneSegmentId_{}, preparedAfter_{};
    unsigned filmHolds_{}, filmAdopted_{};
    uint64_t filmWaitedUs_{};
    bool release_after_fault() noexcept;
    unsigned prepareFaults_{}, faultReleaseTries_{};
    overlay::Ui prepare(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE&);
    void sample_playback();
    // Focus of the view a frame was made with, kept until that frame is shown.
    struct ViewFocus {
        uint64_t frame{};
        float metres{5}, percent{}, sharp{};
        bool follows{};                // `point` is the subject
        std::array<float, 3> point{};
    };
    static ViewFocus focus_of(const replay_editor::markers::Sample&, const std::vector<ui::Marker>&, double seconds);
    static std::optional<world::Clock> first_clock(const tracks::SceneTrack*);
    void note_view_focus(uint64_t frame, ViewFocus);
    void note_live_focus(uint64_t frame, const freecam::camera::Pose&);
    void store_live_focus(const std::optional<replay_editor::markers::Sample>&);
    void picture_focus(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE);
    // Before the titles the colours, after them the bars.
    void picture_look(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE, bool colours);
    double picture_aspect() const; // of the title's picture inside the window, 0: all of it
    bool film_is_hdr() const;
    overlay::Visible film_part(double width, double height) const;
    // A film of rendered frames with titles: the look goes under them, not over them.
    void grade_under_titles(ExportPlan&, bool pictureTitles);
    bool filmGraded_{};
    bool film_focus_ready() const;
    fx::LookPass lookPass_;
    XiaohuPicturePassV1 picturePass_{};
    std::mutex focusMutex_;
    std::array<ViewFocus, 64> viewFocus_{};
    ViewFocus liveFocus_{};
    uint32_t pictureFlags_{};
    unsigned depthAsked_{};
    bool focusWanted_{}, focusDrawn_{}, focusLogged_{}, focusFailLogged_{}, lookLogged_{}, lookFailLogged_{};
    uint64_t nextWeatherAsk_{};
    std::optional<world::Clock> sceneFirstClock_;
    std::mutex marker_mutex_;
    std::optional<replay_editor::camera::Pose> marker_pose_;
    std::optional<replay_editor::camera::Pose> lastValidMarkerPose_;
    std::map<std::pair<ui::Id, ui::Id>, replay_editor::markers::Transform> lastValidTargetTransforms_;
    std::string lastTargetWarnKey_;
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
        // The world goes on by one step with each new picture ("World speed"). All of it but the
        // speed is the view thread's own.
        float worldSpeed{};       // 0: it stands
        uint64_t steppedIndex{0}; // the first picture shows the moment as it was frozen
        double worldGone{};       // seconds of the world so far
        bool stepWaits{};
        unsigned viewsSince{UINT_MAX};
        // Pictures already seen at the place of this index, as in SceneExport.
        uint64_t settlingIndex{UINT64_MAX};
        unsigned settled{};
    };
    struct FrozenDollyPath {
        std::vector<ui::Marker> markers;
        ui::SplineSettings spline;
        double durationSeconds{};
    };
    struct SceneExportSegment {
        bool is3d{};
        std::filesystem::path clipFile;
        double startSeconds{}, endSeconds{};
        uint64_t sourceInUs{}, sourceOutUs{};
        uint64_t startFrame{}, frameCount{};
        std::vector<ui::Marker> markers;
        ui::SplineSettings spline;
        std::vector<format::Cue> cues;
        std::shared_ptr<const tracks::SceneTrack> sceneTrack;
        format::ClipWorld world;
        std::optional<world::Clock> firstClock;
    };
    struct SceneExport {
        std::vector<SceneExportSegment> segments;
        std::optional<freecam::camera::Pose> freecamPose;
        std::optional<freecam::camera::Pose> recordedCamera;
        std::optional<freecam::camera::Pose> lastValidPose;
        std::map<std::pair<ui::Id, ui::Id>, replay_editor::markers::Transform> lastValidTargets;
        std::string lastWarnKey;
        double secondsPerFrame{};
        uint64_t totalFrames{};
        std::atomic<uint64_t> index{0};
        uint64_t appliedIndex{UINT64_MAX};
        uint64_t appliedAtPresent{};
        uint64_t lastRecordedPresent{};
        uint64_t settlingIndex{UINT64_MAX};
        unsigned settled{};
        size_t activeSegIdx{SIZE_MAX};
        uint64_t pendingStartMs{};
        uint64_t sceneLease{};
        bool ownsTemporaryLease{};
        bool isProjectExport{};
        double speed{1}; // time-lapse

        const SceneExportSegment* segment_for(uint64_t frameIdx, size_t* outIdx = nullptr) const {
            for (size_t i = 0; i < segments.size(); ++i) {
                if (frameIdx >= segments[i].startFrame &&
                    frameIdx < segments[i].startFrame + segments[i].frameCount) {
                    if (outIdx) *outIdx = i;
                    return &segments[i];
                }
            }
            return nullptr;
        }
        double source_time_for(const SceneExportSegment& seg, uint64_t frameIdx) const {
            const double outT = double(frameIdx - seg.startFrame) * secondsPerFrame * speed;
            if (seg.is3d && !seg.markers.empty()) {
                return replay_editor::markers::source_time_at_output(
                    seg.markers, seg.startSeconds, seg.endSeconds, outT);
            }
            return std::min(seg.endSeconds, seg.startSeconds + outT);
        }
    };
    std::optional<freecam::camera::Pose> playback_pose(uint64_t epoch);
    // From the host: which frame of people and cars the picture being made holds.
    using HostSerial = uint64_t (*)();
    static HostSerial resolve_shown_serial() noexcept;
    std::atomic<bool> resumeNative_{false};
    bool frozen_view(uint64_t frame, XiaohuViewPose&);
    bool world_stands_at(FrozenExport& job, uint64_t index);
    void hold_player(bool hold);
    bool recent_view() const;
    bool release_freeze();
    void toggle_freeze();
    void log_host(std::string_view message) const;
    void apply_flight_settings(const settings::Values&);
    void reset_frozen_shot_state();
    void update_frozen_snapshot();
    void poll_frozen_shortcuts();
    bool frozen_add_marker();
    void frozen_remove_marker();
    void frozen_clear_markers();
    void frozen_set_duration(double seconds);
    void frozen_set_world_speed(double speed);
    void frozen_toggle_preview();
    void frozen_scrub_preview(double seconds);
    void publish_frozen_dolly_path();
    bool export_frozen_dolly();
    bool dispatch_frozen_action(const ui::Command&);
    bool run_frozen_script_command(const CameraTestCommand& cmd, uint64_t frame, std::string& detail);
    void log_script(std::string_view message) const;
    void drain_save_events(uint64_t frame);
    void drain_still_events();
    void run_camera_script(uint64_t frame, bool& editsCurrent);
    // REPLAY_EDITOR_TEST_SCRIPT_GO: steps handed in while the game runs.
    void take_script_file(uint64_t frame);
    std::filesystem::path scriptFile_;
    static constexpr size_t maxScriptCommands = 4096;
    std::vector<CameraTestCommand> cameraScript_;
    uint64_t scriptLastWaiting_{};
    size_t scriptCursor_{}, viewMoveCursor_{};
    std::atomic<size_t> scriptMoveBegin_{}, scriptMoveEnd_{};
    uint64_t scriptGeneration_{};
    decltype(XiaohuModApi::log) hostLog_{};
    decltype(XiaohuModApi::log) scriptLog_{};
    bool exportWarningLogged_{};
    std::filesystem::path exportOutput_;
    ui::Id lastScriptClipId_{};
    std::string lastScriptClipName_;
    double lastScriptClipDuration_{};
    bool lastScriptClipHasThumb_{};
    uint64_t lastScriptClipThumbHash_{};
    bool scriptWaitingExport_{};
    uint64_t scriptWaitStartMs_{}, scriptWaitStartFrame_{}, scriptWaitMade_{}, scriptDelayFrames_{};
    bool scriptWaitingScene_{};
    CameraTestCommand::Kind scriptSceneWaitKind_{};
    uint64_t scriptSceneWaitStartMs_{}, scriptSceneWaitStartFrame_{};
    double scriptSceneBeforeSeconds_{};
    bool scriptWaitingStill_{};
    uint64_t scriptStillWaitStartMs_{}, scriptStillWaitStartFrame_{};
    bool hasLastGpuStill_{};
    Modules::StillCaptureEvent lastGpuStill_{};
    bool sceneSteppedThisFrame_{};
    uint64_t sceneReadyTimeoutMs_{15000};
    // 3D films: pictures of the same moment that pass before one is taken, so that the
    // upscaler has settled on it. The street goes on meanwhile. 0 = the first one is taken.
    unsigned filmSettle_{};
    std::string lastExportPhase_;
    std::filesystem::path lastExportOutput_;
    uint64_t lastExportFrames_{}, lastExportTotal_{};
    std::string lastExportEncoder_{"none"};
    bool configure_frozen_export(ExportPlan&, const ui::Command&);
    void refresh_host_apis(bool allowInlineSubscribe);
    bool try_subscribe_scene_capture(const XiaohuModApiV4* v4) noexcept;
    void (*presentWithoutTitleUi_)(){};
    uint32_t viewCapabilities_{};
    decltype(XiaohuModApi::set_clock) clock_{};
    bool hasPreView_{};
    XiaohuGetModApi discoverApi_{};
    int32_t (*unregisterCallback_)(uint32_t, uintptr_t){};
    const XiaohuModApiV4* v4Api_{};
    PTP_WORK scene_capture_work_{nullptr};
    std::atomic<bool> sceneCaptureRegistered_{false};
    std::atomic<bool> sceneCaptureWorkQueued_{false};
    // While nobody needs the scene the host is told to stop gathering it.
    std::atomic<bool> sceneWanted_{true};
    uint64_t sceneUnwantedSince_ = 0, clipUnusedSince_ = 0; // the second UINT64_MAX: dealt with
    bool directorSeen_ = false;
    // What recording takes from this thread, in microseconds, for the log.
    double recordUsTotal_ = 0, recordUsMost_ = 0;
    uint64_t recordTicks_ = 0;
    bool sceneCaptureBound_{false};
    uint64_t nextSceneRetryMs_{0};
    std::unique_ptr<scene::SceneCaptureBuffer> sceneCapture_;
    std::unique_ptr<scene::V4SceneHost> sceneHost_;
    std::unique_ptr<director::DirectorRuntime> directorRuntime_;
    director::DirectorScene directorScene_;
    std::vector<director::CastModelEntry> directorCast_;
    std::vector<director::WeatherEntry> directorWeathers_;
    bool directorHostWeathersLoaded_{false};
    director::AnimCatalogue directorAnims_;
    bool directorAnimsOwnLoaded_{false};
    bool scriptAnimGiven_{false};
    size_t scriptAnimGroup_{0};
    std::vector<std::string> directorSavedScenes_;
    bool directorSavedScenesLoaded_{false};
    ui::Id directorSelectedActor_{0};
    ui::Id directorCatalogClipId_{0};
    uint64_t directorCatalogCaptureCount_{0};
    std::atomic<bool> directorActive_{false};
    std::atomic<bool> directorFreecam_{false};
    std::atomic<uint64_t> directorEpoch_{0};
    bool directorActionRecording_{false};
    bool directorSteppedThisFrame_{false};
    bool scriptWaitingDirector_{false};
    uint64_t scriptDirectorWaitStartMs_{}, scriptDirectorWaitStartFrame_{};
    std::optional<director::ModelValidationEvent> lastDirectorValidation_;
    bool directorKnownPropsShown_{false}, directorKnownPropsAsked_{false};
    std::set<ui::Id> directorSnapWanted_; // props to set down once they stand in the world
    std::string lastDirectorSnap_;        // answer for the test script
    void director_offer_known_props();
    void director_settle_props();
    std::mutex directorCameraMutex_;
    std::optional<freecam::camera::Pose> lastDirectorFreecamPose_;
    std::optional<freecam::camera::Pose> lastNativeCameraPose_;
    std::string directorNotice_;
    std::shared_ptr<const tracks::SceneTrack> sceneTrack_;
    std::atomic<bool> sceneActive_{false};
    std::atomic<bool> sceneFreecam_{false};
    std::atomic<uint64_t> sceneEpoch_{0};
    uint64_t sceneLease_{0};
    ui::Id sceneClipId_{0};
    uint64_t lastSceneTimeUs_{UINT64_MAX};
    ui::Camera sceneTargetMode_{ui::Camera::recorded};
    ui::TargetBinding sceneTarget_{};
    std::mutex sceneCameraMutex_;
    std::optional<freecam::camera::Pose> sceneRecordedCamera_;
    std::optional<freecam::camera::Pose> lastSceneFreecamPose_;
    std::optional<freecam::camera::Pose> sceneFocusPose_;
    std::optional<freecam::camera::Pose> pendingSceneFlightPose_;
    std::string sceneFailureNotice_;
    ui::Id lastObservedClipId_{0};
    unsigned lastPresentWidth_{}, lastPresentHeight_{};
    bool lastPresentBgra_{};
    std::shared_ptr<SceneExport> sceneExport_;
    struct SceneRenderedView {
        std::weak_ptr<SceneExport> job;
        uint64_t frame{}, index{};
    };
    std::array<SceneRenderedView, 64> sceneViews_{};
    // What the camera has to show beside each frame of people and cars that went to the host.
    // The picture being made may hold an older one than the last: the title places them once
    // a tick, and asks for the camera later in it.
    struct StagedView {
        uint64_t lease{}, serial{};
        uint64_t filmIndex{UINT64_MAX};                       // while a film is made
        bool fromMarkers{};
        std::optional<freecam::camera::Pose> pose;            // else
        std::optional<freecam::camera::Pose> recorded;
    };
    std::mutex stagedMutex_;
    std::array<StagedView, 16> stagedViews_{};
    const HostSerial shownSerial_ = resolve_shown_serial();
    void note_staged(StagedView);
    std::optional<StagedView> shown_view(uint64_t lease);
    std::atomic<uint64_t> verifiedViewEpoch_{}, generation_{}, frozenEpoch_{}, lastViewMs_{};
    std::atomic<bool> viewFailed_{};
    uint64_t nextGeneration_{}, cameraGeneration_{};
    unsigned freezeFocus_{};
    std::chrono::steady_clock::time_point previousView_;
    std::mutex viewMutex_;
    freecam::Controller flight_;
    std::atomic<float> flightLookSens_{1.0f}, flightBaseSpeed_{5.0f}, flightSpeedScale_{1.0f},
        flightSmoothing_{1.0f}, pendingFov_{0.0f};
    std::atomic<bool> flightInvertY_{false};
    std::atomic<bool> frozenPreviewing_{false};
    std::atomic<double> frozenPreviewTime_{0.0}, pendingPreviewScrub_{-1.0};
    std::shared_ptr<const FrozenDollyPath> frozenDollyPath_;
    std::vector<ui::Marker> frozenMarkers_;
    ui::Id nextFrozenMarkerId_{};
    double frozenDurationSeconds_{4.0};
    float frozenWorldSpeed_{}; // only while the film is made; 0 again with every freeze
    XiaohuFrozenStep frozenStep_{};
    XiaohuFrozenHold frozenHold_{};
    bool holdsPlayer_{}; // the view thread's own
    bool frozenBannerVisible_{true};
    bool frozen_ui_hovered_{false};
    bool prevKeyM_{false}, prevKeyP_{false}, prevKeyH_{false};
    uint32_t prevPadButtons_{0};
    bool padEdgePrimed_{false};
    StillCaptureHook stillCaptureHook_;
    bool stillCapturePending_{false};
    std::shared_ptr<FrozenExport> frozenExport_;
    std::mutex frozenSampleMutex_;
    ui::Marker flightMarker_{};
    uint64_t sampleGeneration_{};
    // The producer may prepare several camera views ahead of Present.
    struct RenderedView {
        std::weak_ptr<FrozenExport> job;
        uint64_t frame{}, index{};
        bool moving{}; // the world is not yet, or only just, where this picture wants it
    };
    std::array<RenderedView,64> frozenViews_{};
    ui::EditorUi editor_;
    ui::Snapshot model_;
    overlay::HostOverlay overlay_;
    overlay::Overlay content_, flatOverlay_;
    struct PreviewTexture;
    std::unique_ptr<PreviewTexture> previewTexture_, flatTexture_;
    bool picturesAsked_{};
    void show_flat_picture(const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE);
    std::atomic<uint64_t> editingEpoch_{};
    std::atomic<bool> ready_{false};
    std::vector<ui::Command> edits_, dispatching_;
    bool nowLine_ = false; // the line that says how to go on is drawn in this picture
    bool visible_ = false, help_ = false, wants_text_ = false, drawn_ = false;
    uint64_t now_ = 0, session_ = 0, bufferSavedUntil_ = 0, stillSavedUntil_ = 0;
};
}
