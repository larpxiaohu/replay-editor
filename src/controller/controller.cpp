// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "xiaohu_main_view.h"
#include "xiaohu_mod_api_v3.h"
#include <cstring>
#include "editing.hpp"
#include "overlay/cue_composition.hpp"
#include "replay/audio_host.hpp"
#include "imgui.h"
#include "replay_editor/i18n.hpp"
#include "replay/export_progress.hpp"
#include <utility>

namespace replay::controller {
namespace { std::atomic<Controller*> submission_consumer{nullptr}, view_consumer{nullptr}; }
using Action = ui::Action;

std::optional<ExportPlan> Modules::export_plan(const ui::Command& command, ui::Snapshot& model) {
    ExportPlan plan;
    plan.preset = model.exportPreset;
    auto& settings = plan.settings;
    const auto presetFps = exporting::presets.at(static_cast<size_t>(plan.preset)).fps;
    if (presetFps) settings.fpsNumerator = presetFps;
    auto source = playback_export(command, model, settings.fpsNumerator);
    if (!source || !source->duration_us || !source->outputDirectory.is_absolute()) {
        model.status = "Export requires a playback timeline, output directory and rendered-step acknowledgement.";
        return {};
    }
    // Split the calculation so even a large microsecond duration cannot overflow.
    const auto seconds = source->duration_us / 1000000;
    const auto remainder = source->duration_us % 1000000;
    settings.frames = seconds * settings.fpsNumerator + (remainder * settings.fpsNumerator + 999999) / 1000000;
    settings.openPictures = std::move(source->openPictures);
    settings.ffmpeg = std::move(source->ffmpeg);
    settings.audioWav = std::move(source->gameAudioWav);
    settings.codec = exporting::Codec::Ffv1;
    static std::atomic<uint64_t> sequence{};
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const uint64_t stamp = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const auto id = command.action == Action::exportProject ? command.project : command.clip;
    const auto prefix = command.action == Action::exportProject ? L"Project-" : L"Clip-";
    settings.output = source->outputDirectory / (prefix + std::to_wstring(id) + L"-" +
        std::to_wstring(stamp) + L"-" + std::to_wstring(sequence++) + L".mkv");
    plan.clock = std::move(source->clock);
    plan.composition = std::move(source->composition);
    plan.incoming = std::move(source->incoming);
    plan.createOutputDirectory = true;
    return plan;
}

Controller::Controller(std::unique_ptr<Modules> modules, LocalRecordingEpoch epoch, std::filesystem::path root)
    : modules_(std::move(modules)), editing_(root.empty() ? nullptr : std::make_unique<EditingService>(std::move(root))), epoch_(epoch),
      overlay_([](void* ptr, const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE& space) {
          auto& self = *static_cast<Controller*>(ptr);
          return self.prepare(p, space);
      }, this, [](void* ptr, HRESULT hr) noexcept {
          auto& self = *static_cast<Controller*>(ptr);
          const bool capture = self.visible_ && hr == S_OK;
          self.hotkeys_.input.set_context({capture, capture && self.wants_text_});
      }) {}

void Controller::loadSettings(const std::filesystem::path& dll) {
    settingsPath_=dll.parent_path()/L"ReplayEditor.settings";
    const auto result=settings::load(settingsPath_,activeSettings_);
    if (result!=settings::Result::ok && result!=settings::Result::missing)
        model_.status="Settings could not be read. Using defaults.";
    draft_=activeSettings_;
    hotkeys_.input.set_bindings(activeSettings_.bindings);
    i18n::SetActive(i18n::Load(dll.parent_path()/L"ReplayEditor/lang",activeSettings_.language));
    audio::capturePercent.store(activeSettings_.capturePercent);
    audio::previewPercent.store(activeSettings_.previewPercent);
    modules_->exportDefaults.codec = static_cast<exporting::Codec>(activeSettings_.codec);
    modules_->exportDefaults.fpsNumerator = static_cast<unsigned>(activeSettings_.fps);
}

const char* Controller::label(const char* key,const char* fallback) const { return i18n::Tr(key,fallback); }

void Controller::saveSettings() {
    if (settingsWrite_.valid()) return;
    settingsWrite_=std::async(std::launch::async,settings::save,settingsPath_,draft_);
    model_.status="Saving settings...";
}

Controller::~Controller() {
    release_freeze();
    recorder_.reset();
    modules_.reset(); // Join outstanding saves before the picture track is released.
    if (audio_work_) {
        WaitForThreadpoolWorkCallbacks(audio_work_, TRUE);
        CloseThreadpoolWork(audio_work_);
    }
}

bool Controller::attach(const XiaohuModApi& api) {
    if (api.version != XIAOHU_MOD_API_VERSION || api.size < offsetof(XiaohuModApi, on_submitted) ||
        !api.on_present || !api.on_input || !overlay_.attach(api) || !hotkeys_.attach(api)) return false;
    if (epoch_ || modules_->needs_submission()) {
        bool installed = false;
        auto get = reinterpret_cast<XiaohuGetModApi>(GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api"));
        auto* v2 = get ? reinterpret_cast<const XiaohuModApiV2*>(get(2)) : nullptr;
        const bool hasRetirement = v2 && v2->prefix.version == 2;
        if (hasRetirement || (api.size >= offsetof(XiaohuModApi, on_submitted) + sizeof(api.on_submitted) && api.on_submitted)) {
            if (epoch_) pictures_ = std::make_unique<picture::Track>(epoch_);
            if (modules_->needs_submission()) exporter_ = std::make_unique<ExportWorker>();
            submission_consumer.store(this);
            if (hasRetirement) {
                installed = v2->prefix.size >= offsetof(XiaohuModApiV2, on_retired) + sizeof(v2->on_retired) &&
                    v2->on_retired && v2->on_retired([](uint64_t frame, int32_t success) {
                        safety::guard([&] {
                            if (auto* self = submission_consumer.load()) {
                                if (self->pictures_) self->pictures_->retired(frame, success != 0);
                                if (self->exporter_) self->exporter_->retired(frame, success != 0);
                            }
                        });
                    });
            } else installed = api.on_submitted([](uint64_t frame, void* queue) {
                safety::guard([&] {
                if (auto* self = submission_consumer.load()) {
                    auto* direct = static_cast<ID3D12CommandQueue*>(queue);
                    if (self->pictures_) self->pictures_->submitted(frame, direct);
                    if (self->exporter_) self->exporter_->submitted(frame, direct);
                }
                });
            }) != 0;
            if (!installed) { submission_consumer.store(nullptr); exporter_.reset(); pictures_.reset(); }
            else if (pictures_) modules_->bind_pictures(*pictures_);
        }
        modules_->submission_available(installed);
    }
    if (api.on_audio && audio::attach_audio(&api) && epoch_) {
        // Ring allocation and clearing must not run on the presenter or mixer.
        audio_work_ = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* ptr, PTP_WORK) {
            auto& self = *static_cast<Controller*>(ptr);
            std::lock_guard lock(self.audio_mutex_);
            safety::guard([&] {
                const auto current = self.epoch_();
                if (self.armed_audio_epoch_ == current) return;
                audio::host_capture().set_local_session(current != 0);
                self.armed_audio_epoch_ = current;
            });
        }, this, nullptr);
    }
    auto discover = reinterpret_cast<XiaohuGetModApi>(GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api"));
    auto* v3 = discover ? reinterpret_cast<const XiaohuModApiV3*>(discover(3)) : nullptr;
    if (v3 && v3->prefix.prefix.version == 3 && v3->prefix.prefix.size >= sizeof(*v3) &&
        v3->on_pre_view && api.set_clock) {
        view_consumer.store(this);
        if (v3->on_pre_view([](uint64_t frame, XiaohuViewPose* pose) noexcept -> int32_t {
            auto* self = view_consumer.load();
            if (!self || !pose || !self->ready_.load()) return 0;
            if (safety::disabled.load()) {
                self->generation_.store(0);
                self->hotkeys_.input.capture_flight(0);
                if (self->frozenEpoch_.load() && self->clock_(0,0)) self->frozenEpoch_.store(0);
                return 0;
            }
            try { return self->frozen_view(frame, *pose); }
            catch (...) { self->viewFailed_.store(true); return 0; }
        })) clock_=api.set_clock;
    }
    auto register_view = reinterpret_cast<XiaohuOnMainView>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_on_main_view_v1"));
    if (!clock_ && register_view) register_view([](XiaohuMainView* p, void* user) noexcept -> int32_t {
        auto& self = *static_cast<Controller*>(user);
        if (!p || p->size < sizeof(*p) || !self.ready_.load(std::memory_order_acquire)) return 0;
        try {
            freecam::camera::Viewport view{};
            std::memcpy(view.matrix, p->matrix, sizeof(view.matrix));
            std::memcpy(view.planes_fov_aspect, p->planes_fov_aspect, sizeof(view.planes_fov_aspect));
            freecam::Input input{p->mouse_x,p->mouse_y,p->turn_x,p->turn_y,p->roll,p->forward,
                p->right,p->up,p->zoom,bool(p->controls & 1),bool(p->controls & 2),bool(p->controls & 4)};
            if (!self.prepare_view(view, {p->title_sha256,64}, input, {}, p->elapsed_seconds)) return 0;
            std::memcpy(p->matrix, view.matrix, sizeof(view.matrix));
            std::memcpy(p->planes_fov_aspect, view.planes_fov_aspect, sizeof(view.planes_fov_aspect));
            return 1;
        } catch (...) { return 0; }
    }, this);
    ready_.store(true, std::memory_order_release);
    return true;
}

void Controller::visible(bool value) {
    visible_ = value;
    if (!value) hotkeys_.input.set_context({false, false});
}

void Controller::record(bool save) {
    if (!model_.canRecord) {
        model_.status = session_ ? "Entity capture unavailable." : "Recording requires a verified local session.";
        return;
    }
    std::unique_ptr<ClipSink> sink;
    if (save) sink = modules_->new_clip();
    else if (!model_.recording) sink = modules_->new_manual_clip();
    RecordResult result = save ? (sink ? recorder_->save_recent(now_, *sink) : RecordResult::write_failed)
                               : recorder_->toggle_manual(std::move(sink), now_);
    if (!save) model_.recording = recorder_->manual_active();
    switch (result) {
    case RecordResult::ok:
        model_.status = model_.recording && !save ? "Recording." : modules_->save_status();
        if (save && model_.status=="Clip saved.") bufferSavedUntil_=now_+3000000;
        break;
    case RecordResult::empty: model_.status = "No recorded frames."; break;
    case RecordResult::denied: model_.status = "Local recording session changed."; break;
    default: model_.status = "Clip writer unavailable or failed."; break;
    }
}

bool Controller::prepare_view(freecam::camera::Viewport& view, std::string_view digest,
        const freecam::Input& input, const freecam::Settings& settings, float elapsed) {
    bool applied = false;
    safety::guard([&] {
        if (!epoch_ || digest!=freecam::camera::title_hash) return;
        if (auto pose=playback_pose(epoch_())) applied=freecam::camera::apply_override(view,*pose);
    });
    return applied;
}

std::optional<freecam::camera::Pose> Controller::playback_pose(uint64_t epoch) {
    if (!epoch || generation_.load() || resumeNative_.load()) return {};
    if (marker_epoch_.load()==epoch) {
        std::unique_lock lock(marker_mutex_,std::try_to_lock);
        if (lock && marker_epoch_.load()==epoch && marker_pose_) return marker_pose_;
    }
    return editingEpoch_.load()==epoch && editing_ ? editing_->view_pose() : std::nullopt;
}

void Controller::export_selection(const ui::Command& command) {
    if (export_epoch_) { model_.status="Export already running."; return; }
    if (!session_ || !exporter_) {
        model_.status = "Export requires a verified local session and host submission notifications.";
        return;
    }
    if (auto plan = modules_->export_plan(command, model_)) {
        if (generation_.load() && !configure_frozen_export(*plan, command)) return;
        if (command.action == Action::exportProject) plan->settings.audio = model_.projectAudio;
        plan->preset = model_.exportPreset;
        plan->settings.grade = model_.exportGrade;
        const bool uses_pictures = bool(plan->settings.openPictures);
        if (exporter_->start(std::move(*plan))) {
            export_uses_pictures_ = uses_pictures;
            export_progress_.reset();
            export_epoch_ = session_;
            model_.status = "Starting export.";
        } else {
            std::atomic_store(&frozenExport_, std::shared_ptr<FrozenExport>{});
            model_.status = "Export worker is busy.";
        }
    }
}

void Controller::submit(const ui::Command& command) { edits_.push_back(command); }

std::optional<ui::DollyPreview> Controller::dollyPreview() {
    std::optional<ui::DollyPreview> preview;
    evaluate_camera(&preview);
    return preview;
}

std::optional<replay_editor::markers::Sample> Controller::evaluate_camera(
        std::optional<ui::DollyPreview>* preview) {
    namespace markers = replay_editor::markers;
    auto scene = modules_->marker_scene();
    if (!scene.recorded && !scene.target) {
        scene.recorded = model_.recordedCamera;
        scene.context = &model_;
        scene.target = [](void* context, ui::TargetBinding binding, double) -> std::optional<markers::Transform> {
            if (binding.bone) return {};
            for (const auto& target : static_cast<const ui::Snapshot*>(context)->cameraTargets) {
                if (target.entity.id != binding.entity || !target.position) continue;
                const auto& p = *target.position;
                return markers::Transform{{float(p[0]),float(p[1]),float(p[2])}, target.rotation};
            }
            return {};
        };
    }
    return markers::evaluate(model_.markers, model_.playheadSeconds, scene, model_.splineDefaults, preview);
}

void Controller::sample_playback() {
    std::optional<replay_editor::markers::Sample> sample;
    if (session_ && (model_.playing || (export_epoch_ && !export_uses_pictures_)) && !model_.markers.empty()) {
        sample = evaluate_camera();
    }
    marker_epoch_.store(0);
    if (sample) {
        std::unique_lock lock(marker_mutex_, std::try_to_lock);
        if (lock) {
            marker_pose_ = sample->camera;
            marker_epoch_.store(session_);
        }
    }
    modules_->playback_sample(sample);
}

overlay::Ui Controller::prepare(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE& color) {
    if (settingsWrite_.valid() && settingsWrite_.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
        switch (settingsWrite_.get()) {
        case settings::Result::ok: model_.status="Settings saved for next launch."; break;
        case settings::Result::unsupported: model_.status="A different settings file version already exists."; break;
        case settings::Result::invalid: model_.status="Invalid settings. Check key bindings, ranges, and the existing file."; break;
        default: model_.status="Could not write ReplayEditor.settings beside the mod."; break;
        }
    }
    if (!ready_.load(std::memory_order_acquire)) return {};
    if (color == DXGI_COLOR_SPACE_CUSTOM) color = modules_->color_space(p);
    now_ = p.timestamp_ns / 1000;
    const auto current = epoch_ ? epoch_() : 0;
    if (current != session_ && audio_work_) SubmitThreadpoolWork(audio_work_);
    if (current != session_) bufferSavedUntil_ = 0;
    session_ = current;
    if (frozenEpoch_.load() && (!generation_.load() || current != frozenEpoch_.load() || viewFailed_.load() ||
        hotkeys_.input.focus_losses() != freezeFocus_ || !recent_view())) {
        release_freeze();
    }
    bool editsCurrent = !editing_ || editing_->snapshot(model_);
    const auto preset = model_.exportPreset;
    const auto grade = model_.exportGrade;
    bool justSaved=model_.status!="Clip saved.";
    modules_->snapshot(model_);
    if (justSaved && model_.status=="Clip saved.") bufferSavedUntil_=now_+3000000;
    model_.exportPreset = preset;
    model_.exportGrade = grade;
    auto* source = modules_->entities();
    if (source != source_) {
        recorder_.reset();
        model_.recording = false;
        if (source) {
            recorder_.emplace(64u << 20, 1u << 20, epoch_);
            recorder_->set_window_seconds(activeSettings_.bufferSeconds);
        }
        source_ = source;
    }
    model_.canRecord = model_.canSaveBuffer = session_ && source;
    if (recorder_ && source) {
        const auto result = recorder_->tick(now_, *source);
        if (result == RecordResult::write_failed) model_.status = "Recording write failed.";
        model_.recording = recorder_->manual_active();
    }
    const auto dropped = hotkeys_.dispatch(model_, *this);
    dispatching_.clear();
    dispatching_.swap(edits_);
    for (auto it = dispatching_.begin(); it != dispatching_.end(); ++it) {
        auto cmd = *it;
        // Export must observe earlier edits, including Apply mix from the same
        // UI frame. Resume in order after the worker publishes its snapshot.
        if (!editsCurrent && (cmd.action == Action::exportClip || cmd.action == Action::exportProject)) {
            edits_.insert(edits_.begin(), std::make_move_iterator(it),
                          std::make_move_iterator(dispatching_.end()));
            break;
        }
        switch (cmd.action) {
        case Action::toggleEditor:
            if (!visible_) resumeNative_.store(false);
            visible(!visible_);
            break;
        case Action::toggleHelp: help_ = !help_; break;
        case Action::toggleFreecam:
            toggle_freeze();
            break;
        case Action::hideUi: case Action::closeEditor: visible(false); break;
        case Action::toggleRecording: record(false); break;
        case Action::saveBuffer: record(true); break;
        case Action::selectExportPreset:
            if (static_cast<size_t>(cmd.preset) < exporting::presets.size()) model_.exportPreset = cmd.preset;
            break;
        case Action::setExportGrade: model_.exportGrade = cmd.exportGrade; break;
        case Action::exportClip: case Action::exportProject: export_selection(cmd); break;
        case Action::stop:
            if (export_epoch_) exporter_->cancel();
            else if (editing_) { editing_->edit(cmd, model_); editsCurrent=false; }
            else modules_->edit(cmd, model_);
            break;
        case Action::addMarker:
            if (generation_.load()) {
                std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
                if (!lock || sampleGeneration_!=generation_.load()) {
                    model_.status="Waiting for the frozen camera pose.";
                    break;
                }
                cmd.settings=flightMarker_;
            }
            [[fallthrough]];
        default:
            if (cmd.action==Action::togglePlayback || cmd.action==Action::seek ||
                cmd.action==Action::openClip || cmd.action==Action::openSegment) resumeNative_.store(false);
            modules_->edit(cmd, model_);
            if (editing_) { editing_->edit(cmd, model_); editsCurrent=false; }
            break;
        }
    }
    if (dropped) model_.status = "Input queue full. Some shortcuts were dropped.";
    sample_playback();
    if (pictures_) pictures_->record(session_ && (modules_->picture_recording() || (recorder_ && recorder_->active())), p, color);
    if (session_ && epoch_() == session_) modules_->capture_scene(p);
    if (export_epoch_) {
        if (!epoch_ || epoch_() != export_epoch_) exporter_->cancel();
        else if (auto job=std::atomic_load(&frozenExport_)) {
            if (job->generation!=generation_.load()) exporter_->cancel();
            else {
                std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
                std::optional<uint64_t> index;
                if (lock) {
                    const auto& rendered=frozenViews_[p.frame % frozenViews_.size()];
                    if (rendered.frame==p.frame && rendered.job.lock()==job) index=rendered.index;
                    lock.unlock();
                }
                if (index) exporter_->record(p,*index,color);
            }
        }
        else if (auto index = modules_->rendered_index(p)) exporter_->record(p, *index, color);
        exporting::Progress progress{};
        if (exporter_->progress(progress)) {
            export_progress_ = progress;
            switch (progress.phase) {
            case exporting::Phase::Capturing: case exporting::Phase::Encoding: break;
            case exporting::Phase::Complete: model_.status = "Export complete."; export_epoch_ = 0; break;
            case exporting::Phase::Cancelled: model_.status = "Export cancelled."; export_epoch_ = 0; break;
            case exporting::Phase::Failed: model_.status = progress.detail; export_epoch_ = 0; break;
            }
        }
        if (!export_epoch_) std::atomic_store(&frozenExport_, std::shared_ptr<FrozenExport>{});
    }
    bool preview=(visible_ || model_.playing) && model_.activeClip && !export_epoch_;
    editingEpoch_.store(preview ? session_ : 0);
    if (preview && !model_.cues.empty()) {
        auto us=uint64_t(std::llround(model_.playheadSeconds*1000000));
        auto content=overlay::cue_composition(model_.cues,us);
        overlay::IncomingPicture incoming;
        if (!content.transitions.empty() && content.transitions.front().kind==overlay::TransitionKind::Dissolve)
            incoming=modules_->preview_incoming(p,model_);
        if (!content.text.empty() || !content.transitions.empty()) {
            const auto hr=overlay::compose(content_,overlay::host_frame(p,color),content,us,incoming);
            if (FAILED(hr) && hr!=E_PENDING) model_.status="Overlay preview unavailable for this frame.";
        }
    }
    if (!visible_ && !model_.recording && now_ >= bufferSavedUntil_) return {};
    return {this, [](void* ptr, ImGuiIO& io) {
        input::EditorInput::drain(&static_cast<Controller*>(ptr)->hotkeys_.input, io);
    }, [](void* ptr) {
        auto& self = *static_cast<Controller*>(ptr);
        self.editor_.drawCaptureHud(self.model_.recording, self.now_ < self.bufferSavedUntil_, self);
        if (!self.visible_) return;
        self.editor_.draw(self.model_, self);
        if (self.export_epoch_ && self.export_progress_) {
            if (ImGui::Begin("Export progress") && exporting::drawProgress(*self.export_progress_))
                self.exporter_->cancel();
            ImGui::End();
        }
        if (self.help_) {
            if (ImGui::Begin("Replay shortcuts", &self.help_))
                ImGui::TextUnformatted("F2 Editor   F4 Record   Shift+F4 Save replay\nF11 Free camera   Ctrl+E Export");
            ImGui::End();
        }
        self.wants_text_ = ImGui::GetIO().WantTextInput;
    }};
}
}
