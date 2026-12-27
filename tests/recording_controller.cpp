// SPDX-License-Identifier: GPL-3.0-only
#include <cstdint>
// Before the host's header, which declares it without the export.
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1();
#include "controller/recording_modules.hpp"
#include "picture/bc1.hpp"
#include "replay/audio_host.hpp"
#include "replay/gallery.hpp"
#include "replay/v4_scene_host.hpp"
#include "../bench/recording_fixture.hpp"
#include <cassert>
#include <cmath>
#include <sstream>
#include <set>
#include <dxgi1_4.h>

using namespace replay;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace {
std::atomic<uint64_t> session{};
XiaohuPresentCallback present;
XiaohuInputCallback input_cb;
XiaohuAudioCallback audio_cb;
void (*submitted)(uint64_t, void*);
uint64_t epoch() { return session; }
void key(unsigned vk, bool down) {
    XiaohuInput e{1, uint32_t(down ? WM_KEYDOWN : WM_KEYUP), 0, vk};
    input_cb(&e);
}
void f4(bool shifted = false) {
    if (shifted) key(VK_SHIFT, true);
    key(VK_F4, true);
    key(VK_F4, false);
    if (shifted) key(VK_SHIFT, false);
}
struct Modules : controller::RecordingModules {
    using RecordingModules::RecordingModules;
    picture::Track* track{};
    void bind_pictures(picture::Track& value) override {
        track = &value;
        RecordingModules::bind_pictures(value);
    }
};
struct Screen {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12Resource> surface;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> completed;
    unsigned width, height;
    Screen(unsigned w=8,unsigned h=8) : width(w),height(h) {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
        assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
        assert(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
        D3D12_COMMAND_QUEUE_DESC q{};
        assert(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&completed))));
        assert(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
        assert(SUCCEEDED(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc))));
        assert(SUCCEEDED(device->CreateCommandList(0, q.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.VisibleNodeMask = heap.CreationNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Width = width; desc.Height = height;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        assert(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                    D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&surface))));
        D3D12_DESCRIPTOR_HEAP_DESC rhd{};
        rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rhd.NumDescriptors = 1;
        assert(SUCCEEDED(device->CreateDescriptorHeap(&rhd, IID_PPV_ARGS(&rtv))));
        device->CreateRenderTargetView(surface.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
    }
    void draw(uint64_t time, picture::Track& track) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {surface.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        const float color[4] = {0.f, 0.8f, 0.2f, 1.f};
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(), color, 0, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        XiaohuPresent p{device.Get(), queue.Get(), surface.Get(), list.Get(), width,height,
                         DXGI_FORMAT_B8G8R8A8_UNORM,0,time,time};
        present(&p);
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        submitted(p.frame, queue.Get());
        track.drain();
        assert(SUCCEEDED(queue->Signal(completed.Get(),p.frame)));
        assert(SUCCEEDED(completed->SetEventOnCompletion(p.frame,nullptr)));
        assert(SUCCEEDED(alloc->Reset()));
        assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
    }
};
void check_project_pictures(const fs::path& dir) {
    auto write = [&](const char* leaf, unsigned width, unsigned rgb, uint64_t first) {
        constexpr unsigned height=8;
        picture::bc1::Bytes pixels(width*height*4);
        for (size_t i=0;i<pixels.size();i+=4) { pixels[i+rgb]=255; pixels[i+3]=255; }
        auto blocks=picture::bc1::encode(pixels,width,height,false);
        format::Track track{picture::Clip::tag,1,{}};
        auto put=[&](uint64_t v,unsigned bytes) {
            while (bytes--) { track.payload.push_back(uint8_t(v)); v>>=8; }
        };
        put(width,4); put(height,4); put(100000,8); put(1,4); put(first,8);
        track.payload.insert(track.payload.end(),blocks.begin(),blocks.end());
        std::string error;
        assert(format::save(dir/leaf,format::Clip{100,{track}},error));
    };
    write("wide.vclip",8,0,50000);
    write("narrow.vclip",4,2,0);
    session=1;
    controller::RecordingModules service(dir,epoch);
    controller::ui::Snapshot model;
    model.activeProject=5;
    model.clips={{1,"wide.vclip",.1},{2,"narrow.vclip",.1}};
    model.segments={{1,1,"wide",0,.1},{2,2,"narrow",0,.1}};
    controller::ui::Command selection{controller::ui::Action::exportProject};
    selection.project=5;
    auto source=service.playback_export(selection,model);
    assert(source && source->duration_us==200000);
    fs::path wav;
    auto pictures=source->openPictures(dir,wav);
    std::vector<uint8_t> pixels;
    assert(pictures.width==8 && pictures.height==8 && wav.empty());
    // wide.vclip starts with a 50ms gap, so partial-coverage warning must be populated.
    assert(!pictures.warning.empty());
    pictures.read(10000,pixels);
    assert(pixels[0]==0 && pixels[1]==0 && pixels[2]==0 && pixels[3]==255);
    pictures.read(75000,pixels);
    assert(pixels[0]==255 && pixels[2]==0);
    pictures.read(100000,pixels);
    assert(pixels[2]==0 && pixels[2*4+2]==255 && pixels[6*4+2]==0);

    // Lightweight file coverage scan must distinguish 50%, 100%, and pictureless clips.
    bool hasPic = false;
    float covPct = -1.f;
    assert(picture::inspect_file_coverage(dir/"wide.vclip", hasPic, covPct));
    assert(hasPic && std::abs(covPct - 50.f) < 0.5f);
    assert(picture::inspect_file_coverage(dir/"narrow.vclip", hasPic, covPct));
    assert(hasPic && std::abs(covPct - 100.f) < 0.5f);
    {
        std::string err;
        assert(format::save(dir/"empty.vclip", format::Clip{100, {}}, err));
        assert(picture::inspect_file_coverage(dir/"empty.vclip", hasPic, covPct));
        assert(!hasPic && covPct == 0.f);
        assert(fs::remove(dir/"empty.vclip"));
    }

    // Exporting a range with zero recorded picture must fail loudly instead of writing silent black.
    {
        controller::ui::Snapshot gapModel = model;
        gapModel.activeProject = 0;
        gapModel.activeClip = 1;
        gapModel.trimStartSeconds = 0.0;
        gapModel.trimEndSeconds = 0.04;
        controller::ui::Command clipCmd{controller::ui::Action::exportClip};
        clipCmd.clip = 1;
        auto gapSrc = service.playback_export(clipCmd, gapModel);
        assert(gapSrc);
        bool threw = false;
        try {
            fs::path ignoredWav;
            (void)gapSrc->openPictures(dir, ignoredWav);
        } catch (const std::runtime_error& e) {
            threw = std::string(e.what()).find("no recorded picture") != std::string::npos;
        }
        assert(threw);

        // Still export at a disarmed playhead (0.01s) must also fail loudly; at 0.06s it succeeds.
        gapModel.trimStartSeconds = 0.01;
        gapModel.trimEndSeconds = 0.09;
        clipCmd.value = 1.0;
        auto stillGap = service.playback_export(clipCmd, gapModel);
        assert(stillGap);
        bool stillThrew = false;
        try {
            fs::path ignoredWav;
            (void)stillGap->openPictures(dir, ignoredWav);
        } catch (const std::runtime_error& e) {
            stillThrew = std::string(e.what()).find("No recorded picture at playhead") != std::string::npos;
        }
        assert(stillThrew);

        gapModel.trimStartSeconds = 0.06;
        gapModel.trimEndSeconds = 0.09;
        auto stillOk = service.playback_export(clipCmd, gapModel);
        assert(stillOk);
        fs::path ignoredWav;
        auto okPic = stillOk->openPictures(dir, ignoredWav);
        assert(okPic.warning.empty());
    }

    // Thumbnail selection must skip black and disarmed frames, preferring a non-black armed frame.
    {
        constexpr unsigned tw = 8, th = 8;
        picture::bc1::Bytes blackPx(tw * th * 4, 0), greenPx(tw * th * 4, 0);
        for (size_t i = 0; i < blackPx.size(); i += 4) {
            blackPx[i + 3] = 255;
            greenPx[i + 1] = 255;
            greenPx[i + 3] = 255;
        }
        auto blackBlk = picture::bc1::encode(blackPx, tw, th, false);
        auto greenBlk = picture::bc1::encode(greenPx, tw, th, false);
        format::Track tr{picture::Clip::tag, 4, {}}; // BC1 with gaps
        auto put = [&](uint64_t v, unsigned bytes) {
            while (bytes--) { tr.payload.push_back(uint8_t(v)); v >>= 8; }
        };
        // Duration 900ms: frame 0 at 0..200ms is black; 200..500ms is disarmed (1/3 = 300ms falls in gap);
        // frame 1 at 500..900ms is green!
        put(tw, 4); put(th, 4); put(900000, 8); put(2, 4);
        put(0, 8); put(200000, 8);
        tr.payload.insert(tr.payload.end(), blackBlk.begin(), blackBlk.end());
        put(500000, 8); put(900000, 8);
        tr.payload.insert(tr.payload.end(), greenBlk.begin(), greenBlk.end());
        auto parsed = picture::Clip::parse(tr);
        assert(parsed);
        std::vector<uint8_t> thumb;
        unsigned outW = 0, outH = 0;
        assert(parsed->select_thumbnail(thumb, outW, outH));
        assert(outW == tw && outH == th && thumb.size() == tw * th * 4);
        assert(thumb[0] < 16 && thumb[1] > 240 && thumb[2] < 16);

        // An all-black clip must NOT select a black frame for a thumbnail.
        format::Track allBlack{picture::Clip::tag, 1, {}};
        auto putB = [&](uint64_t v, unsigned bytes) {
            while (bytes--) { allBlack.payload.push_back(uint8_t(v)); v >>= 8; }
        };
        putB(tw, 4); putB(th, 4); putB(500000, 8); putB(1, 4); putB(0, 8);
        allBlack.payload.insert(allBlack.payload.end(), blackBlk.begin(), blackBlk.end());
        auto parsedBlack = picture::Clip::parse(allBlack);
        assert(parsedBlack && !parsedBlack->select_thumbnail(thumb, outW, outH));
    }

    assert(fs::remove(dir/"wide.vclip") && fs::remove(dir/"narrow.vclip"));
    assert(fs::remove(dir/"recorded.wav") && fs::remove(dir));
}

void tick(uint64_t ns) {
    XiaohuPresent p{};
    p.frame = p.timestamp_ns = ns;
    present(&p);
}
}
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() { return epoch(); }

int project_export(const fs::path& root, const fs::path& ffmpeg) {
    namespace ui = replay_editor::ui;
    using Action = ui::Action;
    struct Editor : ::Modules {
        using ::Modules::Modules;
        fs::path ffmpeg;
        ui::Snapshot model;
        void snapshot(ui::Snapshot& s) override { RecordingModules::snapshot(s); model=s; }
        std::optional<controller::PlaybackExport> playback_export(const ui::Command& c, const ui::Snapshot& s, unsigned fps) override {
            auto source=RecordingModules::playback_export(c,s);
            if (source) source->ffmpeg=ffmpeg;
            return source;
        }
    };
    // An audible game track makes the saved project mute observable.
    const auto clipPath=root/"clips"/"colors.vclip";
    format::Clip input;
    std::string error;
    assert(format::load(clipPath,input,error));
    audio::Clip sound;
    sound.stereo.assign(audio::rate/2,12000);
    std::ostringstream wave(std::ios::binary);
    assert(sound.write_wave(wave));
    const auto pcm=wave.str();
    input.tracks.push_back({controller::game_audio_tag,1,{pcm.begin(),pcm.end()}});
    assert(format::save(clipPath,input,error));
    session=1;
    auto service=std::make_unique<Editor>(root/"clips",epoch);
    auto& editor=*service;
    editor.ffmpeg=ffmpeg;
    controller::Controller c(std::move(service),epoch,root);
    XiaohuModApi api{};
    api.size=sizeof(api); api.version=1;
    api.on_present=[](XiaohuPresentCallback f){present=f;return 1;};
    api.on_input=[](XiaohuInputCallback f){input_cb=f;return 1;};
    api.on_submitted=[](void (*f)(uint64_t,void*)){submitted=f;return 1;};
    assert(c.attach(api));
    Screen screen(640,480);
    key(VK_F2,true); key(VK_F2,false);
    uint64_t time=0;
    auto wait=[&](auto condition){
        const auto deadline=GetTickCount64()+30000;
        do {
            screen.draw(time+=16666667,*editor.track);
            if (condition()) return;
            Sleep(1);
        } while(GetTickCount64()<deadline);
        fprintf(stderr,"Project export timed out: %s\n",editor.model.status.c_str());
        assert(false);
    };
    wait([&]{return editor.model.clips.size()==1;});
    auto clip=editor.model.clips.front().id;
    c.submit({Action::newProject});
    wait([&]{return editor.model.activeProject!=0;});
    auto project=editor.model.activeProject;
    c.submit({Action::appendSegment,clip,0,0,{},project});
    ui::Command mix{Action::setProjectAudio};
    mix.project=project; mix.projectAudio.game_gain={{0,0}};
    c.submit(mix);
    c.submit({Action::saveProject,0,0,0,{},project});
    c.submit({Action::openClip,clip});
    wait([&]{return editor.model.activeClip==clip && !editor.model.activeProject;});
    c.submit({Action::openProject,0,0,0,{},project});
    wait([&]{return editor.model.activeProject==project && !editor.model.projectAudio.game_gain.empty();});
    for (auto preset : {exporting::Preset::archive,exporting::Preset::hevcHdr10,exporting::Preset::av1Hdr10}) {
        ui::Command select{Action::selectExportPreset};
        select.preset=preset;
        c.submit(select);
        ui::Command grade{Action::setExportGrade};
        grade.exportGrade.look=preset==exporting::Preset::archive ? fx::Look::noir : fx::Look::original;
        c.submit(grade);
        key(VK_CONTROL,true); key(VK_SHIFT,true);
        key('E',true);
        key('E',false);
        key(VK_SHIFT,false); key(VK_CONTROL,false);
        wait([&]{return editor.model.status=="Starting export.";});
        wait([&]{return editor.model.status=="Export complete.";});
    }
    return 0;
}
// The way it is for a player who has not switched the rolling record on: F4 alone
// records, the take keeps its last seconds, and afterwards nothing is held.
int take_without_buffer() {
    const auto root = fs::current_path() / ("recording-nobuffer-" + std::to_string(GetCurrentProcessId()));
    const auto dir = root / "clips";
    fs::create_directories(dir);
    session = 7;
    {
        controller::RecordingModules modules(dir, epoch);
        scene::SceneCaptureBuffer buffer;
        modules.bind_scene_capture(buffer);
        modules.configure_recording(0, 0);
        Recorder rec(64u << 20, 1u << 20, epoch);
        rec.set_rolling(false);
        bench::SceneFixture fx(6, 6, 4, {817, 100});
        controller::ui::Snapshot ui;
        uint64_t now = 50000000, tick = 0;
        auto present = [&](unsigned frames) {
            while (frames--) {
                buffer.ingest(fx.at(7, ++tick, now));
                modules.recording_clock(now, false, rec.manual_active());
                modules.snapshot(ui);
                rec.tick(now, *modules.entities());
                now += 33334;
                Sleep(33);
            }
        };
        present(5);
        assert(modules.scene_history().stats().accepted == 0); // nothing recorded, nothing kept
        assert(rec.toggle_manual(modules.new_manual_clip()) == RecordResult::ok);
        const auto first = tick + 1;
        present(100);
        assert(rec.toggle_manual({}, now) == RecordResult::ok && !rec.manual_active());
        const auto last = tick;
        present(100); // long enough for two looks of the memory keeper
        fs::path clip;
        for (int i = 0; i < 300 && clip.empty(); ++i) {
            present(1);
            for (auto& e : fs::directory_iterator(dir)) if (e.path().extension() == ".vclip") clip = e.path();
        }
        assert(!clip.empty());
        format::Clip loaded;
        std::string error;
        assert(format::load(clip, loaded, error));
        tracks::SceneTrack track;
        assert(tracks::SceneTrack::parse(loaded, track));
        assert(track.frame_count() == last - first + 1); // the last second too
        present(10);
        assert(modules.scene_history().stats().bytes == 0);
        // Memory by the size of the PC.
        assert(controller::automatic_buffer_megabytes(8ull << 30) == 128);
        assert(controller::automatic_buffer_megabytes((16ull << 30) - (200ull << 20)) == 256);
        assert(controller::automatic_buffer_megabytes(32ull << 30) == 400);
    }
    fs::remove_all(root);
    return 0;
}

int main(int argc, char** argv) {
    if (argc==2 && std::string(argv[1])=="nobuffer") return take_without_buffer();
    if (argc==4 && std::string(argv[1])=="export") return project_export(argv[2],argv[3]);
    const bool media_only = argc > 1;
    auto dir = fs::current_path() / ("recording-test-" + std::to_string(GetCurrentProcessId()));
    assert(fs::create_directory(dir));
    if (argc>1 && std::string_view(argv[1])=="pictures") { check_project_pictures(dir); return 0; }
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            // Controller destruction has joined both publication workers.
            for (auto& item : fs::directory_iterator(dir)) {
                const auto ext = item.path().extension();
                assert(ext == ".vclip" || ext == ".bmp");
                fs::remove(item.path());
            }
            fs::remove(dir);
        }
    } cleanup{dir};
    tracks::SnapshotView view{};
    view.confirmed_local = true;
    view.generation = 9;
    view.local_session_epoch = 1;
    view.viewport = replay_editor::camera::Viewport{
        {{1,0,0,0},{0,0,1,0},{0,-1,0,0},{12,23,34,1}}, {1000,.1f,60,1.77f}};
    auto owner = std::make_unique<Modules>(dir, epoch, media_only ? nullptr : &view);
    auto& modules = *owner;
    controller::Controller controller(std::move(owner), epoch);
    XiaohuModApi api{};
    api.version = 1;
    api.size = sizeof(api);
    api.on_present = [](XiaohuPresentCallback f){ present = f; return 1; };
    api.on_input = [](XiaohuInputCallback f){ input_cb = f; return 1; };
    api.on_audio = [](XiaohuAudioCallback f){ audio_cb = f; return 1; };
    api.on_submitted = [](void (*f)(uint64_t, void*)){ submitted = f; return 1; };
    assert(controller.attach(api));
    f4(true);
    tick(0);
    assert(fs::is_empty(dir));
    session = 1;
    view.confirmed_local = false;
    tick(1);
    auto deadline = GetTickCount64() + 5000;
    while (!audio::host_capture().enabled() && GetTickCount64() < deadline) Sleep(1);
    assert(audio::host_capture().enabled());
    if (media_only) {
        // Expire the startup tick and record a local, audio-only presentation.
        const uint64_t start = 61000000000ull;
        std::vector<int16_t> data(12000, 117);
        XiaohuAudio packet{data.data(),6000,48000,2,4,16,1,start};
        audio_cb(&packet);
        tick(start);
        f4(true);
        tick(start + 125000000);
        auto limit = GetTickCount64() + 5000;
        fs::path path;
        while (path.empty() && GetTickCount64() < limit) {
            for (auto& entry : fs::directory_iterator(dir))
                if (entry.path().extension() == ".vclip") path = entry.path();
            Sleep(1);
        }
        format::Clip clip;
        std::string error;
        assert(!path.empty() && format::load(path, clip, error));
        assert(clip.duration_ms == 125 && clip.tracks.size() == 2 && clip.tracks[1].tag == controller::game_audio_tag);
        auto& snap = clip.tracks[0].payload;
        uint32_t size{};
        assert(snap.size() >= 12);
        memcpy(&size, snap.data() + 8, sizeof(size));
        tracks::Frame frame;
        assert(size <= snap.size() - 12 && tracks::decode(snap.data() + 12, size, frame));
        assert(!frame.camera && !frame.characters && !frame.vehicles);
        return 0;
    }
    Screen screen;
    std::set<fs::path> saved;
    auto check_save = [&](uint64_t now, int16_t expected) {
        auto limit = GetTickCount64() + 5000;
        fs::path path;
        do {
            tick(now);
            for (auto& item : fs::directory_iterator(dir))
                if (item.path().extension() == ".vclip" && !saved.count(item.path())) path = item.path();
            if (path.empty()) Sleep(1);
        } while (path.empty() && GetTickCount64() < limit);
        assert(!path.empty());
        saved.insert(path);
        format::Clip clip;
        std::string error;
        assert(format::load(path, clip, error) && clip.tracks.size() == 3 && clip.duration_ms == 125);
        auto& snap = clip.tracks[0].payload;
        assert(snap.size() > 12 && clip.tracks[0].tag == format::fourcc('S','N','A','P'));
        uint64_t offset;
        uint32_t bytes;
        memcpy(&offset, snap.data(), 8);
        memcpy(&bytes, snap.data()+8, 4);
        tracks::Frame frame;
        assert(offset == 0 && snap.size() == 12 + bytes && tracks::decode(snap.data()+12, bytes, frame));
        assert(frame.generation == 9 && frame.camera && frame.camera->position[0] == 12);
        auto picture = picture::Clip::parse(clip.tracks[1]);
        assert(picture && picture->frames() == 1 && picture->sample(0));
        // Saving a clip with a non-black picture must write a valid sidecar .bmp thumbnail.
        std::vector<uint8_t> thumbRgba;
        while (!gallery::read_thumbnail(path, thumbRgba, error)) { // written after the clip itself
            assert(GetTickCount64() < limit);
            Sleep(1);
        }
        const size_t mid = (gallery::thumb_height / 2) * gallery::thumb_width + (gallery::thumb_width / 2);
        assert(thumbRgba[mid * 4 + 1] > 150 && thumbRgba[mid * 4 + 0] < 35);
        auto& a = clip.tracks[2];
        assert(a.tag == controller::game_audio_tag);
        std::istringstream stream(std::string(a.payload.begin(), a.payload.end()), std::ios::binary);
        audio::Clip pcm;
        assert(audio::Clip::read_wave(stream, pcm) && pcm.stereo.size() == 12000);
        assert(std::all_of(pcm.stereo.begin(), pcm.stereo.end(), [=](auto v){ return v == expected; }));
    };
    for (int manual = 0; manual <= 1; ++manual) {
        uint64_t start = (manual + 1) * 1000000000ull;
        if (manual) { f4(); tick(start - 125000000); }
        std::vector<int16_t> data(12000, int16_t(42 + manual));
        XiaohuAudio block{data.data(),6000,48000,2,4,16,1,start};
        audio_cb(&block);
        view.confirmed_local = true;
        screen.draw(start, *modules.track);
        view.confirmed_local = false;
        f4(!manual);
        check_save(start + 125000000, data[0]);
    }
    f4(); tick(3000000000);
    view.confirmed_local = true;
    tick(3200000000);
    session = 0;
    f4(true); tick(3300000000);
    assert(std::count_if(fs::directory_iterator(dir), fs::directory_iterator(),
                         [](auto& item){ return item.path().extension() == ".vclip"; }) == 2);
    // A take that outlives what the rings hold stays whole: it is written down while it runs.
    session = 2;
    f4(true); tick(3500000000); // Previous local lease cannot seed a new session.
    view.local_session_epoch = 2;
    f4(); tick(4000000000);
    tick(4125000000);
    tick(49125000000);
    f4(); tick(49250000000);
    auto limit = GetTickCount64() + 10000;
    std::set<uint64_t> durations;
    while (saved.size() < 3 && GetTickCount64() < limit) {
        for (auto& item : fs::directory_iterator(dir)) {
            if (item.path().extension() != ".vclip" || saved.count(item.path())) continue;
            format::Clip clip;
            std::string error;
            assert(format::load(item.path(), clip, error));
            durations.insert(clip.duration_ms);
            saved.insert(item.path());
        }
        Sleep(1);
    }
    assert((durations == std::set<uint64_t>{45125}));
}
