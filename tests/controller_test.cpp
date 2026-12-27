// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
struct XiaohuModApi;
extern "C" __declspec(dllexport) const XiaohuModApi* xiaohu_get_mod_api(uint32_t);
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();
#include "controller/controller.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/gallery.hpp"
#include "xiaohu_mod_api_v3.h"
#include "xiaohu_main_view.h"
#include "replay/audio_host.hpp"
#include <cassert>
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <string_view>
using namespace replay;
namespace ui = replay_editor::ui;
namespace {
XiaohuPresentCallback present;
XiaohuModApiV3 v3{};
XiaohuPreViewCallback viewCallback{};
unsigned cleanFrames{}, legacyRegistrations{};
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
    unsigned commits{}, exports{}, captures{}, stills{};
    bool submission_enabled{}, pictures_bound{};
    void bind_pictures(picture::Track&) override { pictures_bound = true; }
    EntitySource* entities() override { return &source; }
    std::unique_ptr<ClipSink> new_clip() override { return std::make_unique<Writer>(commits); }
    std::optional<ui::Marker> added;
    ui::Id activeClip{};
    std::vector<ui::Clip> clips;
    std::vector<ui::FinishedMovie> movies;
    void edit(const ui::Command& cmd, ui::Snapshot& s) override {
        if (cmd.action==ui::Action::addMarker) added=cmd.settings;
        if (cmd.action==ui::Action::saveStill) ++stills;
        if (cmd.action==ui::Action::openClip) {
            activeClip = cmd.clip;
            s.activeClip = cmd.clip;
            playing = false;
            s.playing = false;
        }
        if (cmd.action==ui::Action::togglePlayback && activeClip) {
            playing = !playing;
            s.playing = playing;
        }
        if (cmd.action==ui::Action::setProjectAudio) {
            projectAudio = cmd.projectAudio;
            s.projectAudio = projectAudio;
        }
    }
    bool playing{};
    double playhead{};
    format::AudioMix projectAudio{};
    void snapshot(ui::Snapshot& s) override {
        s.activeProject = 37;
        s.clips = clips;
        s.movies = movies;
        if (activeClip) s.activeClip = activeClip;
        s.playing = playing;
        s.playheadSeconds = playhead;
        s.projectAudio = projectAudio;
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
    bool allowExportClip{};
    std::optional<controller::ExportPlan> export_plan(const ui::Command& cmd, ui::Snapshot& model) override {
        if (allowExportClip) {
            assert(cmd.action == ui::Action::exportClip && cmd.clip == activeClip);
            ++exports;
            model.status = "Mock export refused.";
            return {};
        }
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

extern "C" __declspec(dllexport) int32_t xiaohu_on_main_view_v1(XiaohuMainViewCallback, void*) {
    ++legacyRegistrations;
    return 0;
}

int main(int argc, char** argv) {
    const bool scriptVerbs2 = argc > 1 && std::string_view(argv[1]) == "script-verbs2";
    if (scriptVerbs2) {
        namespace fs = std::filesystem;
        for (auto bad : {
                "f1 seek -1", "f1 seek nan", "f1 scrub", "f1 step 0", "f1 step 99", "f1 step sideways",
                "f1 project", "f1 project bogus",
                "f1 segment open", "f1 segment trim 0 1.0 0.5", "f1 segment trim 0 -1 1",
                "f1 segment split 0 0", "f1 segment move 0 2", "f1 segment move 0 0",
                "f1 marker", "f1 marker add -1", "f1 marker add 0.5 4", "f1 marker add 0.5 201",
                "f1 cue title 200 100 Hi", "f1 cue title 100 200   ", "f1 cue fade sepia 0 100",
                "f1 cue dissolve 500 500", "f1 music add 500 0 0 1000 E:\\a.wav",
                "f1 music add 100 600 500 1000 E:\\a.wav", "f1 music add 100 0 0 0 E:\\a.wav",
                "f1 music duck maybe", "f1 settings", "f1 settings set language zz",
                "f1 settings set fps 0", "f1 settings set codec Bogus",
                "f1 settings set buffer_seconds 601", "f1 settings set capture_percent 101",
                "f1 settings set preview_percent -1", "f1 settings set unknown 1",
                "f1 export bogus"})
            assert(!controller::parse_camera_script(bad));

        const auto root = fs::current_path() / ("controller-verbs2-" + std::to_string(GetCurrentProcessId()));
        fs::remove_all(root);
        fs::create_directories(root / "clips");
        std::string error;
        const auto clipPath = root / "clips" / "Clip-unit.vclip";
        format::Track snaps{format::fourcc('S','N','A','P'), 1, {}};
        auto addSnap = [&](uint64_t us) {
            tracks::Frame f;
            f.generation = 1;
            uint8_t buf[256];
            size_t len = 0;
            assert(tracks::encode(f, buf, sizeof(buf), len));
            for (unsigned i = 0; i < 8; ++i) snaps.payload.push_back(uint8_t(us >> (8 * i)));
            for (unsigned i = 0; i < 4; ++i) snaps.payload.push_back(uint8_t(len >> (8 * i)));
            snaps.payload.insert(snaps.payload.end(), buf, buf + len);
        };
        addSnap(0);
        addSnap(250000);
        addSnap(500000);
        addSnap(1000000);
        assert(format::save(clipPath, format::Clip{3000, {snaps}}, error));
        uint8_t thumbPx[4] = {10, 120, 240, 255};
        assert(gallery::write_thumbnail(clipPath, thumbPx, sizeof(thumbPx), 1, 1, 4, false, error));
        const auto musicPath = (root / "bed.wav").u8string();

        const std::string script =
            "f1 clip open_latest; f2 step fwd; f3 step back; f4 seek 0.75; f5 scrub 0.25; "
            "f6 clip reopen; f7 project new; f8 project append_latest; f9 project append_latest; "
            "f10 segment trim 0 0.0 0.8; f11 segment trim 1 0.5 1.5; f12 segment split 1 1.0; "
            "f13 segment duplicate 0; f14 segment move 2 -1; f15 segment open 0; "
            "f16 marker add 0.1 5; f17 marker add 0.4 200; "
            "f18 cue title 100 500 Unit Title; f19 cue fade from_black 0 200; f20 cue dissolve 600 800; "
            "f21 music add 75 100 150 2000 " + musicPath + "; f22 music duck on; "
            "f23 project save; f24 project reopen; f25 segment open 0; "
            "f26 settings set language de; f27 settings set buffer_seconds 45; "
            "f28 settings set capture_percent 85; f29 settings set preview_percent 75; "
            "f30 settings set fps 30; f31 settings set codec Ffv1; f32 settings readback; "
            "f33 export cancel; f34 export wait";
        auto parsed = controller::parse_camera_script(script);
        assert(parsed && parsed->size() == 34 && !controller::camera_script_needs_v3(*parsed));
        assert(_putenv_s("REPLAY_EDITOR_TEST_SCRIPT", script.c_str()) == 0);

        struct RealEditModules : controller::Modules {
            bool needs_submission() const override { return true; }
        };
        static std::vector<std::string> v2logs;
        v2logs.clear();
        {
            controller::Controller ctrl(std::make_unique<RealEditModules>(), query, root);
            ctrl.loadSettings(root / L"ReplayEditor.dll");
            XiaohuModApi api{};
            api.version = 1;
            api.size = sizeof(api);
            api.on_present = [](XiaohuPresentCallback f) { present = f; return 1; };
            api.on_input = [](XiaohuInputCallback f) { input_event = f; return 1; };
            api.on_submitted = [](void (*f)(uint64_t, void*)) { submitted = f; return 1; };
            api.log = [](const char* text, size_t size) { v2logs.emplace_back(text, size); };
            assert(ctrl.attach(api));
            epoch = 1;
            for (int i = 1; i <= 35; ++i) {
                XiaohuPresent p{};
                p.frame = static_cast<uint64_t>(i);
                p.timestamp_ns = static_cast<uint64_t>(i) * 40000000ull;
                present(&p);
            }
        }
        auto has = [&](std::string_view needle) {
            return std::any_of(v2logs.begin(), v2logs.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        assert(has("TEST clip_open_latest ok f=1 present=1 clip=1 name=Clip-unit.vclip duration_s=3.000") &&
               has("has_thumb=1 thumb_w=36 thumb_h=20"));
        assert(has("TEST step ok f=2 present=2") && has("delta=1 before=0.000 after=0.250"));
        assert(has("TEST step ok f=3 present=3") && has("delta=-1 before=0.250 after=0.000"));
        assert(has("TEST seek ok f=4 present=4") && has("requested=0.750 before=0.000 after=0.750"));
        assert(has("TEST scrub ok f=5 present=5") && has("requested=0.250 before=0.750 after=0.250"));
        assert(has("TEST clip_reopen ok f=6 present=6 clip=1 name=Clip-unit.vclip duration_s=3.000") &&
               has("same_id=1 same_name=1 same_duration=1 same_thumb=1"));
        assert(has("TEST project_new ok f=7 present=7"));
        assert(has("TEST project_append_latest ok f=8 present=8") && has("segments=1"));
        assert(has("TEST project_append_latest ok f=9 present=9") && has("segments=2"));
        assert(has("TEST segment_trim ok f=10 present=10") && has("seg_index=0 in_s=0.000 out_s=0.800"));
        assert(has("TEST segment_trim ok f=11 present=11") && has("seg_index=1 in_s=0.500 out_s=1.500"));
        assert(has("TEST segment_split ok f=12 present=12") && has("segments=3") &&
               has("left=0.500-1.000 right=1.000-1.500"));
        assert(has("TEST segment_duplicate ok f=13 present=13") && has("segments=4"));
        assert(has("TEST segment_move ok f=14 present=14") && has("from=2 to=1 segments=4"));
        assert(has("TEST segment_open ok f=15 present=15") && has("seg_index=0"));
        assert(has("TEST marker_add ok f=16 present=16") && has("seconds=0.100 speed=5.0 markers=1"));
        assert(has("TEST marker_add ok f=17 present=17") && has("seconds=0.400 speed=200.0 markers=2"));
        assert(has("TEST cue_title ok f=18 present=18") && has("begin_ms=100 end_ms=500 cues=1 text=Unit Title"));
        assert(has("TEST cue_fade ok f=19 present=19") && has("kind=from_black begin_ms=0 end_ms=200 cues=2"));
        assert(has("TEST cue_dissolve ok f=20 present=20") && has("kind=dissolve begin_ms=600 end_ms=800 cues=3"));
        assert(has("TEST music_add ok f=21 present=21") && has("gain=75 fade_in_ms=100 fade_out_ms=150 duration_ms=2000 tracks=1"));
        assert(has("TEST music_duck ok f=22 present=22") && has("duck=1"));
        assert(has("TEST project_save ok f=23 present=23") && has("segments=4 total_s=2.600"));
        assert(has("TEST project_reopen ok f=24 present=24") &&
               has("segments=4 total_s=2.600 music_tracks=1 duck=1 trims=0.000-0.800,0.500-1.000,0.000-0.800,1.000-1.500"));
        assert(has("TEST segment_open ok f=25 present=25") && has("markers=2 speeds=5.0,200.0 cues=3"));
        assert(has("TEST settings_set ok f=26 present=26 key=language value=de"));
        assert(has("TEST settings_set ok f=31 present=31 key=codec value=Ffv1"));
        assert(has("TEST settings_readback ok f=32 present=32 language=de fps=30 codec=Ffv1 buffer_seconds=45 capture_percent=85 preview_percent=75 matches_draft=1"));
        assert(has("TEST export_cancel fail f=33 present=33 active=0"));
        assert(has("TEST export_wait ok f=34 present=34 waited_frames=0 phase=idle"));
        fs::remove_all(root);
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "script-file") {
        // Steps handed in as a file: each file's frames count from the frame that takes it.
        const auto root = std::filesystem::current_path()/("controller-script-file-"+std::to_string(GetCurrentProcessId()));
        const auto file = root/L"steps.txt";
        assert(std::filesystem::create_directory(root));
        assert(_putenv_s("REPLAY_EDITOR_TEST_SCRIPT", "")==0);
        assert(SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT_GO", file.c_str()));
        static std::vector<std::string> logs;
        auto has = [&](std::string_view needle) {
            return std::any_of(logs.begin(), logs.end(), [&](const std::string& l) { return l.find(needle) != std::string::npos; });
        };
        auto hand_in = [&](const char* text) { std::ofstream(file, std::ios::binary) << text; };
        {
            controller::Controller ctrl(std::make_unique<Fixture>(), query);
            XiaohuModApi api{};
            api.version = 1;
            api.size = sizeof(api);
            api.on_present = [](XiaohuPresentCallback f) { present = f; return 1; };
            api.on_input = [](XiaohuInputCallback f) { input_event = f; return 1; };
            api.on_submitted = [](void (*f)(uint64_t, void*)) { submitted = f; return 1; };
            api.log = [](const char* text, size_t size) { logs.emplace_back(text, size); };
            assert(ctrl.attach(api));
            uint64_t at = 5000;
            auto run_to = [&](uint64_t last) {
                while (at < last) {
                    XiaohuPresent p{};
                    p.frame = ++at;
                    p.timestamp_ns = at * 40000000ull;
                    present(&p);
                }
            };
            run_to(5010);
            assert(!has("TEST"));
            hand_in("f0 editor on; f6 editor off ");
            run_to(5030);
            assert(!std::filesystem::exists(file));
            assert(has("TEST script ok present=5012 steps=2"));
            assert(has("TEST editor_on ok f=0 present=5012") && has("TEST editor_off ok f=6 present=5018"));
            hand_in("f0 editor on; f1 no_such_step"); // Refused whole; the next file still runs.
            run_to(5040);
            assert(has("TEST script fail present=5032 why=invalid") && !std::filesystem::exists(file));
            hand_in("f2 editor on");
            run_to(5050);
            assert(has("TEST editor_on ok f=2 present=5046"));
        }
        SetEnvironmentVariableW(L"REPLAY_EDITOR_TEST_SCRIPT_GO", nullptr);
        std::filesystem::remove_all(root);
        return 0;
    }
    const bool scripted = argc > 1 && std::string_view(argv[1]) == "script";
    const bool scriptVerbs = argc > 1 && std::string_view(argv[1]) == "script-verbs";
    assert(_putenv_s("REPLAY_EDITOR_TEST_SCRIPT",
        scripted ?
        "f1 freecam on; f2 freecam on; f3 move 2 -4 1 90; f4 move 0 1 0 -30; f6 freecam off; "
        "f7 freecam on; f8 move 50 0 0 0; f9 freecam off" :
        scriptVerbs ?
        "f1 record stop; f1 clip open_latest; f1 play; f1 export; f1 movies list; "
        "f2 record start; f3 record stop; f4 record save; "
        "f5 editor on; f6 clip open_latest; f7 play; f8 pause; f9 editor off; f10 export; "
        "f11 still save; f12 movies list; f13 audio_lanes E:/score.wav \"E:/my dir/amb.ogg\" E:/fx.flac" : "")==0);
    const bool legacy = argc > 1 && std::string_view(argv[1]) == "legacy";
    const bool cameraOnly = argc > 1 && std::string_view(argv[1]) == "camera-only";
    const unsigned expectedRequests = cameraOnly ? 0 : 1;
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
    static std::vector<std::string> logs;
    host.log = [](const char* text, size_t size) { logs.emplace_back(text, size); };
    v3.prefix.prefix.size=cameraOnly ? offsetof(XiaohuModApiV3, view_capabilities) : sizeof(v3);
    v3.prefix.prefix.version=3;
    if (!legacy && !scriptVerbs) v3.on_pre_view=[](XiaohuPreViewCallback cb){viewCallback=cb; return 1;};
    const bool title = argc > 1 && std::string_view(argv[1]) == "title";
    v3.view_capabilities=XIAOHU_VIEW_WITHOUT_TITLE_UI |
        (title ? XIAOHU_VIEW_TITLE_PUBLISHER : XIAOHU_VIEW_DRAW_CONSTANTS);
    v3.present_without_title_ui=[] { ++cleanFrames; };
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
    assert(legacyRegistrations == ((legacy || scriptVerbs) ? 1u : 0u));
    assert(modules->submission_enabled == !legacy);
    assert(modules->pictures_bound == !legacy);
    if (scriptVerbs) {
        for (auto bad : {"f1 record", "f1 record bogus", "f1 editor", "f1 editor maybe",
                         "f1 clip", "f1 clip latest", "f1 play extra", "f1 pause 1",
                         "f1 export now", "f2 play; f1 pause",
                         "f1 still", "f1 still bogus", "f1 still save extra",
                         "f1 movies", "f1 movies bogus", "f1 movies list extra",
                         "f1 audio_lanes", "f1 audio_lanes a.wav b.wav",
                         "f1 audio_lanes a.wav b.wav c.wav extra",
                         "f1 audio_lanes \"unterminated b.wav c.wav"})
            assert(!controller::parse_camera_script(bad));
        auto lanesCmd = controller::parse_camera_script("f1 audio_lanes E:/s.wav \"E:/a b.ogg\" E:/e.flac");
        assert(lanesCmd && lanesCmd->size() == 1 && !controller::camera_script_needs_v3(*lanesCmd));
        assert(lanesCmd->front().paths[0] == "E:/s.wav" &&
               lanesCmd->front().paths[1] == "E:/a b.ogg" &&
               lanesCmd->front().paths[2] == "E:/e.flac");
        auto fullRun4 = controller::parse_camera_script(
            "f4100 record start; f4340 record stop; f4420 editor on; f4480 clip open_latest; "
            "f4540 play; f4620 pause; f4680 editor off; f4740 freecam on; f4840 move 3 -2 1 12; "
            "f4940 freecam off; f5000 editor on; f5060 export; f5100 still save; f5120 movies list");
        assert(fullRun4 && fullRun4->size() == 14 && controller::camera_script_needs_v3(*fullRun4));
        auto noCam = controller::parse_camera_script("f1 record start; f2 record stop; f3 record save; f4 still save; f5 movies list");
        assert(noCam && !controller::camera_script_needs_v3(*noCam));
        auto hasLog = [](std::string_view needle) {
            return std::any_of(logs.begin(), logs.end(), [&](const std::string& line) {
                return line.find(needle) != std::string::npos;
            });
        };
        auto countLog = [](std::string_view needle) {
            size_t n = 0;
            for (const auto& line : logs) if (line.find(needle) != std::string::npos) ++n;
            return n;
        };
        modules->allowExportClip = true;
        epoch = 1;
        frame(); // f1: record stop / clip open_latest / play / export refused, movies list accepted count=0
        assert(hasLog("f1 at Present 1 record stop refused"));
        assert(hasLog("f1 at Present 1 clip open_latest refused clips=0"));
        assert(hasLog("f1 at Present 1 play refused clip=0"));
        assert(hasLog("f1 at Present 1 export refused clip=0"));
        assert(hasLog("f1 at Present 1 movies list accepted count=0"));
        frame(); // f2: record start
        assert(hasLog("f2 at Present 2 record start accepted"));
        frame(); // f3: record stop -> commits manual clip (1)
        assert(modules->commits == 1 && hasLog("f3 at Present 3 record stop accepted"));
        frame(); // f4: record save -> commits rolling buffer (2)
        assert(modules->commits == 2 && hasLog("f4 at Present 4 record save accepted"));
        modules->clips.push_back({42, "Clip-latest.vclip", 5.0});
        frame(); // f5: editor on
        assert(hasLog("f5 at Present 5 editor on accepted"));
        frame(); // f6: clip open_latest
        assert(modules->activeClip == 42 && hasLog("f6 at Present 6 clip open_latest accepted clip=42 name=Clip-latest.vclip"));
        frame(); // f7: play
        assert(modules->playing && hasLog("f7 at Present 7 play accepted clip=42 playhead=0.000 playing=true"));
        modules->playhead = 1.75;
        frame(); // f8: pause
        assert(!modules->playing && hasLog("f8 at Present 8 pause accepted clip=42 playhead=1.750 playing=false"));
        frame(); // f9: editor off
        assert(hasLog("f9 at Present 9 editor off accepted"));
        frame(); // f10: export (mock returns empty plan -> logged as refused with status, invoked export_plan)
        assert(modules->exports == 1 && hasLog("f10 at Present 10 export refused clip=42 status=Mock export refused."));
        frame(); // f11: still save
        assert(modules->stills == 1 && countLog("still save") == 1 &&
               hasLog("f11 at Present 11 still save accepted clip=42"));
        ui::FinishedMovie mv;
        mv.id = 99; mv.name = "Export-1.mkv"; mv.bytes = 1024;
        modules->movies.push_back(mv);
        frame(); // f12: movies list
        assert(countLog("movies list") == 2 &&
               hasLog("f12 at Present 12 movies list accepted count=1 names=Export-1.mkv"));
        const auto logsBefore = logs.size();
        frame(); // f13: audio_lanes -> adds 1 cue per lane and logs legacy + TEST lines
        assert(logs.size() == logsBefore + 2);
        assert(modules->projectAudio.music.size() == 1 && modules->projectAudio.music[0].file == "E:/score.wav");
        assert(modules->projectAudio.ambience.size() == 1 && modules->projectAudio.ambience[0].file == "E:/my dir/amb.ogg");
        assert(modules->projectAudio.effects.size() == 1 && modules->projectAudio.effects[0].file == "E:/fx.flac");
        assert(hasLog("f13 at Present 13 audio_lanes accepted project=37 score=1 ambience=1 effects=1"));
        assert(hasLog("TEST audio_lanes ok f=13 present=13 project=37 score=1 ambience=1 effects=1"));
        return 0;
    }
    if (scripted) {
        for (auto bad : {"f-1 freecam on","f1 freecam on; f2 move nan 0 0 0",
                         "f2 freecam on; f1 freecam off","f1 move 1 0 0 0",
                         "f1 freecam on extra","f1 freecam on; f2 move 1 0 0"})
            assert(!controller::parse_camera_script(bad));
        epoch = 1;
        allowPause = true;
        XiaohuViewPose native{{1,0,0},{0,0,1},{0,-1,0},{12,23,34},75};
        auto view = native;
        frame();
        assert(!viewCallback(1,&view) && !paused);
        frame();
        assert(paused && viewCallback(2,&view) && view.position[0]==12);
        frame();
        view = native;
        assert(viewCallback(3,&view) && view.position[0]==14 && view.position[1]==19 &&
               view.position[2]==35 && std::abs(view.back[0]-1.f)<0.0001f);
        view = native;
        assert(viewCallback(3,&view) && view.position[0]==14 && view.position[1]==19);
        frame();
        frame();
        view = native;
        assert(viewCallback(5,&view) && view.position[1]==20 &&
               std::abs(view.back[0]-0.8660254f)<0.0001f);
        frame();
        view = native;
        assert(!paused && !viewCallback(6,&view) && view.position[0]==12);
        frame();
        assert(paused && viewCallback(7,&view) && view.position[1]==23);
        epoch = 0;
        frame();
        view = native;
        assert(!paused && !viewCallback(8,&view) && view.position[0]==12);
        frame();
        assert(!paused);
        return 0;
    }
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
    key(VK_CONTROL, true); key(VK_SHIFT, true);
    assert(!key('E', true) && !key('E', false));
    key(VK_SHIFT, false); key(VK_CONTROL, false);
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
    key(VK_CONTROL, true); press(VK_F2); key(VK_CONTROL, false);
    frame();
    assert(!paused && !key('W',true) && !key('W',false)); // Absent pre-view or refused clock.
    allowPause=true;
    if (!legacy) {
        assert(viewCallback);
        key(VK_CONTROL, true); press(VK_F2); key(VK_CONTROL, false);
        frame();
        assert(paused && viewCallback(102,&live) && cleanFrames==expectedRequests);
        c.submit({ui::Action::addMarker});
        frame();
        assert(modules->added && modules->added->camera==ui::Camera::free);
        assert(modules->added->fieldOfView==75 && modules->added->position[2]==34);
        XiaohuInput focus{1,WM_KILLFOCUS};
        input_event(&focus);
        frame();
        assert(!paused && !viewCallback(103,&live) && cleanFrames==expectedRequests);
        assert(!key('X',true) && !key('X',false));
        focus.message=WM_SETFOCUS;
        input_event(&focus);
        key(VK_CONTROL, true); press(VK_F2); key(VK_CONTROL, false);
        frame();
        assert(paused);
        epoch=2;
        assert(!viewCallback(104,&live));
        frame();
        assert(!paused && !key('X',true) && !key('X',false));
        epoch=1;
        c.submit({ui::Action::seek}); // Resume authored playback.
    } else {
        key(VK_CONTROL, true); press(VK_F2); key(VK_CONTROL, false);
        frame();
        assert(!paused && !key('X',true) && !key('X',false));
        c.submit({ui::Action::seek}); // The closed window gave the camera back; playback asks for it.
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
    // The sound thread never waits: a packet that arrives while the ring is still being
    // set up is let go, and the next one is taken.
    audio::Clip clip;
    do {
        pcm(&packet);
        clip = audio::host_capture().snapshot(1000000,1020833);
    } while (clip.stereo.empty() && GetTickCount64() < deadline);
    assert(!clip.stereo.empty() && clip.stereo[0] == 6);
    epoch = 2;
    assert(audio::host_capture().snapshot(1000000,1020833).stereo.empty());
    assert(!c.prepare_view(view, freecam::camera::title_hash, {}, {}, .016f));
    epoch = 0;
    pcm(&packet);
    assert(audio::host_capture().snapshot(1000000,1020833).stereo.empty());
}
