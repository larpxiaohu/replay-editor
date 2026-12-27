// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "export_timing.hpp"
#include <chrono>
#include <future>
#include "fence_wait.hpp"
#include "recorded_targets.hpp"
#include "xiaohu_main_view.h"
#include "xiaohu_mod_api_v4.h"
#include "replay/bone_targets.hpp"
#include "replay/director_runtime.hpp"
#include "replay/v4_scene_host.hpp"
#include <cstdio>
#include <cctype>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include "editing.hpp"
#include "overlay/cue_composition.hpp"
#include "overlay/fonts.hpp"
#include "ui/xiaohu_widgets.hpp"
#include "replay/audio_host.hpp"
#include "imgui.h"
#include "replay_editor/i18n.hpp"
#include "replay_editor/first_run.hpp"
#include "replay/export_progress.hpp"
#include <utility>

namespace replay::controller {
namespace {
std::atomic<Controller*> submission_consumer{nullptr}, view_consumer{nullptr}, scene_capture_consumer{nullptr};
void scene_capture_trampoline(const XiaohuSceneSnapshot* snapshot) noexcept {
    if (!snapshot) return;
    safety::guard([&] {
        if (auto* self = scene_capture_consumer.load(std::memory_order_acquire)) {
            self->ingest_scene_snapshot(*snapshot);
        }
    });
}
}
using Action = ui::Action;

struct Controller::PreviewTexture {
    static constexpr unsigned kSlots = 3;
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        Microsoft::WRL::ComPtr<ID3D12Resource> upload;
        unsigned width{}, height{};
        UINT64 fenceValue{};
    };
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvHeap;
    UINT srvStride{};
    std::array<Slot, kSlots> slots{};
    UINT64 serial{};
    unsigned activeSlot{}, nextSlot{}, replacedSlot{};
    bool recorded{}, hasActive{};
    uint64_t uploadedSerial{};

    // The card may still read these. Keep them alive instead of waiting.
    void detach() {
        for (auto& s : slots) { s.texture.Detach(); s.upload.Detach(); }
        srvHeap.Detach();
        fence.Detach();
        queue.Detach();
        device.Detach();
    }

    void clear() {
        if (fence && (recorded || fence->GetCompletedValue() < serial)) detach();
        for (auto& s : slots) s = {};
        srvHeap.Reset();
        fence.Reset();
        queue.Reset();
        device.Reset();
        serial = 0;
        activeSlot = nextSlot = replacedSlot = 0;
        recorded = hasActive = false;
        uploadedSerial = 0;
    }

    ~PreviewTexture() {
        if (!fence || !queue) return;
        bool retired = false;
        safety::guard([&] {
            if (recorded) {
                if (SUCCEEDED(queue->Signal(fence.Get(), ++serial))) recorded = false;
            }
            retired = SUCCEEDED(wait_for_fence(fence.Get(), serial));
        });
        if (!retired) detach();
    }

    bool init(ID3D12Device* dev, ID3D12CommandQueue* q) {
        clear();
        device = dev;
        queue = q;
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            clear();
            return false;
        }
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kSlots;
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvHeap)))) {
            clear();
            return false;
        }
        srvStride = device->GetDescriptorHandleIncrementSize(hd.Type);
        return true;
    }

    void markSubmission() {
        if (!recorded || !queue || !fence) return;
        if (SUCCEEDED(queue->Signal(fence.Get(), ++serial))) {
            slots[activeSlot].fenceValue = serial;
            slots[replacedSlot].fenceValue = serial; // drawn until the frame before
            recorded = false;
        }
    }

    void upload(const XiaohuPresent& p, const ui::MovieFrame* frame) {
        auto* dev = static_cast<ID3D12Device*>(p.device);
        auto* q = static_cast<ID3D12CommandQueue*>(p.queue);
        auto* list = static_cast<ID3D12GraphicsCommandList*>(p.command_list);
        if (recorded) markSubmission();
        if (!frame || !frame->width || !frame->height ||
            frame->rgba.size() < static_cast<size_t>(frame->width) * frame->height * 4 ||
            !dev || !q || !list) {
            if (!frame) { hasActive = false; uploadedSerial = 0; }
            return;
        }
        if (device.Get() != dev || queue.Get() != q) {
            if (!init(dev, q)) return;
        }
        if (hasActive && frame->serial == uploadedSerial) return;
        const unsigned idx = nextSlot % kSlots;
        auto& slot = slots[idx];
        if (slot.fenceValue && fence->GetCompletedValue() < slot.fenceValue) return;

        const UINT rowPitch = (frame->width * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
                              ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        const UINT64 uploadBytes = static_cast<UINT64>(rowPitch) * frame->height;
        bool freshTex = false;
        if (!slot.texture || slot.width != frame->width || slot.height != frame->height) {
            slot.texture.Reset();
            slot.upload.Reset();
            D3D12_HEAP_PROPERTIES defHeap{};
            defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC texDesc{};
            texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            texDesc.Width = frame->width;
            texDesc.Height = frame->height;
            texDesc.DepthOrArraySize = 1;
            texDesc.MipLevels = 1;
            texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            texDesc.SampleDesc.Count = 1;
            if (FAILED(device->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&slot.texture))))
                return;

            D3D12_HEAP_PROPERTIES upHeap{};
            upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC bufDesc{};
            bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bufDesc.Width = uploadBytes;
            bufDesc.Height = 1;
            bufDesc.DepthOrArraySize = 1;
            bufDesc.MipLevels = 1;
            bufDesc.SampleDesc.Count = 1;
            bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(device->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&slot.upload)))) {
                slot.texture.Reset();
                return;
            }
            slot.width = frame->width;
            slot.height = frame->height;
            auto cpu = srvHeap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(idx) * srvStride;
            device->CreateShaderResourceView(slot.texture.Get(), nullptr, cpu);
            freshTex = true;
        }

        void* mapped = nullptr;
        D3D12_RANGE none{0, 0};
        if (FAILED(slot.upload->Map(0, &none, &mapped)) || !mapped) return;
        const size_t srcRowBytes = static_cast<size_t>(frame->width) * 4;
        for (unsigned y = 0; y < frame->height; ++y) {
            std::memcpy(static_cast<uint8_t*>(mapped) + static_cast<size_t>(y) * rowPitch,
                        frame->rgba.data() + static_cast<size_t>(y) * srcRowBytes, srcRowBytes);
        }
        slot.upload->Unmap(0, nullptr);

        if (!freshTex) {
            D3D12_RESOURCE_BARRIER toCopy{};
            toCopy.Transition = {slot.texture.Get(), 0,
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_COPY_DEST};
            list->ResourceBarrier(1, &toCopy);
        }
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = slot.texture.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = slot.upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        src.PlacedFootprint.Footprint.Width = frame->width;
        src.PlacedFootprint.Footprint.Height = frame->height;
        src.PlacedFootprint.Footprint.Depth = 1;
        src.PlacedFootprint.Footprint.RowPitch = rowPitch;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

        D3D12_RESOURCE_BARRIER toSrv{};
        toSrv.Transition = {slot.texture.Get(), 0,
                            D3D12_RESOURCE_STATE_COPY_DEST,
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        list->ResourceBarrier(1, &toSrv);

        replacedSlot = hasActive ? activeSlot : idx;
        activeSlot = idx;
        nextSlot = (idx + 1) % kSlots;
        recorded = true;
        hasActive = true;
        uploadedSerial = frame->serial;
    }

    overlay::IncomingPicture picture() const {
        if (!hasActive || !srvHeap || !slots[activeSlot].texture) return {};
        auto cpu = srvHeap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(activeSlot) * srvStride;
        return {slots[activeSlot].texture.Get(), cpu};
    }

    uint64_t bind(overlay::Overlay& renderer, bool active) const {
        if (!active || !hasActive || !srvHeap || !slots[activeSlot].texture) return 0;
        auto cpu = srvHeap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(activeSlot) * srvStride;
        return renderer.texture(slots[activeSlot].texture.Get(), cpu);
    }
};

std::wstring film_name(const ui::Snapshot& model) {
    std::wstring name;
    for (const auto& project : model.projects)
        if (project.id == model.activeProject) name = std::filesystem::u8path(project.name).native();
    for (auto& letter : name)
        if (letter < 32 || std::wcschr(L"<>:\"/\\|?*", letter)) letter = L'_';
    if (name.size() > 60) name.resize(name[59] >= 0xD800 && name[59] < 0xDC00 ? 59 : 60); // never half a letter
    while (!name.empty() && name.back() == L' ') name.pop_back();
    return name.empty() ? L"Project" : name;
}

std::optional<ExportPlan> Modules::export_plan(const ui::Command& command, ui::Snapshot& model) {
    ExportPlan plan;
    plan.preset = model.exportPreset;
    auto& settings = plan.settings;
    settings = exportDefaults;
    const auto presetFps = exporting::presets.at(static_cast<size_t>(plan.preset)).fps;
    if (presetFps) {
        settings.fpsNumerator = presetFps;
        settings.fpsDenominator = 1;
    }
    if (!settings.fpsNumerator) settings.fpsNumerator = 60;
    if (!settings.fpsDenominator) settings.fpsDenominator = 1;
    auto source = playback_export(command, model, settings.fpsNumerator);
    if (!source || !source->duration_us || !source->outputDirectory.is_absolute()) {
        model.status = "Export requires a playback timeline, output directory and rendered-step acknowledgement.";
        return {};
    }
    // Split the calculation so even a large microsecond duration cannot overflow.
    const auto seconds = source->duration_us / 1000000;
    const auto remainder = source->duration_us % 1000000;
    settings.frames = seconds * settings.fpsNumerator + (remainder * settings.fpsNumerator + 999999) / 1000000;
    // A time-lapse has several recorded pictures for every frame of the film: a real shutter.
    // At normal speed there are none in between, and the encoder blends neighbours instead.
    const bool still = command.action == Action::exportClip && command.value == 1.0;
    if (model.exportSpeed > 1 && !still) exporting::applyShutter(settings);
    settings.openPictures = std::move(source->openPictures);
    settings.framesGraded = source->graded;
    settings.cropSideBars = command.action == Action::exportClip;
    if (!source->ffmpeg.empty()) settings.ffmpeg = std::move(source->ffmpeg);
    settings.audioWav = std::move(source->gameAudioWav);
    settings.chapters.clear();
    if (settings.writeChapters) {
        if (command.action == Action::exportProject && !model.segments.empty()) {
            for (size_t i = 0; i < model.segments.size() && i < source->cutStarts_us.size(); ++i)
                settings.chapters.push_back({source->cutStarts_us[i] / 1000, model.segments[i].name.empty()
                    ? ("Clip " + std::to_string(i + 1)) : replay_editor::first_run::clip_title(model.segments[i].name)});
        } else if (!model.markers.empty()) {
            const double trimIn = std::max(0.0, model.trimStartSeconds);
            const double trimEnd = model.trimEndSeconds > trimIn ? model.trimEndSeconds : 1e9;
            settings.chapters.push_back({0, "Start"});
            for (size_t i = 0; i < model.markers.size(); ++i) {
                const double rel = ExportTiming{trimIn, trimEnd, double(std::max(1, model.exportSpeed)), model.markers}
                    .film(model.markers[i].seconds);
                if (rel > 0.5 && model.markers[i].seconds < trimEnd)
                    settings.chapters.push_back({static_cast<uint64_t>(std::llround(rel * 1000.0)),
                                                 "Marker " + std::to_string(i + 1)});
            }
        }
    }
    settings.output = exporting::exportFile(source->outputDirectory,
        command.action == Action::exportProject ? film_name(model) : L"Clip", settings.codec);
    plan.clock = std::move(source->clock);
    plan.composition = std::move(source->composition);
    plan.incoming = std::move(source->incoming);
    plan.createOutputDirectory = true;
    return plan;
}

Controller::Controller(std::unique_ptr<Modules> modules, LocalRecordingEpoch epoch, std::filesystem::path root)
    : modules_(std::move(modules)), editing_(root.empty() ? nullptr : std::make_unique<EditingService>(std::move(root))), epoch_(epoch),
      sceneCapture_(std::make_unique<scene::SceneCaptureBuffer>()),
      sceneHost_(std::make_unique<scene::V4SceneHost>()),
      directorRuntime_(std::make_unique<director::DirectorRuntime>()),
      overlay_([](void* ptr, const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE& space) {
          auto& self = *static_cast<Controller*>(ptr);
          // A damaged clip or a missing folder must not end the editor for the
          // rest of the session. Give up only when the fault persists.
          try {
              auto ui = self.prepare(p, space);
              self.prepareFaults_ = 0;
              return ui;
          } catch (const std::exception& e) {
              if (++self.prepareFaults_ > 30) throw;
              self.model_.status = e.what();
              if (self.prepareFaults_ == 1) self.log_host("ReplayEditor frame work failed: " + self.model_.status);
              // A lease taken just before the fault has no owner yet.
              if (!self.sceneActive_.load())
                  if (const auto lease = self.sceneHost_->active_lease()) self.sceneHost_->end(lease);
              if (!self.directorActive_.load() && self.directorRuntime_->lease_id()) self.directorRuntime_->teardown();
              return overlay::Ui{};
          }
      }, this, [](void* ptr, HRESULT hr) noexcept {
          auto& self = *static_cast<Controller*>(ptr);
          // S_FALSE is a frame without the window because the card is behind. The
          // window is there again a moment later, so its keys stay its own.
          if (!self.visible_ || FAILED(hr)) self.drawn_ = false;
          else if (hr == S_OK) self.drawn_ = true;
          const bool capture = self.drawn_;
          self.hotkeys_.input.set_context({capture, capture && self.wants_text_});
          const bool frozenUi = !self.visible_ && self.generation_.load() != 0 &&
                                !self.sceneActive_.load() && !self.directorActive_.load() && hr == S_OK;
          self.hotkeys_.input.set_flight_ui_capture(frozenUi, frozenUi && self.frozen_ui_hovered_);
      }, [](void* ptr) noexcept { return static_cast<Controller*>(ptr)->release_after_fault(); }) {
    sceneHost_->set_logger([this](std::string_view msg) { log_host(msg); });
    directorRuntime_->set_logger([this](std::string_view msg) { log_host(msg); });
    director::ensure_default_cast(directorCast_);
}

void Controller::ingest_scene_snapshot(const XiaohuSceneSnapshot& snapshot) noexcept {
    if (ready_.load(std::memory_order_acquire) && sceneCapture_) sceneCapture_->ingest(snapshot);
}

// The safety latch stops every callback, so nothing else would reopen the save
// gate, show the player again or let the clock run. Calls the host directly:
// the editor's own containers may be damaged. Takes none of the editor's locks.
bool Controller::release_after_fault() noexcept {
    if (faultReleaseTries_++ == 0) {
        generation_.store(0);
        sceneFreecam_.store(false);
        directorFreecam_.store(false);
        safety::attempt([&] {
            hotkeys_.input.capture_flight(0);
            hotkeys_.input.set_context({false, false});
        });
        // Wake the export worker. It sees the latch and abandons its job.
        safety::attempt([&] { if (exporter_) exporter_->cancel(); });
        std::array<uint64_t, 4> leases{sceneLease_, 0, 0, 0};
        safety::attempt([&] { if (sceneHost_) leases[1] = sceneHost_->active_lease(); });
        safety::attempt([&] {
            if (!directorRuntime_) return;
            leases[2] = directorRuntime_->lease_id();
            leases[3] = directorRuntime_->probe_lease_id();
        });
        for (size_t i = 0; i < leases.size(); ++i) {
            const auto lease = leases[i];
            if (!lease || std::find(leases.begin(), leases.begin() + i, lease) != leases.begin() + i) continue;
            safety::attempt([&] { if (v4Api_ && v4Api_->scene_exit) v4Api_->scene_exit(lease); });
        }
        sceneActive_.store(false);
        directorActive_.store(false);
        safety::attempt([&] {
            char text[320]{};
            const int size = std::snprintf(text, sizeof(text),
                "ReplayEditor stopped after an internal fault. The game was given back. "
                "Restart the game to use the editor again. Cause: %s.", safety::cause);
            if (hostLog_ && size > 0) hostLog_(text, std::min<size_t>(size, sizeof(text) - 1));
        });
    }
    if (!frozenEpoch_.load()) return true;
    int32_t released = 0;
    safety::attempt([&] { if (clock_) released = clock_(0, 0); });
    if (released) frozenEpoch_.store(0);
    return released || !clock_ || faultReleaseTries_ >= 600;
}

void Controller::apply_active_settings(const settings::Values& values) {
    activeSettings_ = values;
    hotkeys_.input.set_bindings(values.bindings);
    if (!langDir_.empty())
        i18n::SetActive(i18n::Load(langDir_, values.language));
    audio::capturePercent.store(values.capturePercent);
    audio::previewPercent.store(values.previewPercent);
    modules_->exportDefaults.codec = static_cast<exporting::Codec>(values.codec);
    modules_->exportDefaults.fpsNumerator = static_cast<unsigned>(values.fps);
    modules_->exportDefaults.fpsDenominator = 1;
    modules_->exportDefaults.quality = static_cast<exporting::Quality>(values.quality);
    modules_->exportDefaults.motionBlur = static_cast<exporting::MotionBlur>(values.motionBlur);
    modules_->exportDefaults.letterbox = static_cast<exporting::Letterbox>(values.letterbox);
    modules_->exportDefaults.filmGrain = static_cast<exporting::FilmGrain>(values.filmGrain);
    modules_->exportDefaults.writeChapters = values.exportChapters;
    modules_->configure_recording(static_cast<unsigned>(values.bufferSeconds), static_cast<unsigned>(values.bufferMegabytes));
    if (recorder_) {
        recorder_->set_window_seconds(static_cast<unsigned>(values.bufferSeconds));
        recorder_->set_rolling(values.bufferSeconds > 0);
    }
    apply_flight_settings(values);
    apply_scene_budget(values);
    model_.exportCodec = values.codec;
    model_.exportQuality = values.quality;
    model_.exportMotionBlur = values.motionBlur;
    model_.exportLetterbox = values.letterbox;
    model_.exportFilmGrain = values.filmGrain;
    model_.exportChapters = values.exportChapters;
    model_.exportFps = values.fps;
    model_.uiScalePercent = values.uiScalePercent;
    model_.recIndicator = values.recIndicator;
    model_.exportPreset = static_cast<exporting::Preset>(values.exportPreset);
    model_.guideVisible = !values.guideDone;
    overlay::Overlay::set_text(overlay::text_faces(values.language));
}

void Controller::loadSettings(const std::filesystem::path& dll) {
    settingsPath_=dll.parent_path()/L"ReplayEditor.settings";
    langDir_=dll.parent_path()/L"ReplayEditor/lang";
    const auto result=settings::load(settingsPath_,activeSettings_);
    if (result==settings::Result::missing) {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        std::string tag;
        if (GetUserDefaultLocaleName(locale,LOCALE_NAME_MAX_LENGTH))
            for (const wchar_t* p=locale;*p;++p) tag.push_back(*p<128 ? static_cast<char>(*p) : '?');
        activeSettings_.language=settings::choose_language(tag);
    }
    if (result!=settings::Result::ok && result!=settings::Result::missing)
        model_.status="Settings could not be read. Using defaults.";
    // The rolling record costs something every second, so the player switches it on.
    // Test scripts save from it without going through the settings first.
    if (result!=settings::Result::ok && !GetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT",nullptr,0))
        activeSettings_.bufferSeconds=0;
    draft_=activeSettings_;
    apply_active_settings(activeSettings_);
}

const char* Controller::label(const char* key,const char* fallback) const {
    const char* text = i18n::Tr(key,fallback);
    if (!std::strstr(text,"{key_") && !std::strstr(text,"{summary}")) return text;
    // Kept for good: a text handed out stays valid, as Tr's own do.
    return labels_.insert(replay_editor::first_run::without_group(text)).first->c_str();
}

void Controller::saveSettings() {
    if (settings::valid(draft_))
        apply_active_settings(draft_);
    if (settingsWrite_.valid()) { keepSettings_ = true; return; } // written after the one under way
    settingsWrite_=std::async(std::launch::async,settings::save,settingsPath_,draft_);
    model_.status="Saving settings...";
}

Controller::~Controller() {
    ready_.store(false, std::memory_order_release);
    if (scene_capture_work_) {
        WaitForThreadpoolWorkCallbacks(scene_capture_work_, TRUE);
        CloseThreadpoolWork(scene_capture_work_);
        scene_capture_work_ = nullptr;
    }
    if (sceneCaptureRegistered_.exchange(false, std::memory_order_acq_rel)) {
        Controller* expected = this;
        scene_capture_consumer.compare_exchange_strong(expected, nullptr);
        if (unregisterCallback_)
            unregisterCallback_(XIAOHU_SCENE_CAPTURE, reinterpret_cast<uintptr_t>(&scene_capture_trampoline));
    }
    director_teardown();
    exit_scene_replay();
    release_freeze();
    {
        Controller* expected = this;
        view_consumer.compare_exchange_strong(expected, nullptr);
        expected = this;
        submission_consumer.compare_exchange_strong(expected, nullptr);
    }
    recorder_.reset();
    Controller* expected = this;
    submission_consumer.compare_exchange_strong(expected, nullptr);
    modules_.reset(); // Join outstanding saves before the picture track is released.
    if (audio_work_) {
        WaitForThreadpoolWorkCallbacks(audio_work_, TRUE);
        CloseThreadpoolWork(audio_work_);
    }
}

bool Controller::attach(const XiaohuModApi& api) {
    if (api.version != XIAOHU_MOD_API_VERSION || api.size < offsetof(XiaohuModApi, on_submitted) ||
        !api.on_present || !api.on_input || !overlay_.attach(api) || !hotkeys_.attach(api)) return false;
    hostLog_ = api.log;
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
                                if (self->modules_) self->modules_->frame_retired(frame, success != 0);
                            }
                        });
                    });
            } else installed = api.on_submitted([](uint64_t frame, void* queue) {
                safety::guard([&] {
                if (auto* self = submission_consumer.load()) {
                    auto* direct = static_cast<ID3D12CommandQueue*>(queue);
                    if (self->pictures_) self->pictures_->submitted(frame, direct);
                    if (self->exporter_) self->exporter_->submitted(frame, direct);
                    if (self->modules_) self->modules_->frame_submitted(frame, direct);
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
    discoverApi_ = reinterpret_cast<XiaohuGetModApi>(GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_get_mod_api"));
    if (discoverApi_) {
        scene_capture_work_ = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* ptr, PTP_WORK) {
            auto& self = *static_cast<Controller*>(ptr);
            struct ClearQueued {
                std::atomic<bool>& flag;
                ~ClearQueued() { flag.store(false, std::memory_order_release); }
            } clear{self.sceneCaptureWorkQueued_};
            safety::guard([&] {
                if (!self.ready_.load(std::memory_order_acquire) || !self.discoverApi_) return;
                if (!self.sceneWanted_.load()) {
                    if (self.unregisterCallback_ && self.sceneCaptureRegistered_.exchange(false, std::memory_order_acq_rel)) {
                        self.unregisterCallback_(XIAOHU_SCENE_CAPTURE, reinterpret_cast<uintptr_t>(&scene_capture_trampoline));
                        // What it last showed is no longer now.
                        self.sceneCapture_->clear();
                    }
                    return;
                }
                if (self.sceneCaptureRegistered_.load(std::memory_order_acquire)) return;
                auto* v4 = reinterpret_cast<const XiaohuModApiV4*>(
                    self.discoverApi_(XIAOHU_MOD_API_VERSION_4));
                constexpr std::size_t kMinV4Size = offsetof(XiaohuModApiV4, puppet_set_appearance);
                if (v4 && v4->prefix.prefix.prefix.version == XIAOHU_MOD_API_VERSION_4 &&
                    v4->prefix.prefix.prefix.size >= kMinV4Size) {
                    self.try_subscribe_scene_capture(v4);
                }
            });
        }, this, nullptr);
    }
    auto* v2ForUnreg = discoverApi_ ? reinterpret_cast<const XiaohuModApiV2*>(discoverApi_(2)) : nullptr;
    if (v2ForUnreg && v2ForUnreg->prefix.version == 2 &&
        v2ForUnreg->prefix.size >= offsetof(XiaohuModApiV2, unregister_callback) + sizeof(v2ForUnreg->unregister_callback)) {
        unregisterCallback_ = v2ForUnreg->unregister_callback;
    }
    picturePass_ = reinterpret_cast<XiaohuPicturePassV1>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_picture_pass_v1"));
    if (!frozenStep_) frozenStep_ = reinterpret_cast<XiaohuFrozenStep>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_frozen_step_v1"));
    if (!frozenHold_) frozenHold_ = reinterpret_cast<XiaohuFrozenHold>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_frozen_hold_v1"));
    refresh_host_apis(/*allowInlineSubscribe=*/true);
    auto* v3 = discoverApi_ ? reinterpret_cast<const XiaohuModApiV3*>(discoverApi_(3)) : nullptr;
    const XiaohuModApiV3* effectiveV3 = nullptr;
    size_t effectiveV3Size = 0;
    if (v3 && v3->prefix.prefix.version == 3 &&
        v3->prefix.prefix.size >= offsetof(XiaohuModApiV3, on_pre_view) + sizeof(v3->on_pre_view) &&
        v3->on_pre_view) {
        effectiveV3 = v3;
        effectiveV3Size = v3->prefix.prefix.size;
    } else if (v4Api_ && v4Api_->prefix.on_pre_view) {
        effectiveV3 = &v4Api_->prefix;
        effectiveV3Size = sizeof(XiaohuModApiV3);
    }
    if (effectiveV3 && (api.set_clock || v4Api_)) {
        if (effectiveV3Size >= offsetof(XiaohuModApiV3, view_capabilities) + sizeof(effectiveV3->view_capabilities))
            viewCapabilities_ = effectiveV3->view_capabilities;
        if (effectiveV3Size >= sizeof(XiaohuModApiV3) && (effectiveV3->view_capabilities & XIAOHU_VIEW_WITHOUT_TITLE_UI))
            presentWithoutTitleUi_ = effectiveV3->present_without_title_ui;
        view_consumer.store(this);
        if (effectiveV3->on_pre_view([](uint64_t frame, XiaohuViewPose* pose) noexcept -> int32_t {
            auto* self = view_consumer.load();
            if (!self || !pose || !self->ready_.load()) return 0;
            if (safety::disabled.load()) {
                self->generation_.store(0);
                self->sceneFreecam_.store(false);
                self->hotkeys_.input.capture_flight(0);
                if (self->frozenEpoch_.load() && self->clock_ && self->clock_(0,0)) self->frozenEpoch_.store(0);
                return 0;
            }
            int32_t applied = 0;
            safety::guard([&] {
                try {
                    if (!self->frozen_view(frame, *pose)) return;
                    if (self->presentWithoutTitleUi_) self->presentWithoutTitleUi_();
                    applied = 1;
                } catch (const std::exception&) { self->viewFailed_.store(true); }
            });
            return applied;
        })) {
            hasPreView_ = true;
            if (api.set_clock) clock_ = api.set_clock;
        }
    }
    // The v3 host routes this subscription to its title publisher when
    // installed, including hosts that attach the title after loading mods.
    auto register_view = hasPreView_ ? nullptr : reinterpret_cast<XiaohuOnMainView>(
        GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_on_main_view_v1"));
    if (register_view) register_view([](XiaohuMainView* p, void* user) noexcept -> int32_t {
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
    char scriptBuf[32768];
    const DWORD scriptLen = GetEnvironmentVariableA("REPLAY_EDITOR_TEST_SCRIPT", scriptBuf, sizeof(scriptBuf));
    if (scriptLen > 0 && scriptLen < sizeof(scriptBuf)) {
        scriptLog_ = api.log;
        if (auto commands = parse_camera_script({scriptBuf, scriptLen});
            commands && (!camera_script_needs_v3(*commands) || hasPreView_)) {
            cameraScript_ = std::move(*commands);
        } else if (scriptLog_) {
            constexpr char message[] = "Camera test script refused: invalid schedule or v3 camera unavailable.";
            scriptLog_(message,sizeof(message)-1);
        }
    }
    // Test runs only. Frame numbers cannot be known ahead (a loading screen shows
    // anything from 1,400 to 15,000 frames), so a run may hand its steps in as a
    // file once the world is up; their frame 0 is the frame that finds the file.
    wchar_t goBuf[1024];
    const DWORD goLen = GetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT_GO", goBuf, DWORD(std::size(goBuf)));
    if (goLen > 0 && goLen < std::size(goBuf)) {
        scriptLog_ = api.log;
        scriptFile_ = std::wstring_view(goBuf, goLen);
        // The view callback reads earlier commands on another thread: never reallocate.
        cameraScript_.reserve(maxScriptCommands);
    }
    ready_.store(true, std::memory_order_release);
    return true;
}

void Controller::take_script_file(uint64_t frame) {
    if (frame % 4) return;
    std::error_code ec;
    if (!std::filesystem::exists(scriptFile_, ec) || ec) return;
    std::string text;
    {
        std::ifstream in(scriptFile_, std::ios::binary);
        if (!in) return; // Still being written.
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Only a file that is gone counts as taken, or the steps would run for ever.
    if (!std::filesystem::remove(scriptFile_, ec) || ec) return;
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    const auto commands = parse_camera_script(text);
    const char* why = !commands ? "invalid" :
        camera_script_needs_v3(*commands) && !hasPreView_ ? "no_camera" :
        cameraScript_.size() + commands->size() > cameraScript_.capacity() ? "too_many" : nullptr;
    if (why) {
        log_script("TEST script fail present=" + std::to_string(frame) + " why=" + why);
        return;
    }
    cameraScript_.insert(cameraScript_.end(), commands->begin(), commands->end());
    scriptDelayFrames_ = frame;
    log_script("TEST script ok present=" + std::to_string(frame) + " steps=" + std::to_string(commands->size()));
}

void Controller::visible(bool value) {
    visible_ = value;
    if (value) return;
    hotkeys_.input.set_context({false, false});
    hotkeys_.input.cancel_key_capture();
}

bool Controller::record(bool save) {
    if (!model_.canRecord) {
        model_.status = session_ ? "Entity capture unavailable." : "Recording requires a verified local session.";
        return false;
    }
    if (save && !model_.canSaveBuffer) {
        model_.status = "The replay buffer is off. Switch it on in Replay Settings.";
        return false;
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
        return true;
    case RecordResult::empty: model_.status = "No recorded frames."; break;
    case RecordResult::denied: model_.status = "Local recording session changed."; break;
    default: model_.status = "Clip writer unavailable or failed."; break;
    }
    return false;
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

bool Controller::project_media_ready(const ui::Command& command) {
    std::vector<std::filesystem::path> files;
    for (const auto& segment : model_.segments)
        files.push_back(editing_->root() / L"clips" / std::filesystem::u8path(segment.name).filename());
    const auto covered = [&] {
        const auto& media = modules_->projectMedia;
        return media && std::all_of(files.begin(), files.end(), [&](const auto& file) { return media->count(file) != 0; });
    };
    if (covered()) return true;
    if (!mediaJob_.valid())
        mediaJob_ = std::async(std::launch::async, [files] { return load_project_media(files); });
    // Small clips are read at once. The game never waits longer than two frames for the rest.
    if (mediaJob_.wait_for(std::chrono::milliseconds(30)) == std::future_status::ready) {
        modules_->projectMedia = mediaJob_.get();
        if (covered()) return true;
        mediaJob_ = std::async(std::launch::async, [files] { return load_project_media(files); });
    }
    waitingExport_ = command;
    model_.status = "Reading the clips of the project.";
    return false;
}

void Controller::continue_waiting_export() {
    if (!mediaJob_.valid() || mediaJob_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    if (!waitingExport_) { (void)mediaJob_.get(); return; } // Cancelled meanwhile: let the clips go.
    modules_->projectMedia = mediaJob_.get();
    const auto command = *waitingExport_;
    waitingExport_.reset();
    if (command.project == model_.activeProject) export_selection(command);
    else {
        modules_->projectMedia.reset();
        model_.status = "Another project was opened, so nothing was exported.";
    }
}

bool Controller::export_selection(const ui::Command& command) {
    // Camera keys live in the 3D clip only. Its recorded picture would come out
    // without them, so the export goes into the clip by itself.
    const bool segmentUsesPicture = command.segment && std::any_of(model_.segments.begin(), model_.segments.end(),
        [&](const ui::Segment& seg) { return seg.id == command.segment && !seg.useSceneReplay; });
    const bool into3d = command.action == Action::exportClip && !sceneActive_.load() && !frozenEpoch_.load() && !export_epoch_ &&
        !segmentUsesPicture && cameraKeyCount(model_) && model_.clipHasSceneTrack && sceneHost_->supports_playback();
    if (into3d && !enter_scene_replay()) return false;
    const bool project = command.action == Action::exportProject && command.project &&
        command.project == model_.activeProject && !model_.segments.empty();
    if (project && !export_epoch_ && session_ && exporter_ && editing_ && !project_media_ready(command)) return true;
    resumeNative_.store(false); // the window may have been closed while the clips were read
    const bool started = start_export(command);
    // It went in for the film only, so it comes out again with it.
    if (into3d) {
        auto job = std::atomic_load(&sceneExport_);
        if (started && job) job->ownsTemporaryLease = true;
        else if (!started) {
            const auto why = model_.status;
            exit_scene_replay();
            model_.status = why;
        }
    }
    modules_->projectMedia.reset();
    return started;
}

bool Controller::start_export(const ui::Command& command) {
    if (sceneActive_.load() && command.action == Action::exportClip)
        return export_scene_clip();
    if (command.action == Action::exportProject && model_.activeProject && !model_.segments.empty()) {
        const bool any3d = std::any_of(model_.segments.begin(), model_.segments.end(),
            [](const ui::Segment& seg) { return seg.useSceneReplay; });
        if (any3d) return export_mixed_project();
    }
    if (export_epoch_) { model_.status="Export already running."; return false; }
    if (!session_ || !exporter_) {
        model_.status = "Export requires a verified local session and host submission notifications.";
        return false;
    }
    if (auto plan = modules_->export_plan(command, model_)) {
        if (command.action == Action::exportProject) plan->settings.audio = model_.projectAudio;
        plan->preset = model_.exportPreset;
        plan->settings.grade = model_.exportGrade;
        // Only a Frozen Shot films its own path; the Director's camera flies, too.
        if (frozenEpoch_.load() && generation_.load() && !sceneActive_.load() && !directorActive_.load()) {
            if (!configure_frozen_export(*plan, command)) return false;
            plan->settings.framesGraded = false;
            grade_under_titles(*plan, false);
        }
        const bool uses_pictures = bool(plan->settings.openPictures);
        const auto plannedOutput = plan->settings.output;
        if (exporter_->start(std::move(*plan))) {
            export_uses_pictures_ = uses_pictures;
            export_progress_.reset();
            exportWarningLogged_ = false;
            export_epoch_ = session_;
            exportOutput_ = plannedOutput;
            model_.status = "Starting export.";
            return true;
        } else {
            std::atomic_store(&frozenExport_, std::shared_ptr<FrozenExport>{});
            model_.status = "Export worker is busy.";
        }
    }
    return false;
}

void Controller::submit(const ui::Command& command) { edits_.push_back(command); }

std::optional<ui::DollyPreview> Controller::dollyPreview() {
    std::optional<ui::DollyPreview> preview;
    evaluate_camera(&preview);
    return preview;
}

// Only while flying freely: from the path's own camera the line would run through the eye.
bool Controller::shows_camera_path() const {
    if (!showCameraPath_ || export_epoch_ || shotPreview_.load() || !generation_.load()) return false;
    if (sceneActive_.load()) return sceneFreecam_.load() && model_.markers.size() > 1;
    return model_.frozen.active && !frozenPreviewing_.load() && frozenMarkers_.size() > 1;
}

const ui::CameraPath* Controller::cameraPath() {
    if (!shows_camera_path()) return nullptr;
    const bool scene = sceneActive_.load();
    std::optional<freecam::camera::Pose> view, recorded;
    if (scene) {
        std::lock_guard lock(sceneCameraMutex_);
        view = lastSceneFreecamPose_;
        recorded = sceneRecordedCamera_;
    } else {
        std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
        if (lock && sampleGeneration_ == generation_.load()) {
            auto eye = flightMarker_;
            eye.seconds = 0;
            if (const auto sample = replay_editor::markers::evaluate({eye}, 0, {})) view = sample->camera;
        }
    }
    if (view) cameraPath_.path().view = *view;
    const auto kept = cameraPath_.path().view;
    const auto track = scene ? sceneTrack_ : nullptr;
    SceneTrackResolver resolver(track.get(), recorded, &cameraPathTargets_);
    // A key that rides on somebody looks around its moment, as far as it is smoothed.
    const bool rides = track && CameraPathBuilder::rides(model_.markers);
    const double reach = CameraPathBuilder::reach(model_.markers);
    const auto* path = cameraPath_.update(scene ? model_.markers : frozenMarkers_, model_.splineDefaults, track.get(),
        [&](double seconds) { return rides ? resolver.scene(seconds) : replay_editor::markers::Scene{}; },
        [&](double seconds) {
            if (!rides || !editing_ || track->ready(uint64_t(std::max(0., seconds) * 1e6), uint64_t(reach * 1e6))) return true;
            editing_->read_scene(seconds, reach);
            return false;
        });
    if (!path) return nullptr;
    cameraPath_.path().view = kept;
    cameraPath_.path().playheadSeconds = scene ? model_.playheadSeconds : frozenPreviewTime_.load();
    return path;
}

std::optional<replay_editor::markers::Sample> Controller::evaluate_camera(
        std::optional<ui::DollyPreview>* preview) {
    namespace markers = replay_editor::markers;
    auto scene = modules_->marker_scene();
    std::shared_ptr<const tracks::SceneTrack> activeTrack = sceneTrack_;
    if (!activeTrack && editing_) activeTrack = editing_->active_scene_track();
    std::optional<freecam::camera::Pose> recFallback;
    {
        std::lock_guard lock(sceneCameraMutex_);
        recFallback = sceneRecordedCamera_;
    }
    SceneTrackResolver trackResolver(activeTrack.get(), recFallback, &lastValidTargetTransforms_);
    if (sceneActive_.load() && activeTrack && !activeTrack->empty()) {
        scene = trackResolver.scene(model_.playheadSeconds);
    } else if (!scene.recorded && !scene.target) {
        if (activeTrack && !activeTrack->empty()) {
            scene = trackResolver.scene(model_.playheadSeconds);
            if (!scene.recorded && model_.recordedCamera) scene.recorded = model_.recordedCamera;
        } else {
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
    }
    std::optional<replay_editor::markers::Sample> out;
    if (!model_.markers.empty()) {
        out = markers::evaluate(model_.markers, model_.playheadSeconds, scene, model_.splineDefaults, preview);
    } else if (sceneActive_.load() && sceneTargetMode_ != ui::Camera::recorded && sceneTarget_.entity) {
        ui::Marker live{};
        live.id = 1;
        live.seconds = model_.playheadSeconds;
        live.camera = sceneTargetMode_;
        live.fieldOfView = 60.f;
        if (sceneTargetMode_ == ui::Camera::attached) {
            live.attach = sceneTarget_;
            live.position[0] = 0.0f;
            live.position[1] = -1.2f;
            live.position[2] = 0.15f;
        } else if (sceneTargetMode_ == ui::Camera::lookAt) {
            live.lookAt = sceneTarget_;
            if (scene.recorded) {
                live.position[0] = scene.recorded->position.x;
                live.position[1] = scene.recorded->position.y;
                live.position[2] = scene.recorded->position.z;
            } else {
                live.attach = {sceneTarget_.entity, 0};
                live.position[0] = 0.0f;
                live.position[1] = -2.5f;
                live.position[2] = 0.5f;
            }
        }
        std::vector<ui::Marker> single{live};
        out = markers::evaluate(single, model_.playheadSeconds, scene, model_.splineDefaults, preview);
    }
    if (trackResolver.has_warning() && trackResolver.warning_key() != lastTargetWarnKey_) {
        lastTargetWarnKey_ = trackResolver.warning_key();
        log_host("ReplayEditor camera warning: " + trackResolver.warning());
    }
    return out;
}

Controller::HostSerial Controller::resolve_shown_serial() noexcept {
    const auto host = GetModuleHandleW(nullptr);
    return host ? reinterpret_cast<HostSerial>(GetProcAddress(host, "xiaohu_scene_shown_serial_v1")) : nullptr;
}

void Controller::note_staged(StagedView view) {
    std::lock_guard lock(stagedMutex_);
    auto& slot = stagedViews_[view.serial % stagedViews_.size()];
    slot = std::move(view);
}

std::optional<Controller::StagedView> Controller::shown_view(uint64_t lease) {
    const auto serial = shownSerial_ ? shownSerial_() : 0;
    if (!serial || !lease) return {};
    std::lock_guard lock(stagedMutex_);
    const auto& view = stagedViews_[serial % stagedViews_.size()];
    if (view.serial != serial || view.lease != lease) return {};
    return view;
}

void Controller::sample_playback() {
    std::optional<replay_editor::markers::Sample> sample;
    const bool hasLiveSceneTarget = sceneActive_.load() &&
        sceneTargetMode_ != ui::Camera::recorded && sceneTarget_.entity != 0;
    const bool wantsMarker = session_ &&
        (model_.playing || sceneActive_.load() || (export_epoch_ && !export_uses_pictures_)) &&
        (!model_.markers.empty() || hasLiveSceneTarget);
    if (wantsMarker) {
        sample = evaluate_camera();
    }
    if (sample) {
        model_.sceneActiveFocusMeters = sample->focusMeters;
        model_.sceneActiveBlurPercent = sample->blurPercent;
        model_.sceneActiveShakePercent = sample->shakePercent;
        model_.sceneActiveSpeedPercent = sample->speedPercent;
        const auto pose = sceneActive_.load()
            ? replay_editor::markers::apply_shake(*sample, model_.playheadSeconds)
            : sample->camera;
        lastValidMarkerPose_ = pose;
        std::unique_lock lock(marker_mutex_, std::try_to_lock);
        if (lock) {
            marker_pose_ = pose;
            marker_epoch_.store(session_);
        }
    } else if (wantsMarker && sceneActive_.load() && lastValidMarkerPose_ &&
               replay_editor::camera::valid(*lastValidMarkerPose_)) {
        if (lastTargetWarnKey_ != "hold_last_valid_pose") {
            lastTargetWarnKey_ = "hold_last_valid_pose";
            log_host("ReplayEditor camera warning: marker target unresolved at t=" +
                     std::to_string(model_.playheadSeconds) + "; holding last valid pose");
        }
        std::unique_lock lock(marker_mutex_, std::try_to_lock);
        if (lock) {
            marker_pose_ = *lastValidMarkerPose_;
            marker_epoch_.store(session_);
        }
    } else {
        marker_epoch_.store(0);
        if (sceneActive_.load()) {
            model_.sceneActiveFocusMeters = 5.0f;
            model_.sceneActiveBlurPercent = 0.0f;
            model_.sceneActiveShakePercent = 0.0f;
            model_.sceneActiveSpeedPercent = model_.playbackPercent;
        }
    }
    store_live_focus(sample);
    modules_->playback_sample(sample);
}

bool Controller::try_subscribe_scene_capture(const XiaohuModApiV4* v4) noexcept {
    if (!v4 || !(v4->scene_capabilities & XIAOHU_SCENE_ENTITY_CAPTURE) || !v4->on_scene_capture)
        return false;
    if (sceneCaptureRegistered_.load(std::memory_order_acquire))
        return true;
    scene_capture_consumer.store(this, std::memory_order_release);
    // Bounded per recording-cost envelope: 30 Hz; ask for all 48 rigs when the host
    // supports crowds/props (48 pose slots, an older one gives its 32) so player + nearby peds + nearby vehicles get skeletons.
    const uint32_t maxPoseEntities =
        (v4->scene_capabilities & XIAOHU_SCENE_CROWDS_AND_PROPS) ? 48u : 9u;
    if (v4->on_scene_capture(&scene_capture_trampoline, 30, maxPoseEntities)) {
        sceneCaptureRegistered_.store(true, std::memory_order_release);
        return true;
    }
    Controller* expected = this;
    scene_capture_consumer.compare_exchange_strong(expected, nullptr);
    return false;
}

void Controller::refresh_host_apis(bool allowInlineSubscribe) {
    if (!discoverApi_) return;
    auto* v4 = reinterpret_cast<const XiaohuModApiV4*>(discoverApi_(XIAOHU_MOD_API_VERSION_4));
    constexpr std::size_t kMinV4Size = offsetof(XiaohuModApiV4, puppet_set_appearance);
    if (v4 && v4->prefix.prefix.prefix.version == XIAOHU_MOD_API_VERSION_4 &&
        v4->prefix.prefix.prefix.size >= kMinV4Size) {
        const bool apiChanged = (v4 != v4Api_);
        v4Api_ = v4;
        if (apiChanged) {
            if (directorActive_.load()) director_teardown();
            if (sceneActive_.load()) exit_scene_replay();
            sceneHost_->set_api(v4);
            directorRuntime_->set_api(v4);
            directorHostWeathersLoaded_ = false;
            directorKnownPropsAsked_ = false;
        }
        if (!unregisterCallback_ && v4->prefix.prefix.unregister_callback)
            unregisterCallback_ = v4->prefix.prefix.unregister_callback;
        if (v4->prefix.view_capabilities)
            viewCapabilities_ = v4->prefix.view_capabilities;
        if (!presentWithoutTitleUi_ &&
            (v4->prefix.view_capabilities & XIAOHU_VIEW_WITHOUT_TITLE_UI) &&
            v4->prefix.present_without_title_ui) {
            presentWithoutTitleUi_ = v4->prefix.present_without_title_ui;
        }
        if ((v4->scene_capabilities & XIAOHU_SCENE_ENTITY_CAPTURE) && v4->on_scene_capture && sceneWanted_.load() &&
            !sceneCaptureRegistered_.load(std::memory_order_acquire)) {
            if (allowInlineSubscribe) {
                if (try_subscribe_scene_capture(v4)) {
                    modules_->bind_scene_capture(*sceneCapture_);
                    sceneCaptureBound_ = true;
                }
            } else if (scene_capture_work_) {
                const uint64_t nowMs = GetTickCount64();
                if (nowMs >= nextSceneRetryMs_ &&
                    !sceneCaptureWorkQueued_.exchange(true, std::memory_order_acq_rel)) {
                    nextSceneRetryMs_ = nowMs + 250;
                    SubmitThreadpoolWork(scene_capture_work_);
                }
            }
        }
    } else if (v4Api_) {
        if (directorActive_.load()) director_teardown();
        if (sceneActive_.load()) exit_scene_replay();
        v4Api_ = nullptr;
        sceneHost_->set_api(nullptr);
        directorRuntime_->set_api(nullptr);
        directorHostWeathersLoaded_ = false;
    }
    if (!v4Api_ || !(viewCapabilities_ & XIAOHU_VIEW_TITLE_PUBLISHER)) {
        auto* v3 = reinterpret_cast<const XiaohuModApiV3*>(discoverApi_(3));
        if (v3 && v3->prefix.prefix.version == 3 &&
            v3->prefix.prefix.size >= offsetof(XiaohuModApiV3, view_capabilities) + sizeof(v3->view_capabilities)) {
            viewCapabilities_ = v3->view_capabilities;
            if (!presentWithoutTitleUi_ && v3->prefix.prefix.size >= sizeof(XiaohuModApiV3) &&
                (v3->view_capabilities & XIAOHU_VIEW_WITHOUT_TITLE_UI) &&
                v3->present_without_title_ui) {
                presentWithoutTitleUi_ = v3->present_without_title_ui;
            }
        }
    }
}

// A clip without a 3D recording has nothing to stand in the world: its recorded picture is
// shown over the game, under the titles.
void Controller::show_flat_picture(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE color) {
    const bool wanted = editing_ && session_ && model_.activeClip && !model_.sceneTrack && !model_.clipHasSceneTrack &&
        !export_epoch_ && (!generation_.load() || filmFlat_) && !directorActive_.load() && (!sceneActive_.load() || filmFlat_) &&
        (visible_ || model_.playing);
    if (wanted != picturesAsked_) {
        picturesAsked_ = wanted;
        ui::Command ask{Action::showPictures};
        ask.value = wanted;
        editing_->edit(ask, model_);
    }
    if (!wanted || !model_.flatPicture) {
        if (flatTexture_) flatTexture_->upload(p, nullptr);
        return;
    }
    if (!flatTexture_) flatTexture_ = std::make_unique<PreviewTexture>();
    flatTexture_->upload(p, model_.flatPicture.get());
    const auto picture = flatTexture_->picture();
    if (!picture.resource) return;
    overlay::Composition whole; // a dissolve at its very end is the other picture alone
    whole.transitions.push_back({overlay::TransitionKind::Dissolve, 0, 1});
    overlay::compose(flatOverlay_, overlay::host_frame(p, color), whole, 1, picture);
}

overlay::Ui Controller::prepare(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE& color) {
    sceneSteppedThisFrame_ = false;
    directorSteppedThisFrame_ = false;
    if (settingsWrite_.valid() && settingsWrite_.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
        const bool quiet = std::exchange(quietSettings_, false);
        switch (settingsWrite_.get()) {
        case settings::Result::ok: if (!quiet) model_.status="Settings saved and applied."; break;
        case settings::Result::unsupported: model_.status="A different settings file version already exists."; break;
        case settings::Result::invalid: model_.status="Invalid settings. Check key bindings, ranges, and the existing file."; break;
        default: model_.status="Could not write ReplayEditor.settings beside the mod."; break;
        }
    }
    if (!ready_.load(std::memory_order_acquire)) return {};
    if (p.width && p.height) {
        lastPresentWidth_ = p.width;
        lastPresentHeight_ = p.height;
        hotkeys_.input.set_surface(p.width, p.height);
        const auto fmt = static_cast<DXGI_FORMAT>(p.format);
        lastPresentBgra_ = (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    }
    if (color == DXGI_COLOR_SPACE_CUSTOM) color = modules_->color_space(p);
    now_ = p.timestamp_ns / 1000;
    const auto current = epoch_ ? epoch_() : 0;
    const bool needApiRefresh = (current != session_) ||
        !v4Api_ || (v4Api_->scene_capabilities == 0) ||
        ((v4Api_->scene_capabilities & XIAOHU_SCENE_ENTITY_CAPTURE) && sceneWanted_.load() &&
         !sceneCaptureRegistered_.load(std::memory_order_acquire)) ||
        !(viewCapabilities_ & XIAOHU_VIEW_TITLE_PUBLISHER);
    if (needApiRefresh) refresh_host_apis(/*allowInlineSubscribe=*/false);
    if (sceneCaptureRegistered_.load(std::memory_order_acquire) && !sceneCaptureBound_) {
        modules_->bind_scene_capture(*sceneCapture_);
        sceneCaptureBound_ = true;
    }
    if (current != session_ && audio_work_) SubmitThreadpoolWork(audio_work_);
    if (current != session_) {
        bufferSavedUntil_ = 0;
        stillSavedUntil_ = 0;
    }
    const auto previousSession = session_;
    session_ = current;
    if (frozenEpoch_.load() && (!generation_.load() || current != frozenEpoch_.load() || viewFailed_.load() ||
        hotkeys_.input.focus_losses() != freezeFocus_ || !recent_view())) {
        release_freeze();
    }
    if (sceneActive_.load() && (!current || current != sceneEpoch_.load())) {
        scene_lost("3D Replay lease lost; falling back to picture playback.");
    }
    if (directorActive_.load() && (!current || current != directorEpoch_.load())) {
        director_teardown();
    }
    bool editsCurrent = !editing_ || editing_->snapshot(model_);
    // The editor's own thread moves the playhead every 16 ms by its clock; taken as it stands,
    // one picture gets no step and the next one two. Each picture shows its own moment.
    if (editing_ && sceneActive_.load() && !std::atomic_load(&sceneExport_) && model_.playing &&
        !model_.film.waiting && model_.playbackPercent > 0 &&
        model_.playedAt != std::chrono::steady_clock::time_point{}) {
        const double since = std::chrono::duration<double>(std::chrono::steady_clock::now() - model_.playedAt).count();
        if (since > 0)
            model_.playheadSeconds = std::max(model_.playedFrom, std::min(model_.trimEndSeconds,
                replay_editor::markers::source_time_at_output(model_.markers, model_.playedFrom,
                    model_.trimEndSeconds, std::min(since, 0.25) * model_.playbackPercent * .01)));
    }
    if (model_.activeClip != lastObservedClipId_) {
        lastObservedClipId_ = model_.activeClip;
        sceneFailureNotice_.clear();
    }
    if (sceneActive_.load() && !std::atomic_load(&sceneExport_) &&
        (model_.activeClip != sceneClipId_ || (model_.activeProject && model_.activeSegment != sceneSegmentId_)) &&
        !follow_film_clip()) {
        exit_scene_replay();
    }
    update_film(editsCurrent);
    model_.hostHasSceneReplay = sceneHost_->supports_playback();
    model_.sceneHostPuppetCap = static_cast<int>(sceneHost_ ? sceneHost_->max_host_puppets() : 64u);
    model_.sceneReplayActive = sceneActive_.load();
    model_.showCameraPath = showCameraPath_;
    model_.sceneFreecamActive = sceneFreecam_.load();
    model_.sceneTargetMode = sceneTargetMode_;
    model_.sceneTarget = sceneTarget_;
    model_.sceneHasTitlePublisher = (viewCapabilities_ & XIAOHU_VIEW_TITLE_PUBLISHER) != 0;
    if (!model_.hostHasSceneReplay)
        model_.sceneNotice = "Host lacks 3D scene playback capability; using picture playback.";
    else if (model_.activeClip && !model_.clipHasSceneTrack)
        model_.sceneNotice = "Clip has no 3D scene track (ETRK v2); using picture playback.";
    else if (!sceneFailureNotice_.empty())
        model_.sceneNotice = sceneFailureNotice_;
    else
        model_.sceneNotice.clear();
    const auto preset = model_.exportPreset;
    const auto grade = model_.exportGrade;
    const bool rolling = session_ && activeSettings_.bufferSeconds > 0;
    modules_->recording_clock(now_, rolling, recorder_ && recorder_->manual_active());
    // Nobody looks at the scene: stop copying it at once, and after two seconds have
    // the host stop gathering it.
    // Test steps keep it going until three seconds after the last one, so a run can measure the idle editor.
    if (scriptCursor_ < cameraScript_.size()) scriptLastWaiting_ = now_;
    const bool sceneWanted = rolling || model_.recording || visible_ || directorActive_.load() ||
        (!cameraScript_.empty() && now_ - scriptLastWaiting_ < 3000000);
    sceneCapture_->set_wanted(sceneWanted);
    sceneCapture_->set_staged(directorActive_.load());
    if (sceneWanted) {
        sceneUnwantedSince_ = 0;
        sceneWanted_.store(true);
    } else if (!sceneUnwantedSince_) {
        sceneUnwantedSince_ = now_;
    } else if (now_ - sceneUnwantedSince_ > 2000000 && sceneCaptureRegistered_.load(std::memory_order_acquire) &&
               unregisterCallback_ && scene_capture_work_ &&
               !sceneCaptureWorkQueued_.exchange(true, std::memory_order_acq_rel)) {
        sceneWanted_.store(false);
        SubmitThreadpoolWork(scene_capture_work_);
    }
    // Back in the game with a clip still open in the closed editor: what was decoded of it goes.
    if (visible_ || sceneActive_.load() || model_.playing || export_epoch_) clipUnusedSince_ = 0;
    else if (!clipUnusedSince_) clipUnusedSince_ = now_;
    else if (clipUnusedSince_ != UINT64_MAX && now_ - clipUnusedSince_ > 2000000) {
        clipUnusedSince_ = UINT64_MAX;
        if (editing_) editing_->forget_scene();
    }
    if (hostLog_ && modules_->recording_news()) {
        char cost[96];
        std::snprintf(cost, sizeof(cost), " present_us_mean=%.1f present_us_most=%.0f",
                      recordTicks_ ? recordUsTotal_ / double(recordTicks_) : 0.0, recordUsMost_);
        log_host("Replay Editor recording: " + modules_->recording_stats() + cost);
        recordUsTotal_ = recordUsMost_ = 0;
        recordTicks_ = 0;
    }
    bool justSaved=model_.status!="Clip saved.";
    modules_->snapshot(model_);
    drain_save_events(p.frame);
    drain_still_events();
    if (justSaved && model_.status=="Clip saved.") bufferSavedUntil_=now_+3000000;
    model_.exportPreset = preset;
    model_.exportGrade = grade;
    model_.exportCodec = static_cast<int>(modules_->exportDefaults.codec);
    model_.exportQuality = static_cast<int>(modules_->exportDefaults.quality);
    model_.exportMotionBlur = static_cast<int>(modules_->exportDefaults.motionBlur);
    model_.exportLetterbox = static_cast<int>(modules_->exportDefaults.letterbox);
    model_.exportFilmGrain = static_cast<int>(modules_->exportDefaults.filmGrain);
    model_.exportChapters = modules_->exportDefaults.writeChapters;
    model_.exportFps = static_cast<int>(modules_->exportDefaults.fpsNumerator);
    model_.uiScalePercent = activeSettings_.uiScalePercent;
    model_.recIndicator = activeSettings_.recIndicator;
    model_.helpVisible = help_;
    auto* source = modules_->entities();
    if (source != source_) {
        recorder_.reset();
        model_.recording = false;
        if (source) {
            recorder_.emplace(64u << 20, 1u << 20, epoch_);
            recorder_->set_window_seconds(static_cast<unsigned>(activeSettings_.bufferSeconds));
            recorder_->set_rolling(activeSettings_.bufferSeconds > 0);
        }
        source_ = source;
    }
    model_.canRecord = session_ && source;
    model_.canSaveBuffer = model_.canRecord && activeSettings_.bufferSeconds > 0;
    // While a clip stands around the player the street is empty and they are hidden. The replay
    // buffer keeps what was played before instead of that.
    const bool standsInClip = sceneActive_.load() && !(recorder_ && recorder_->manual_active());
    if (recorder_ && source && !standsInClip) {
        LARGE_INTEGER began, ended, rate;
        QueryPerformanceCounter(&began);
        const auto result = recorder_->tick(now_, *source);
        QueryPerformanceCounter(&ended);
        if (result != RecordResult::idle && QueryPerformanceFrequency(&rate)) {
            const double us = double(ended.QuadPart - began.QuadPart) * 1e6 / double(rate.QuadPart);
            recordUsTotal_ += us;
            recordUsMost_ = std::max(recordUsMost_, us);
            ++recordTicks_;
        }
        if (result == RecordResult::write_failed) model_.status = "Recording write failed.";
        if (result == RecordResult::world_changed)
            model_.status = "The game loaded: the recording ended there and is being saved.";
        model_.recording = recorder_->manual_active();
    }
    update_frozen_snapshot();
    if (!scriptFile_.empty() && scriptCursor_ >= cameraScript_.size()) take_script_file(p.frame);
    // The Director's lists copy the live scene; closed, nobody reads them. A model that is being
    // tried may hold a scene of its own, which ends only when it is asked about.
    const bool directorWanted = visible_ || directorActive_.load() ||
        (directorRuntime_ && directorRuntime_->validation_in_progress()) || scriptCursor_ < cameraScript_.size() || !edits_.empty() || !directorSeen_;
    directorSeen_ = true;
    if (directorWanted) {
        director_refresh_catalog();
        director_update_snapshot();
    }
    if (scriptCursor_ < cameraScript_.size()) run_camera_script(p.frame, editsCurrent);
    update_first_use(previousSession);
    poll_frozen_shortcuts();
    poll_scene_shortcuts();
    poll_director_shortcuts();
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
        // On the film page the key for Play plays the film, not the one clip that lies open.
        if (cmd.action == Action::togglePlayback && !cmd.value && !cmd.project && visible_ && model_.activeProject && editor_.onFilmPage()) {
            const bool plays = model_.film.playing || model_.playing;
            cmd.action = plays ? Action::stopFilm : Action::playFilm;
            cmd.project = model_.activeProject;
            cmd.value = plays || model_.film.seconds >= model_.film.length - .05 ? 0 : model_.film.seconds;
        }
        switch (cmd.action) {
        case Action::toggleEditor:
            if (!visible_) {
                resumeNative_.store(false);
                toastUntil_ = 0;
                leaveAfterExport_ = false; // they are back
                if (shotPreview_.load()) stop_shot();
                visible(true);
            } else leave_editor(!sceneFreecam_.load() && !directorFreecam_.load());
            break;
        case Action::toggleHelp: help_ = !help_; break;
        case Action::toggleFreecam:
        {
            const bool was = generation_.load() != 0;
            const bool frozen = frozenEpoch_.load() && !sceneActive_.load() && !directorActive_.load();
            // A clip that plays on would hold the camera it is flown with.
            if (!was && !sceneActive_.load() && model_.playing && model_.activeClip)
                edit_now({Action::togglePlayback, 0, 0, -1.}, editsCurrent);
            toggle_freeze();
            if (!was && !visible_ && !generation_.load()) say(model_.status);
            // Behind the open window neither mouse nor pad would steer it.
            if (!was && visible_ && generation_.load()) {
                directorWindowBack_ = directorActive_.load() || sceneActive_.load();
                visible(false);
                if (directorWindowBack_) hint_way_back(); // a Frozen Shot has its keys in the picture
            }
            // "Back to the game" in the window of the Frozen Shot: not into the editor behind it.
            if (was && frozen && visible_ && !generation_.load()) visible(false);
            break;
        }
        case Action::hideUi:
            // In a Frozen Shot the same key folds its controls away and back.
            if (!visible_ && model_.frozen.active) { frozenBannerVisible_ = !frozenBannerVisible_; break; }
            directorWindowBack_ = false; // hidden is what they asked for
            visible(false);
            hint_way_back();
            break;
        case Action::closeEditor: leave_editor(true); break;
        case Action::toggleRecording: {
            const bool was = model_.recording;
            if (!was && filmOn_) stop_film(false);
            const bool ok = record(false);
            if (ok && was) { saving_ = true; savingUntil_ = now_ + 60000000; }
            // They want to play now, not look at a menu. Nor is there anything to record while a
            // clip stands around them: its people are left out, and the live ones are hidden.
            if (ok && !was && (visible_ || sceneActive_.load())) leave_editor(true);
            else if (ok && !was && model_.activeClip)
                edit_now({Action::togglePlayback, 0, 0, -1.}, editsCurrent); // it would hold the camera of what is recorded
            if (!ok && !visible_) say(model_.status);
            break;
        }
        case Action::saveBuffer:
            if (!record(true) && !visible_) say(model_.status);
            break;
        case Action::selectExportPreset:
            if (static_cast<size_t>(cmd.preset) < exporting::presets.size()) {
                model_.exportPreset = cmd.preset;
                activeSettings_.exportPreset = draft_.exportPreset = static_cast<int>(cmd.preset);
                keepSettings_ = true;
            }
            break;
        case Action::setExportGrade: model_.exportGrade = cmd.exportGrade; break;
        case Action::setLiveLook: model_.liveLook = cmd.value != 0; break;
        case Action::setExportOptions:
            keepSettings_ = true;
            if (cmd.exportSpeed >= 1) model_.exportSpeed = std::min(cmd.exportSpeed, 240);
            if (cmd.exportCodec >= 0 && static_cast<size_t>(cmd.exportCodec) < std::size(settings::codecs)) {
                modules_->exportDefaults.codec = static_cast<exporting::Codec>(cmd.exportCodec);
                activeSettings_.codec = cmd.exportCodec;
                draft_.codec = cmd.exportCodec;
            }
            if (cmd.exportQuality >= 0 && static_cast<size_t>(cmd.exportQuality) < std::size(settings::qualities)) {
                modules_->exportDefaults.quality = static_cast<exporting::Quality>(cmd.exportQuality);
                activeSettings_.quality = cmd.exportQuality;
                draft_.quality = cmd.exportQuality;
            }
            if (cmd.exportMotionBlur >= 0 && static_cast<size_t>(cmd.exportMotionBlur) < std::size(settings::motionBlurs)) {
                modules_->exportDefaults.motionBlur = static_cast<exporting::MotionBlur>(cmd.exportMotionBlur);
                activeSettings_.motionBlur = cmd.exportMotionBlur;
                draft_.motionBlur = cmd.exportMotionBlur;
            }
            if (cmd.exportLetterbox >= 0 && static_cast<size_t>(cmd.exportLetterbox) < std::size(settings::letterboxes)) {
                modules_->exportDefaults.letterbox = static_cast<exporting::Letterbox>(cmd.exportLetterbox);
                activeSettings_.letterbox = cmd.exportLetterbox;
                draft_.letterbox = cmd.exportLetterbox;
            }
            if (cmd.exportFilmGrain >= 0 && static_cast<size_t>(cmd.exportFilmGrain) < std::size(settings::filmGrains)) {
                modules_->exportDefaults.filmGrain = static_cast<exporting::FilmGrain>(cmd.exportFilmGrain);
                activeSettings_.filmGrain = cmd.exportFilmGrain;
                draft_.filmGrain = cmd.exportFilmGrain;
            }
            if (cmd.exportChapters >= 0) {
                const bool ch = cmd.exportChapters != 0;
                modules_->exportDefaults.writeChapters = ch;
                activeSettings_.exportChapters = ch;
                draft_.exportChapters = ch;
            }
            break;
        case Action::saveStill:
            if (sceneActive_.load() || model_.frozen.active || directorActive_.load()) {
                stillCapturePending_ = true;
            } else {
                cmd.exportGrade = model_.exportGrade;
                if (editing_) { editing_->edit(cmd, model_); editsCurrent = false; }
                else modules_->edit(cmd, model_);
            }
            break;
        case Action::enterSceneReplay: enter_scene_replay(); break;
        case Action::playFilm: play_film(cmd.value); editsCurrent = false; break;
        case Action::stopFilm:
            if (!filmOn_ && model_.playing) edit_now({Action::togglePlayback, 0, 0, -1.}, editsCurrent); // one clip of it plays
            stop_film(true);
            editsCurrent = false;
            break;
        case Action::exitSceneReplay: exit_scene_replay(); break;
        case Action::exportSceneClip: export_scene_clip(); break;
        case Action::setSceneTarget:
            sceneTargetMode_ = cmd.settings.camera;
            sceneTarget_ = cmd.settings.attach;
            if (!sceneTarget_.entity) sceneTargetMode_ = ui::Camera::recorded;
            break;
        case Action::applySceneFreecamToMarker: {
            if (!generation_.load() || !cmd.marker) break;
            ui::Marker poseCopy{};
            {
                std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
                if (!lock || sampleGeneration_ != generation_.load()) {
                    model_.status = "Waiting for the free camera pose.";
                    break;
                }
                poseCopy = flightMarker_;
            }
            for (const auto& m : model_.markers) {
                if (m.id != cmd.marker) continue;
                ui::Marker updated = m;
                SceneTrackResolver resolver(sceneTrack_.get(), {}, &lastValidTargetTransforms_);
                if (!replay_editor::markers::take_view(updated, poseCopy.position, poseCopy.rotationDegrees,
                        poseCopy.fieldOfView, resolver.scene(model_.playheadSeconds), model_.playheadSeconds)) {
                    model_.status = "The actor this key rides on is not here at this moment.";
                    break;
                }
                ui::Command change{Action::changeMarker, cmd.clip, m.id, 0.0, updated, cmd.project, cmd.segment};
                modules_->edit(change, model_);
                if (editing_) { editing_->edit(change, model_); editsCurrent = false; }
                model_.status = "Applied free camera pose to marker.";
                break;
            }
            break;
        }
        case Action::toggleCameraPath:
            showCameraPath_ = cmd.value ? cmd.value > 0 : !showCameraPath_;
            model_.showCameraPath = showCameraPath_;
            break;
        case Action::focusActor: {
            const ui::Id targetActor = cmd.actor ? cmd.actor : model_.selectedActor;
            modules_->edit(cmd, model_);
            if (editing_) { editing_->edit(cmd, model_); editsCurrent = false; }
            double targetTime = model_.playheadSeconds;
            for (const auto& a : model_.sceneActors) {
                if (a.id == targetActor) {
                    if (targetTime < a.firstSeconds || targetTime > a.lastSeconds)
                        targetTime = std::clamp(a.firstSeconds, model_.trimStartSeconds,
                            model_.trimEndSeconds > model_.trimStartSeconds ? model_.trimEndSeconds : a.lastSeconds);
                    break;
                }
            }
            if (sceneActive_.load() && targetActor) focus_scene_actor(targetActor, targetTime);
            break;
        }
        case Action::exportClip: case Action::exportProject: export_selection(cmd); break;
        case Action::stop:
            if (waitingExport_) { waitingExport_.reset(); model_.status = "Export cancelled."; }
            else if (export_epoch_) exporter_->cancel();
            else if (editing_) { editing_->edit(cmd, model_); editsCurrent=false; }
            else modules_->edit(cmd, model_);
            break;
        case Action::addMarker:
            if (generation_.load() && cmd.settings.camera == ui::Camera::recorded &&
                !cmd.settings.lookAt.entity && !cmd.settings.attach.entity) {
                std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
                if (!lock || sampleGeneration_!=generation_.load()) {
                    model_.status="Waiting for the frozen camera pose.";
                    break;
                }
                cmd.settings=flightMarker_;
                // Keys set in flight join into one move.
                cmd.settings.blend=ui::Blend::film;
                cmd.settings.film.emplace();
            }
            [[fallthrough]];
        default:
            if (dispatch_first_use(cmd, editsCurrent)) break;
            if (dispatch_frozen_action(cmd)) break;
            if (director_dispatch_action(cmd)) break;
            if (cmd.action==Action::togglePlayback || cmd.action==Action::seek ||
                cmd.action==Action::openClip || cmd.action==Action::openSegment ||
                cmd.action==Action::addMarker || cmd.action==Action::changeMarker ||
                cmd.action==Action::setMarkers) {
                resumeNative_.store(false);
                if (sceneActive_.load()) {
                    std::lock_guard lock(sceneCameraMutex_);
                    sceneFocusPose_.reset();
                }
            }
            modules_->edit(cmd, model_);
            if (editing_) { editing_->edit(cmd, model_); editsCurrent=false; }
            lastEditUs_ = now_;
            break;
        }
    }
    if (dropped) model_.status = "Input queue full. Some shortcuts were dropped.";
    update_frozen_snapshot();
    // First of all that is drawn: stills and films take the picture with it.
    picture_focus(p, color);
    if (stillCapturePending_) {
        stillCapturePending_ = false;
        bool captured = false;
        if (stillCaptureHook_) {
            captured = stillCaptureHook_(p, color, model_);
            if (captured) stillSavedUntil_ = now_ + 3000000;
        } else if (modules_->still_capture_available()) {
            captured = modules_->request_still_capture(p, color, model_);
        }
        if (!captured && model_.status.empty()) model_.status = "Still capture is not available in this build.";
    }
    if (sceneActive_.load() && !std::atomic_load(&sceneExport_) && !sceneSteppedThisFrame_) {
        step_scene_replay(model_.playheadSeconds, false);
    }
    if (directorActive_.load() && !directorSteppedThisFrame_) {
        director_step();
    }
    if (directorActionRecording_ && !model_.recording) {
        directorActionRecording_ = false;
    }
    if (directorWanted || visible_ || directorActive_.load()) {
        director_refresh_catalog();
        director_update_snapshot();
    }
    sample_playback();
    if (sceneActive_.load() && !std::atomic_load(&sceneExport_) && sceneSteppedThisFrame_) {
        StagedView staged{sceneLease_, sceneHost_->interactive_serial()};
        staged.fromMarkers = marker_epoch_.load() == session_ && marker_pose_;
        if (staged.fromMarkers) staged.pose = marker_pose_;
        else {
            std::lock_guard lock(sceneCameraMutex_);
            staged.pose = sceneRecordedCamera_;
        }
        note_staged(std::move(staged));
    }
    if (pictures_) pictures_->record(session_ && !standsInClip && (modules_->picture_recording() || (recorder_ && recorder_->active())), p, color);
    if (session_ && epoch_() == session_) modules_->capture_scene(p);
    continue_waiting_export();
    if (export_epoch_) {
        if (!epoch_ || epoch_() != export_epoch_)
            exporter_->stop("The game loaded another session, so the export ended early.");
        else if (auto sjob = std::atomic_load(&sceneExport_)) {
            if (!sceneActive_.load() || sceneLease_ != sjob->sceneLease) {
                exporter_->stop("The 3D replay was closed, so the export ended early.");
            } else {
                const uint64_t idx = sjob->index.load();
                size_t curSegIdx = SIZE_MAX;
                const auto* curSeg = sjob->segment_for(idx, &curSegIdx);
                if (curSeg && curSeg->is3d && sjob->appliedIndex == idx && idx < sjob->totalFrames &&
                    p.frame > sjob->appliedAtPresent && p.frame > sjob->lastRecordedPresent) {
                    bool viewMatched = !hasPreView_;
                    if (hasPreView_) {
                        std::unique_lock lock(frozenSampleMutex_, std::try_to_lock);
                        if (lock) {
                            const auto& rendered = sceneViews_[p.frame % sceneViews_.size()];
                            if (rendered.frame == p.frame && rendered.job.lock() == sjob && rendered.index == idx)
                                viewMatched = true;
                        }
                        // Should the host never name the frame, the film goes on as it did before.
                        if (shownSerial_ && p.frame > sjob->appliedAtPresent + 60) viewMatched = true;
                    }
                    if (viewMatched && sjob->settlingIndex != idx) {
                        sjob->settlingIndex = idx;
                        sjob->settled = 0;
                    }
                    if (viewMatched && sjob->settled++ >= filmSettle_ && film_focus_ready()) {
                        exporter_->record(p, idx, color);
                        sjob->lastRecordedPresent = p.frame;
                    }
                }
                const uint64_t nextIdx = sjob->index.load();
                size_t nextSegIdx = SIZE_MAX;
                const auto* nextSeg = sjob->segment_for(nextIdx, &nextSegIdx);
                if (nextSeg && nextSeg->is3d && nextIdx < sjob->totalFrames && sjob->appliedIndex != nextIdx) {
                    if (!nextSeg->sceneTrack || nextSeg->sceneTrack->empty()) {
                        exporter_->stop("A clip of this film has no 3D recording.");
                    } else {
                        const bool segSwitched = (sjob->activeSegIdx != nextSegIdx);
                        if (segSwitched) {
                            sceneHost_->reset_interactive();
                            sceneHost_->set_prop_motion(nextSeg->sceneTrack->prop_motion());
                            // The clip before keeps its recording, for it may come once more, but
                            // not what was decoded of it: twenty clips of a street are gigabytes.
                            if (sjob->activeSegIdx < sjob->segments.size())
                                if (const auto& over = sjob->segments[sjob->activeSegIdx].sceneTrack; over && over != nextSeg->sceneTrack)
                                    over->forget_decoded();
                            sjob->activeSegIdx = nextSegIdx;
                            std::lock_guard lock(sceneCameraMutex_);
                            sjob->lastValidPose.reset(); // Belongs to the clip before.
                        }
                        const double t = sjob->source_time_for(*nextSeg, nextIdx);
                        const uint64_t tUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(t * 1e6)));
                        tracks::Frame frameData;
                        bool cut = false;
                        if (!nextSeg->sceneTrack->sample_at(tUs, frameData, &cut)) {
                            exporter_->stop("The 3D recording could not be read at " + std::to_string(t) + " s.");
                        } else {
                            {
                                std::lock_guard lock(sceneCameraMutex_);
                                sjob->recordedCamera = frameData.camera;
                            }
                            tracks::apply_world(frameData, nextSeg->world, nextSeg->firstClock);
                            const auto pinned = pinned_scene_actors(&nextSeg->markers);
                            {
                                // Before the host gets it: its tick may take it at once.
                                StagedView staged{sjob->sceneLease, sceneHost_->interactive_serial() + 1, nextIdx};
                                staged.recorded = frameData.camera;
                                note_staged(std::move(staged));
                            }
                            const auto res = sceneHost_->step_interactive(
                                frameData, tUs, segSwitched || nextIdx == nextSeg->startFrame || cut,
                                current_scene_focus(), pinned);
                            if (res == scene::V4SceneHost::StepResult::ready) {
                                sjob->pendingStartMs = 0;
                                sjob->appliedIndex = nextIdx;
                                sjob->appliedAtPresent = p.frame;
                                if (!sjob->isProjectExport) model_.playheadSeconds = t;
                            } else if (res == scene::V4SceneHost::StepResult::pending) {
                                const uint64_t nowMs = GetTickCount64();
                                if (!sjob->pendingStartMs) sjob->pendingStartMs = nowMs;
                                else if (nowMs - sjob->pendingStartMs >= sceneReadyTimeoutMs_) {
                                    exporter_->stop("The game did not bring back the people and cars of the scene in time.");
                                }
                            } else if (res == scene::V4SceneHost::StepResult::failed) {
                                const auto sum = sceneHost_->summary();
                                sceneFailureNotice_ = "3D Replay puppets failed (" +
                                    std::to_string(sum.failed ? sum.failed : sum.total) + " of " +
                                    std::to_string(sum.total) + ") during 3D export.";
                                exporter_->stop(sceneFailureNotice_);
                            }
                        }
                    }
                }
            }
        }
        else if (auto job=std::atomic_load(&frozenExport_)) {
            if (job->generation!=generation_.load()) exporter_->stop("The frozen shot was closed, so the export ended early.");
            else {
                std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
                std::optional<uint64_t> index;
                if (lock) {
                    const auto& rendered=frozenViews_[p.frame % frozenViews_.size()];
                    if (rendered.frame==p.frame && rendered.job.lock()==job && !rendered.moving) index=rendered.index;
                    lock.unlock();
                }
                if (index && job->settlingIndex!=*index) {
                    job->settlingIndex=*index;
                    job->settled=0;
                }
                if (index && job->settled++>=filmSettle_ && film_focus_ready()) exporter_->record(p,*index,color);
            }
        }
        else if (auto index = modules_->rendered_index(p)) exporter_->record(p, *index, color);
        exporting::Progress progress{};
        std::filesystem::path outputPath;
        if (exporter_->progress(progress, &outputPath)) {
            export_progress_ = progress;
            if (progress.phase == exporting::Phase::Complete && !progress.note.empty())
                log_host("ReplayEditor export: " + progress.note);
            auto log_export_terminal = [&](const char* legacy, const char* phase, bool ok) {
                if (!scriptLog_) return;
                const auto resolved = outputPath.empty() ? exportOutput_ : outputPath;
                const auto pathStr = resolved.u8string();
                const auto suffix = pathStr.empty() ? std::string{} : " output=" + pathStr;
                log_script("Camera test script at Present " + std::to_string(p.frame) + " " + legacy + suffix);
                lastExportPhase_ = phase;
                lastExportOutput_ = resolved;
                const auto each = std::max(1u, progress.subSamples);
                lastExportFrames_ = progress.frames / each;
                lastExportTotal_ = progress.total / each;
                lastExportEncoder_ = progress.encoder.empty() ? "none" : progress.encoder;
                std::replace(lastExportEncoder_.begin(), lastExportEncoder_.end(), ' ', '_');
                std::error_code ec;
                bool exists = false;
                uint64_t bytes = 0;
                std::string stillField;
                if (!resolved.empty()) {
                    if (std::filesystem::is_directory(resolved, ec) && !ec) {
                        const auto png = resolved / L"000001.png";
                        if (std::filesystem::is_regular_file(png, ec) && !ec) {
                            exists = true;
                            bytes = std::filesystem::file_size(png, ec);
                            if (ec) bytes = 0;
                            stillField = " still=" + png.u8string();
                        }
                    } else if (std::filesystem::is_regular_file(resolved, ec) && !ec) {
                        exists = true;
                        bytes = std::filesystem::file_size(resolved, ec);
                        if (ec) bytes = 0;
                    }
                }
                std::string line = std::string("TEST export_done ") + (ok ? "ok" : "fail") +
                    " present=" + std::to_string(p.frame) +
                    " phase=" + phase +
                    " frames=" + std::to_string(lastExportFrames_) +
                    " total=" + std::to_string(lastExportTotal_) +
                    " exists=" + (exists ? "1" : "0") +
                    " bytes=" + std::to_string(bytes) +
                    " encoder=" + lastExportEncoder_ +
                    stillField + suffix;
                if (!ok && !progress.detail.empty()) line += " detail=" + progress.detail;
                else if (ok && !progress.detail.empty()) line += " warning=" + progress.detail;
                log_script(line);
            };
            if (!exportWarningLogged_ && !progress.detail.empty() &&
                (progress.phase == exporting::Phase::Capturing || progress.phase == exporting::Phase::Encoding ||
                 progress.phase == exporting::Phase::Complete)) {
                exportWarningLogged_ = true;
                log_host("ReplayEditor export warning: " + progress.detail);
                if (progress.phase != exporting::Phase::Complete)
                    model_.status = "Export warning: " + progress.detail;
            }
            switch (progress.phase) {
            case exporting::Phase::Capturing: case exporting::Phase::Encoding: break;
            case exporting::Phase::Complete:
                model_.status = progress.detail.empty() ? "Export complete."
                    : ("Export complete. Warning: " + progress.detail);
                if (!progress.note.empty()) model_.status += " " + progress.note;
                model_.finishedExport = outputPath.u8string();
                export_epoch_ = 0;
                model_.exportedOnce = true;
                if (!activeSettings_.guideDone) {
                    activeSettings_.guideDone = draft_.guideDone = true; // the list stays until it is closed
                    keepSettings_ = true;
                }
                if (!visible_) toast(label("now.done", "Your video is ready. You find it under Finished Movies."), 8);
                if (editing_) editing_->request_scan();
                log_export_terminal("Export complete.", "complete", true);
                exportOutput_.clear();
                break;
            case exporting::Phase::Cancelled:
                model_.status = "Export cancelled.";
                export_epoch_ = 0;
                log_export_terminal("Export cancelled.", "cancelled", true);
                exportOutput_.clear();
                break;
            case exporting::Phase::Failed:
                model_.status = progress.detail;
                say(model_.status); // with the editor open, too: the page shows it below its fold
                model_.finishedExport = progress.file.u8string();
                if (editing_) editing_->request_scan();
                log_host("ReplayEditor export failed: " + progress.detail);
                export_epoch_ = 0;
                log_export_terminal(("Export failed: " + progress.detail).c_str(), "failed", false);
                exportOutput_.clear();
                break;
            }
        }
        if (!export_epoch_) {
            std::atomic_store(&frozenExport_, std::shared_ptr<FrozenExport>{});
            auto finishedScene = std::atomic_exchange(&sceneExport_, std::shared_ptr<SceneExport>{});
            if (finishedScene && finishedScene->ownsTemporaryLease) {
                const std::string savedStatus = model_.status;
                exit_scene_replay();
                if (!savedStatus.empty()) model_.status = savedStatus;
            } else if (finishedScene && finishedScene->isProjectExport && sceneActive_.load() && sceneTrack_) {
                // The film ended on another clip: bring back the people and props of the open one.
                sceneHost_->reset_interactive();
                sceneHost_->set_prop_motion(sceneTrack_->prop_motion());
                lastSceneTimeUs_ = UINT64_MAX;
            }
        }
    }
    if (sceneActive_.load()) {
        const auto sum = sceneHost_->summary();
        model_.scenePuppetsTotal = static_cast<uint32_t>(sum.total);
        model_.scenePuppetsReady = static_cast<uint32_t>(sum.ready);
        model_.scenePuppetsPending = static_cast<uint32_t>(sum.pending);
        model_.scenePuppetsFailed = static_cast<uint32_t>(sum.failed);
    } else {
        model_.scenePuppetsTotal = 0;
        model_.scenePuppetsReady = 0;
        model_.scenePuppetsPending = 0;
        model_.scenePuppetsFailed = 0;
    }
    model_.sceneHostPuppetCap = static_cast<int>(sceneHost_ ? sceneHost_->max_host_puppets() : 64u);
    model_.sceneReplayActive = sceneActive_.load();
    model_.showCameraPath = showCameraPath_;
    model_.sceneFreecamActive = sceneFreecam_.load();
    model_.sceneTargetMode = sceneTargetMode_;
    model_.sceneTarget = sceneTarget_;
    bool preview=(visible_ || model_.playing) && model_.activeClip && !export_epoch_ &&
        !directorActive_.load() && !model_.frozen.active && !model_.activeMovie;
    editingEpoch_.store(preview ? session_ : 0);
    show_flat_picture(p, color);
    // The look colours the picture and leaves titles alone. Only a clip that fades in is a
    // picture itself, and has to be there first.
    bool coloured=false;
    if (preview && !model_.cues.empty()) {
        auto us=uint64_t(std::llround(model_.playheadSeconds*1000000));
        auto content=overlay::cue_composition(model_.cues,us);
        const auto frame=overlay::host_frame(p,color);
        if (frame.buffer) {
            const auto size=frame.buffer->GetDesc();
            content.visible=film_part(double(size.Width),size.Height);
        }
        overlay::IncomingPicture incoming;
        if (!content.transitions.empty() && content.transitions.front().kind==overlay::TransitionKind::Dissolve) {
            incoming=modules_->preview_incoming(p,model_);
            // Without the next clip's picture the preview shows this clip alone, and its titles.
            if (!incoming.resource || !incoming.srv.ptr) content.transitions.clear();
        }
        if (!incoming.resource) { picture_look(p, color, true); coloured=true; }
        if (!content.text.empty() || !content.transitions.empty()) {
            const auto hr=overlay::compose(content_,frame,content,us,incoming);
            if (FAILED(hr) && hr!=E_PENDING) model_.status="Overlay preview unavailable for this frame.";
        }
    }
    if (!coloured) picture_look(p, color, true);
    picture_look(p, color, false);
    if (visible_ && model_.activeMovie && model_.moviePreview) {
        if (!previewTexture_) previewTexture_ = std::make_unique<PreviewTexture>();
        previewTexture_->upload(p, model_.moviePreview.get());
    } else if (previewTexture_) {
        previewTexture_->upload(p, nullptr);
    }
    const bool showFrozenUi = model_.frozen.active;
    const bool showCaptureHud = activeSettings_.recIndicator != 2 &&
        ((activeSettings_.recIndicator == 0 && model_.recording) ||
         now_ < bufferSavedUntil_ || now_ < stillSavedUntil_);
    keep_settings();
    model_.exporting = export_epoch_ != 0;
    // The line at the bottom belongs to the editor and to flying in a clip.
    // Standing in a clip without the window, it says how to get back; not over a clip that plays.
    // The same in a Director's scene, which holds the player and the saves just as fast.
    // Over a Frozen Shot its own window says how to go on.
    nowLine_ = (visible_ && !model_.frozen.active) || export_epoch_ || (!filmOn_ && sceneActive_.load() && (sceneFreecam_.load() || !model_.playing)) ||
        directorActive_.load();
    const bool showNow = nowLine_;
    const bool showToast = now_ < toastUntil_;
    model_.toast = showToast ? toast_ : std::string{};
    if (!visible_ && !showFrozenUi && !showCaptureHud && !showNow && !showToast && !shows_camera_path()) return {};
    return {this, [](void* ptr, ImGuiIO& io) {
        input::EditorInput::drain(&static_cast<Controller*>(ptr)->hotkeys_.input, io);
    }, [](void* ptr) {
        auto& self = *static_cast<Controller*>(ptr);
        ImGui::GetIO().FontGlobalScale = std::clamp(self.activeSettings_.uiScalePercent, 80, 125) / 100.f;
        self.editor_.drawCameraPath(self);
        if (self.activeSettings_.recIndicator != 2) {
            self.editor_.drawCaptureHud(self.activeSettings_.recIndicator == 0 && self.model_.recording,
                                        self.now_ < self.bufferSavedUntil_, self,
                                        self.now_ < self.stillSavedUntil_, self.model_.recordingSeconds);
        }
        // While the clock stands the editor's key opens the window of the Frozen Shot, with a
        // pointer and for the pad. In flight both of them move the camera.
        const bool frozen = self.model_.frozen.active;
        if (frozen && !self.export_epoch_)
            self.editor_.drawFrozenShotHud(self.model_, self, self.visible_);
        if (self.visible_ && !frozen) {
            self.model_.moviePreviewTexture = self.previewTexture_
                ? self.previewTexture_->bind(self.overlay_.renderer(), self.model_.activeMovie != 0 && self.model_.moviePreview != nullptr)
                : 0;
            self.editor_.draw(self.model_, self);
        }
        if (self.nowLine_)
            self.editor_.drawNowLine(self.model_, self, self.visible_);
        self.editor_.drawToast(self.model_.toast);
        if (self.export_epoch_ && self.export_progress_) {
            exporting::ProgressLabels words;
            words.capture = self.label("export.progress.capture", words.capture);
            words.encoding = self.label("export.progress.encoding", words.encoding);
            words.cancel = self.label("export.cancel", words.cancel);
            words.elapsed = self.label("export.progress.elapsed", words.elapsed);
            words.left = self.label("export.progress.left", words.left);
            words.encoder = self.label("export.progress.encoder", words.encoder);
            // Without the editor's window there is no pointer for a button: name the key.
            std::string hint;
            if (!self.visible_) {
                hint = replay_editor::first_run::fill("{open}: ",
                    self.model_.padInUse ? replay_editor::first_run::Device::pad : replay_editor::first_run::Device::keyboard,
                    self.activeSettings_.bindings) +
                    self.label("help.fly.editor", "Back to the editor");
                words.instead = hint.c_str();
            }
            const std::string title = std::string(self.label("export.progress.title", "Export progress")) + "###Export progress";
            // In the upper middle, clear of the bar and of the time line; as high as its lines need.
            const auto* view = ImGui::GetMainViewport();
            const float wide = std::min(ImGui::GetFontSize() * 28, view->WorkSize.x - 32.f);
            ImGui::SetNextWindowPos({view->WorkPos.x + (view->WorkSize.x - wide) * .5f, view->WorkPos.y + view->WorkSize.y * .3f}, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize({wide, 0}, ImGuiCond_Always);
            // It must not take the pad away from the page: its only button throws the film away.
            // Over a Frozen Shot there is no page, and the pad has to reach it.
            if (frozen && self.visible_ && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) ImGui::SetNextWindowFocus();
            if (ImGui::Begin(title.c_str(), nullptr, replay_editor::ui::xh::bare | ImGuiWindowFlags_NoFocusOnAppearing)) {
                replay_editor::ui::xh::shell();
                replay_editor::ui::xh::title_band("Replay", false);
                replay_editor::ui::xh::heading(self.label("export.progress.title", "Export progress"));
                const bool pressed = exporting::drawProgress(*self.export_progress_, words);
                if (replay_editor::ui::EditorUi::stopExport(self, true, pressed)) self.exporter_->cancel();
            }
            ImGui::End();
        }
        if ((self.visible_ || self.model_.frozen.active || self.sceneFreecam_.load()) && self.help_) {
            self.editor_.drawHelpOverlay(self.model_, self, self.help_);
        }
        self.wants_text_ = ImGui::GetIO().WantTextInput;
        self.frozen_ui_hovered_ = !self.visible_ && self.model_.frozen.active && !self.export_epoch_ &&
            (ImGui::GetIO().WantCaptureMouse || ImGui::IsAnyItemActive());
    }};
}
}
