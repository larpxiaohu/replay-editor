// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();
#include "controller/controller.hpp"
#include "xiaohu_mod_api_v3.h"
#include "replay/audio_host.hpp"
#include <cassert>
#include <string_view>
using namespace replay;
namespace ui = replay_editor::ui;
namespace {
XiaohuPresentCallback present;
XiaohuModApiV3 v3{};
XiaohuPreViewCallback viewCallback{};
bool paused{}, allowPause{};
XiaohuInputCallback input_event;
XiaohuAudioCallback pcm;
void (*submitted)(uint64_t, void*);
std::atomic<uint64_t> epoch{};
uint64_t query() { return epoch; }

struct Source : EntitySource {
    unsigned samples{};
    bool capture(uint8_t* dst, size_t capacity, size_t& used) override {
        assert(capacity);
        dst[0] = 42;
        used = 1;
        ++samples;
        return true;
    }
};

struct Writer : ClipSink {
    unsigned& commits;
    unsigned count{};
    explicit Writer(unsigned& value) : commits(value) {}
    bool begin() override { return true; }
    bool append(uint64_t, const uint8_t* data, size_t size) override {
        assert(size == 1 && data[0] == 42);
        ++count;
        return true;
    }
    bool commit() override { assert(count); ++commits; return true; }
    void abort() noexcept override {}
};
struct Fixture : controller::Modules {
    Source source;
    unsigned commits{}, exports{}, captures{};
    bool submission_enabled{}, pictures_bound{};
    void bind_pictures(picture::Track&) override { pictures_bound = true; }
    EntitySource* entities() override { return &source; }
    std::unique_ptr<ClipSink> new_clip() override { return std::make_unique<Writer>(commits); }
    std::optional<ui::Marker> added;
    void edit(const ui::Command& cmd, ui::Snapshot&) override {
        if (cmd.action==ui::Action::addMarker) added=cmd.settings;
    }
    bool playing{};
    double playhead{};
    void snapshot(ui::Snapshot& s) override {
        s.activeProject = 37;
        s.playing = playing;
        s.playheadSeconds = playhead;
        s.markers.resize(1);
        s.markers[0].camera = ui::Camera::attached;
        s.markers[0].attach = {8,2};
    }
    replay_editor::markers::Scene marker_scene() override {
        return {{}, [](void*, ui::TargetBinding t, double time)
            -> std::optional<replay_editor::markers::Transform> {
            if (t.entity != 8 || t.bone != 2) return {};
            return replay_editor::markers::Transform{{float(time),2,1},{}};
        }};
    }
    void capture_scene(const XiaohuPresent&) override { ++captures; }
    bool needs_submission() const override { return true; }
    void submission_available(bool ok) override { submission_enabled = ok; }
    std::optional<controller::ExportPlan> export_plan(const ui::Command& cmd, ui::Snapshot&) override {
        assert(cmd.action == ui::Action::exportProject && cmd.project == 37);
        ++exports;
        return {};
    }
};

int key(unsigned vk, bool down) {
    XiaohuInput e{1, down ? WM_KEYDOWN : WM_KEYUP, 0, vk};
    return input_event(&e);
}
void press(unsigned vk) { assert(key(vk, true)); assert(key(vk, false)); }
void frame() {
    static XiaohuPresent p{};
    ++p.frame;
    p.timestamp_ns += 40000000;
    present(&p);
}
}

extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() { return query(); }

extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t version) {
    return version==3 && v3.on_pre_view ? &v3.prefix.prefix : nullptr;
}

int main(int argc, char** argv) {
    const bool legacy = argc > 1 && std::string_view(argv[1]) == "legacy";
    auto owned = std::make_unique<Fixture>();
    auto* modules = owned.get();
    controller::Controller c(std::move(owned), query);
    auto directory = std::filesystem::current_path()/("controller-settings-"+std::to_string(GetCurrentProcessId()));
    assert(std::filesystem::create_directory(directory));
    settings::Values saved;
    saved.bindings[0].vk = VK_F3;
    saved.capturePercent = 50;
    saved.codec = static_cast<int>(exporting::Codec::Ffv1);
    saved.fps = 24;
    assert(settings::save(directory/L"ReplayEditor.settings",saved)==settings::Result::ok);
    c.loadSettings(directory/L"ReplayEditor.dll");
    assert(modules->exportDefaults.codec==exporting::Codec::Ffv1 && modules->exportDefaults.fpsNumerator==24);
    std::filesystem::remove(directory/L"ReplayEditor.settings");
    std::filesystem::remove(directory);
    XiaohuModApi host{};
    assert(!c.attach(host));
    host.version = 1;
    host.size = legacy ? offsetof(XiaohuModApi, on_submitted) : sizeof(host);
    host.on_present = [](XiaohuPresentCallback f) { present = f; return 1; };
    v3.prefix.prefix.size=sizeof(v3);
    v3.prefix.prefix.version=3;
    if (!legacy) v3.on_pre_view=[](XiaohuPreViewCallback cb){viewCallback=cb; return 1;};
    host.set_clock=[](uint32_t mode,float){
        if (mode==1 && !allowPause) return 0;
        assert(mode<=1 && bool(mode)!=paused);
        paused=mode==1;
        return 1;
    };
    host.on_input = [](XiaohuInputCallback f) { input_event = f; return 1; };
    host.on_audio = [](XiaohuAudioCallback f) { pcm = f; return 1; };
    host.on_submitted = [](void (*f)(uint64_t, void*)) { submitted = f; return 1; };
    assert(c.attach(host) && !c.attach(host));
    assert(modules->submission_enabled == !legacy);
    assert(modules->pictures_bound == !legacy);
    if (!legacy) submitted(11, nullptr);

    press(VK_F4);
    frame();
    assert(!modules->source.samples);
    epoch = 1;
    press(VK_F4);
    frame();
    frame();
    press(VK_F4);
    frame();
    assert(modules->commits == 1);
    key(VK_SHIFT, true); press(VK_F4); key(VK_SHIFT, false);
    frame();
    assert(modules->commits == 2);

    press(VK_F3);
    frame();
    assert(!key('X', true) && !key('X', false)); // No drawable surface
    key(VK_CONTROL, true);
    assert(!key('E', true) && !key('E', false));
    key(VK_CONTROL, false);
    assert(!modules->exports);
    frame();
    assert(modules->exports == 0 && modules->captures == 6);
    press(VK_F3);
    frame();
    assert(!key('X', true) && !key('X', false));

    freecam::camera::Viewport view{{{1,0,0,0},{0,0,1,0},{0,-1,0,0},{12,23,34,1}}, {1000,.1f,60,1.77f}};
    assert(!c.prepare_view(view, freecam::camera::title_hash, {}, {}, .016f));
    XiaohuViewPose live{{1,0,0},{0,0,1},{0,-1,0},{12,23,34},75};
    if (viewCallback) assert(!viewCallback(101,&live));
    press(VK_F11);
    frame();
    assert(!paused && !key('W',true) && !key('W',false)); // Absent pre-view or refused clock.
    allowPause=true;
    if (!legacy) {
        assert(viewCallback);
        press(VK_F11);
        frame();
        assert(paused && viewCallback(102,&live));
        c.submit({ui::Action::addMarker});
        frame();
        assert(modules->added && modules->added->camera==ui::Camera::free);
        assert(modules->added->fieldOfView==75 && modules->added->position[2]==34);
        XiaohuInput focus{1,WM_KILLFOCUS};
        input_event(&focus);
        frame();
        assert(!paused && !viewCallback(103,&live));
        assert(!key('X',true) && !key('X',false));
        focus.message=WM_SETFOCUS;
        input_event(&focus);
        press(VK_F11);
        frame();
        assert(paused);
        epoch=2;
        assert(!viewCallback(104,&live));
        frame();
        assert(!paused && !key('X',true) && !key('X',false));
        epoch=1;
        c.submit({ui::Action::seek}); // Resume authored playback.
    } else {
        press(VK_F11);
        frame();
        assert(!paused && !key('X',true) && !key('X',false));
    }
    modules->playing = true;
    for (double time : {1.,7.}) {
        modules->playhead = time;
        frame();
        assert(c.prepare_view(view, freecam::camera::title_hash, {}, {}, .016f));
        assert(view.matrix[3][0] == float(time));
    }
    modules->playing = false;
    frame();
    int16_t sample[]{12,34};
    XiaohuAudio packet{sample, 1, 48000, 2, 4, 16, 1, 1000000};
    const auto deadline = GetTickCount64() + 5000;
    while (!audio::host_capture().enabled() && GetTickCount64() < deadline) Sleep(1);
    assert(audio::host_capture().enabled());
    pcm(&packet);
    const auto clip = audio::host_capture().snapshot(1000000,1020833);
    assert(!clip.stereo.empty() && clip.stereo[0] == 6);
    epoch = 2;
    assert(audio::host_capture().snapshot(1000000,1020833).stereo.empty());
    assert(!c.prepare_view(view, freecam::camera::title_hash, {}, {}, .016f));
    epoch = 0;
    pcm(&packet);
    assert(audio::host_capture().snapshot(1000000,1020833).stereo.empty());
}
