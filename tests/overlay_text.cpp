// SPDX-License-Identifier: GPL-3.0-only
// The editor's own screens on a software device, without a window or the game.
//   ready               the present never waits for the driver
//   letters <lang dir>  every letter of every language has a shape
//   pictures <lang dir> <out dir> [only] [behind]   the pages as pictures, to be looked at.
//            only: e.g. "1080:en,ru 4k:en page:home,edit"; behind: folder with behind-1080.bmp ...
#include "../src/overlay/composition.h"
#include "../src/overlay/fonts.hpp"
#include "../src/overlay/overlay.h"
#include "../src/overlay/pipelines.h"
#include "../src/export/capture.hpp"
#include "replay_editor/editor_ui.hpp"
#include "replay_editor/i18n.hpp"
#include "imgui.h"
#include <cmath>
#include <tuple>
#include <memory>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace replay::overlay;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {
void check(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); }
void require(HRESULT hr) { check(SUCCEEDED(hr), "D3D12 operation failed"); }
constexpr auto srgb = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

struct Picture {
    unsigned width, height;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12DescriptorHeap> targets;
    replay::exporting::Capture capture;

    ComPtr<ID3D12Resource> behind; // a picture of the game, w * h pixels, to be laid under

    // A bright picture shows whether the letters can still be read.
    void lay_under(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) return;
        BITMAPFILEHEADER head{};
        BITMAPINFOHEADER info{};
        in.read(reinterpret_cast<char*>(&head), sizeof(head));
        in.read(reinterpret_cast<char*>(&info), sizeof(info));
        check(info.biWidth == LONG(width) && info.biHeight == LONG(height) && info.biBitCount == 24, "Not a picture of this size: " + file.u8string());
        in.seekg(head.bfOffBits);
        const size_t row = (width * 3 + 3) & ~3u, wide = pitch();
        std::vector<BYTE> bgr(row * height);
        in.read(reinterpret_cast<char*>(bgr.data()), std::streamsize(bgr.size()));
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = wide * height;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES memory{};
        memory.Type = D3D12_HEAP_TYPE_UPLOAD;
        require(device->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&behind)));
        BYTE* to{};
        require(behind->Map(0, nullptr, reinterpret_cast<void**>(&to)));
        for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
            const BYTE* from = &bgr[row * (height - 1 - y) + x * 3];
            BYTE* pixel = to + wide * y + x * 4;
            pixel[0] = from[2]; pixel[1] = from[1]; pixel[2] = from[0]; pixel[3] = 255;
        }
        behind->Unmap(0, nullptr);
    }
    size_t pitch() const { return (size_t(width) * 4 + 255) & ~size_t(255); }

    Picture(unsigned w, unsigned h, ComPtr<ID3D12Device> on = {}) : width(w), height(h), device(on) {
        if (!device) {
            ComPtr<IDXGIFactory4> factory;
            ComPtr<IDXGIAdapter> adapter;
            require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
            require(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
            require(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        }
        D3D12_COMMAND_QUEUE_DESC q{};
        require(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
        require(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)));
        require(device->CreateCommandList(0, q.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.NumDescriptors = 1;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        require(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets)));
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES memory{};
        memory.Type = D3D12_HEAP_TYPE_DEFAULT;
        require(device->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&target)));
        device->CreateRenderTargetView(target.Get(), nullptr, targets->GetCPUDescriptorHandleForHeapStart());
    }
    void turn(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {target.Get(), 0, before, after};
        list->ResourceBarrier(1, &b);
    }
    Frame frame() {
        return {device.Get(), queue.Get(), list.Get(), target.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, srgb,
                D3D12_RESOURCE_STATE_PRESENT};
    }
    // One present. `took`: how long the overlay held it.
    HRESULT show(Overlay& overlay, const Ui& ui, std::vector<BYTE>* pixels, Clock::duration* took = nullptr) {
        constexpr float street[] = {0.16f, 0.20f, 0.24f, 1.f};
        list->ClearRenderTargetView(targets->GetCPUDescriptorHandleForHeapStart(), street, 0, nullptr);
        if (behind) {
            turn(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = behind.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, UINT(pitch())};
            to.pResource = target.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            turn(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        turn(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        const auto began = Clock::now();
        const auto hr = overlay.present(frame(), ui);
        if (took) *took = Clock::now() - began;
        capture.record(list.Get(), target.Get(), srgb);
        turn(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        require(list->Close());
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        capture.wait(queue.Get());
        if (pixels) capture.copyPixels(*pixels, false);
        require(allocator->Reset());
        require(list->Reset(allocator.Get(), nullptr));
        return hr;
    }
};

std::atomic<int> makings{};

void ready() {
    // A driver that takes two seconds for the pipelines, as a new one did.
    before_pipelines = [] {
        ++makings;
        std::this_thread::sleep_for(std::chrono::seconds(2));
    };
    Picture picture(320, 200);
    Overlay overlay;
    const Ui sign{nullptr, nullptr, [](void*) {
        ImGui::GetForegroundDrawList()->AddRectFilled({0, 0}, {40, 40}, IM_COL32_WHITE);
    }};
    // Nothing to draw yet: this is what the title's loading screens are.
    check(picture.show(overlay, {}, nullptr) == S_FALSE, "An empty frame drew something");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(makings == 1, "The pipelines were not begun with the first present");
    const auto start = Clock::now();
    Clock::duration longest{}, took{};
    HRESULT hr = S_FALSE;
    unsigned without = 0;
    while (hr == S_FALSE && Clock::now() - start < std::chrono::seconds(20)) {
        hr = picture.show(overlay, sign, nullptr, &took);
        longest = (std::max)(longest, took);
        if (hr == S_FALSE) ++without;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(longest).count();
    std::printf("%u frames without the sign, the longest hold %lld ms\n", without, static_cast<long long>(ms));
    check(hr == S_OK, "The sign never came");
    check(without > 10, "The test driver was not slow");
    check(ms < 500, "A present waited for the driver");
    std::vector<BYTE> pixels;
    check(picture.show(overlay, sign, &pixels) == S_OK, "The second sign failed");
    check(pixels[4 * (20 * picture.width + 20)] == 255, "The sign is not in the picture");
    // Titles in films have an overlay of their own, and the same pipelines.
    Overlay titles;
    Composition edits;
    edits.transitions = {{TransitionKind::ToBlack, 0, 100}};
    picture.turn(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    check(compose(titles, picture.frame(), edits, 50) == S_OK, "An exact frame waits for no other thread once they are there");
    check(makings == 1, "The pipelines were made twice");
    picture.capture.record(picture.list.Get(), picture.target.Get(), srgb);
    picture.turn(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    require(picture.list->Close());
    ID3D12CommandList* lists[] = {picture.list.Get()};
    picture.queue->ExecuteCommandLists(1, lists);
    picture.capture.wait(picture.queue.Get());
    before_pipelines = nullptr;
}

std::vector<std::string> languages(const fs::path& folder) {
    std::vector<std::string> names;
    for (const auto& file : fs::directory_iterator(folder))
        if (file.path().extension() == ".lang") names.push_back(file.path().stem().u8string());
    std::sort(names.begin(), names.end());
    check(names.size() >= 14, "Languages missing");
    return names;
}

void letters(const fs::path& folder) {
    for (const auto& language : languages(folder)) {
        fonts::use(text_faces(language));
        const auto faces = fonts::current();
        check(bool(faces), "No typeface at all: " + language);
        ImFontAtlas atlas;
        atlas.RendererHasTextures = true;
        ImFont* font = fonts::add_to(atlas, *faces);
        check(font != nullptr, "The atlas took no typeface: " + language);
        std::ifstream in(folder / (language + ".lang"), std::ios::binary);
        std::string line;
        std::set<std::uint32_t> missing;
        size_t lines = 0;
        while (std::getline(in, line)) {
            const auto equals = line.find('=');
            if (line.empty() || line[0] == '#' || equals == std::string::npos) continue;
            ++lines;
            for (const char *p = line.data() + equals + 1, *end = line.data() + line.size(); p < end;) {
                const auto code = replay::i18n::Decode(p, end);
                if (code <= 32 || code == 0x3000 || code == 0xA0 || code == 0x202F) continue;
                if (code > 0xFFFF || !font->IsGlyphInFont(static_cast<ImWchar>(code))) missing.insert(code);
            }
        }
        std::printf("%-6s %5zu lines, %zu faces, %zu letters without a shape", language.c_str(), lines, faces->size(), missing.size());
        for (const auto code : missing) std::printf(" U+%04X", code);
        std::printf("\n");
        check(lines > 500, "Language file empty: " + language);
        // A Windows without its own Asian typefaces (a stripped one) shows what it has.
        const bool complete = faces->size() == text_faces(language).size();
        if (complete) check(missing.empty(), "Letters without a shape: " + language);
        else std::printf("       this Windows lacks %zu of the typefaces: not judged\n", text_faces(language).size() - faces->size());
    }
}

struct Host : replay_editor::ui::Services {
    replay::settings::Values values{};
    replay::settings::Values* settingsDraft() override { return &values; }
    void submit(const replay_editor::ui::Command&) override {}
    const char* label(const char* key, const char* fallback) const override { return replay::i18n::Tr(key, fallback); }
};

void save_bmp(const fs::path& path, const std::vector<BYTE>& rgba, unsigned w, unsigned h) {
    std::vector<BYTE> bgr(size_t((w * 3 + 3) & ~3u) * h);
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) for (int c = 0; c < 3; ++c)
        bgr[size_t((w * 3 + 3) & ~3u) * (h - 1 - y) + x * 3 + c] = rgba[4 * (size_t(y) * w + x) + 2 - c];
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{sizeof(info), LONG(w), LONG(h), 1, 24};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = DWORD(file.bfOffBits + bgr.size());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&info), sizeof(info));
    out.write(reinterpret_cast<const char*>(bgr.data()), std::streamsize(bgr.size()));
    check(out.good(), "Could not write " + path.u8string());
}

// A film of four clips under a song of 120 beats a minute, for the project page.
void add_film(replay_editor::ui::Snapshot& s) {
    s.hostHasSceneReplay = true;
    s.projects = {{7, "Trailer"}, {8, "Drive home"}};
    s.activeProject = 7;
    double at = 0;
    replay_editor::ui::Id id = 20;
    for (const auto& [name, length, join] : {std::tuple{"Clip-1", 3.5, 0}, {"Clip-2", 2.0, 1}, {"Clip-3", 4.0, 0}, {"Clip-4", 2.5, 0}}) {
        replay_editor::ui::Segment g{++id, 1, name, 1., 1. + length, id != 24, true};
        g.rawSeconds = 12.5; g.filmStart = at; g.filmLength = length; g.joinNext = join; g.joinSeconds = join ? .8 : 0;
        at += length;
        s.segments.push_back(g);
    }
    s.activeSegment = 22;
    s.activeClip = 1;
    s.trimEndSeconds = 9;
    s.film.length = at;
    s.film.seconds = 4.25;
    s.film.marks = {7.1};
    s.film.endJoin = 1; s.film.endSeconds = 1.; s.film.endFade = 2;
    s.film.canUndo = true;
    replay_editor::ui::FilmMusic m;
    m.file = "C:/Music/Night Drive.mp3";
    m.length = 60; m.fileSeconds = 180; m.bpm = 120; m.strength = .8f; m.fadeIn = .5;
    auto peaks = std::make_shared<std::vector<std::uint8_t>>(9000);
    for (size_t i = 0; i < peaks->size(); ++i) (*peaks)[i] = std::uint8_t(70 + 150 * std::exp(-double(i % 25) / 7) + i * 37 % 30);
    m.peaks = peaks;
    s.film.music = {m};
    auto beats = std::make_shared<std::vector<replay_editor::ui::FilmBeat>>();
    for (int i = 0; i < 100; ++i) beats->push_back({float(i) * .5f, i % 4 == 0});
    s.film.beats = beats;
}

// A clip that is open in 3D, with camera keys and people.
void add_clip(replay_editor::ui::Snapshot& s) {
    s.clips = {{1, "Clip-1", 12.5, 0, false, {}, true, 100.f, true}, {2, "Ocean Drive 夜の街 거리 街道 Ulica", 48.25, 0, true, {}, true, 64.f, true},
               {3, "Улица", 7.0, 0, false, {}, false, 0.f, true}};
    s.activeClip = 1;
    s.playheadSeconds = 4.25;
    s.hostHasSceneReplay = s.clipHasSceneTrack = s.sceneReplayActive = s.sceneHasTitlePublisher = true;
    s.canUndo = true;
    s.scenePuppetsReady = s.scenePuppetsTotal = 6;
    s.trimStartSeconds = 1; s.trimEndSeconds = 10.5;
    s.playbackPercent = 100;
    s.sceneActors = {{101, 0x101010, 1, true, 0.0, 12.5, 40, true, std::array<double, 3>{0, 0, 0}, {}, "Player"},
                     {202, 0x202020, 2, false, 0.5, 9.5, 30, true, std::array<double, 3>{5, 0, 0}, {}, "Vehicle"},
                     {203, 0x202021, 1, false, 0.5, 9.5, 30, true, std::array<double, 3>{9, 0, 0}, {}, "Ped"}};
    s.selectedActor = 202;
    replay_editor::ui::Id id = 300;
    for (double at : {1.5, 4.25, 7.5, 9.8}) {
        replay_editor::ui::Marker m{};
        m.id = ++id; m.seconds = at; m.camera = replay_editor::ui::Camera::free;
        s.markers.push_back(m);
    }
}
void add_movies(replay_editor::ui::Snapshot& s) {
    replay_editor::ui::FinishedMovie a, b;
    a.id = 201; a.name = "Ocean Drive, evening.mp4"; a.date = "2026-12-26 17:20"; a.durationSeconds = 42.5; a.bytes = 212000000; a.playable = true;
    a.width = 3840; a.height = 2160;
    b.id = 202; b.name = "Trailer.mov"; b.date = "2026-12-25 22:04"; b.durationSeconds = 12; b.bytes = 804000000; b.playable = true;
    s.movies = {a, b};
}
void add_scene(replay_editor::ui::Snapshot& s) {
    auto& d = s.director;
    d.hostSupportsStaging = d.hostSupportsPose = d.hostSupportsAppearance = d.hostSupportsTheatre = true;
    d.sceneName = "Stage1";
    d.savedScenes = {"Stage1"};
    d.castCatalog = {{1, 0, true, 0, "Player (Clone)", "player", 2}, {1, 0xAA0001ULL, false, 12, "Recorded Ped 0xAA0001", "recorded", 0}};
    d.actors = {{1, "Player (Clone)", 1, 0, true, true, {0, 0, 0}, 0.f, 0.f, 0.f, 0, 0, 0, 0.f, false, 0, -3, {}, {}, false, "", 0, 1, 501, ""}};
    d.selectedActor = 1;
}

void pictures(const fs::path& folder, const fs::path& out, const std::string& only, const fs::path& behind) {
    fs::create_directories(out);
    constexpr struct { unsigned w, h; const char* name; } sizes[] = {{1920, 1080, "1080"}, {3440, 1440, "wide"}, {3840, 2160, "4k"}, {1280, 720, "720"}};
    // "1080:en,ru page:home": is this one asked for in the list of that kind?
    const auto asked = [&](const std::string& kind, const std::string& one) {
        const auto at = (" " + only).find(" " + kind + ":");
        if (at == std::string::npos) return false;
        const auto from = at + kind.size() + 1, to = only.find(' ', from);
        return ("," + only.substr(from, to == std::string::npos ? to : to - from) + ",").find("," + one + ",") != std::string::npos;
    };
    const bool pagesAsked = only.find("page:") != std::string::npos;
    ComPtr<ID3D12Device> device;
    for (const auto& size : sizes) {
        if (!only.empty() && (" " + only).find(" " + std::string(size.name) + ":") == std::string::npos) continue;
        Picture picture(size.w, size.h, device);
        if (!behind.empty()) picture.lay_under(behind / ("behind-" + std::string(size.name) + ".bmp"));
        device = picture.device;
        require(kit_now(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, srgb)->result);
        for (const char* language : {"en", "de", "pl", "tr", "ru", "ja", "ko", "zh-CN", "zh-TW", "fr"}) {
            // One size in every language, the other sizes in three.
            if (only.empty() ? std::string(language) == "fr" || std::string(size.name) == "720" ||
                    (std::string(size.name) != "1080" && std::string(language) != "en" && std::string(language) != "ru" && std::string(language) != "ja")
                : !asked(size.name, language)) continue;
            replay::i18n::SetActive(replay::i18n::Load(folder, language));
            Overlay::set_text(text_faces(language));
            for (const char* page : {"home", "guide", "gallery", "settings", "help", "projects", "edit", "movies", "director", "flight", "frozen"}) {
                if (pagesAsked && !asked("page", page)) continue;
                Overlay overlay;
                struct View { replay_editor::ui::EditorUi editor; replay_editor::ui::Snapshot snapshot; Host services; std::string page; bool shown; } view{};
                view.services.values.language = language;
                auto& s = view.snapshot;
                s.canRecord = s.canSaveBuffer = s.recording = true;
                s.clips = {{1, "Clip-1", 12.5, 0, false, {}, true, 100.f, true}, {2, "Ocean Drive 夜の街 거리 街道 Ulica", 48.25, 0, true, {}, true, 64.f, true}, {3, "Улица", 7.0}};
                view.page = page;
                s.recordingSeconds = 42;
                if ((" " + only).find(" series:") != std::string::npos) s.recording = false;
                if (view.page == "projects") add_film(s);
                if (view.page == "edit" || view.page == "flight") add_clip(s);
                if (view.page == "flight") s.sceneFreecamActive = true;
                if (view.page == "movies") add_movies(s);
                if (view.page == "director") add_scene(s);
                if (view.page == "guide") { s.guideVisible = true; s.recording = false; }
                if (view.page == "frozen") { s.frozen.active = s.frozen.bannerVisible = s.frozen.canSaveStill = true; s.frozen.markerCount = 3; s.frozen.durationSeconds = 6; s.frozen.fov = 48; }
                const Ui ui{&view, nullptr, [](void* user) {
                    auto& v = *static_cast<View*>(user);
                    const bool help = v.page == "help", over = v.page == "flight" || v.page == "frozen";
                    v.shown = over || v.editor.show(help || v.page == "guide" ? "home" : v.page.c_str());
                    if (v.snapshot.recording) v.editor.drawCaptureHud(true, true, v.services, v.page == "gallery", 42);
                    if (v.page == "frozen") v.editor.drawFrozenShotHud(v.snapshot, v.services);
                    else if (!over) v.editor.draw(v.snapshot, v.services);
                    if (v.page != "frozen") v.editor.drawNowLine(v.snapshot, v.services, !over);
                    if (help) { bool open = true; v.editor.drawHelpOverlay(v.snapshot, v.services, open); }
                    if (v.page == "flight") v.editor.drawToast("Camera key 2 set at 0:04.2");
                }};
                std::vector<BYTE> pixels;
                HRESULT hr = S_FALSE;
                unsigned drawn = 0;
                for (int i = 0; i < 2000 && drawn < 5; ++i) { // windows settle in a few frames
                    hr = picture.show(overlay, ui, &pixels);
                    require(hr);
                    if (hr == S_OK) ++drawn; else std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                check(hr == S_OK && view.shown, "Page was not drawn");
                save_bmp(out / (std::string(page) + "-" + size.name + "-" + language + ".bmp"), pixels, size.w, size.h);
                // "series:120": the play head runs on from 4 s, 30 pictures a second.
                const auto series = (" " + only).find(" series:");
                const int count = series == std::string::npos ? 0 : std::atoi(only.c_str() + series + 7);
                s.film.playing = s.playing = count > 0;
                for (int i = 0; i < count; ++i) {
                    s.film.seconds = s.playheadSeconds = 4. + i / 30.;
                    require(picture.show(overlay, ui, &pixels));
                    char number[16];
                    std::snprintf(number, sizeof(number), "-%04d", i);
                    save_bmp(out / (std::string(page) + "-" + size.name + "-" + language + number + ".bmp"), pixels, size.w, size.h);
                }
            }
        }
    }
}
}

int main(int argc, char** argv) try {
    const std::string mode = argc > 1 ? argv[1] : "ready";
    if (mode == "ready") ready();
    else if (mode == "letters" && argc > 2) letters(argv[2]);
    else if (mode == "pictures" && argc > 3) pictures(argv[2], argv[3], argc > 4 ? argv[4] : "", argc > 5 ? argv[5] : "");
    else return 2;
    std::puts("PASS");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL %s\n", e.what());
    return 1;
}
