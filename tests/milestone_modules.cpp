// SPDX-License-Identifier: GPL-3.0-only
#include "controller/controller.hpp"
#include "picture/track.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/snapshot_file_sink.hpp"
#include "replay/audio_host.hpp"
#include "replay/clip_format.hpp"
#include "replay/gallery.hpp"
#include <array>
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

namespace {
using namespace replay;
namespace ui = replay_editor::ui;
namespace fs = std::filesystem;
using Bytes = format::Bytes;
constexpr uint64_t origin_ns = 61000000000ull;
constexpr uint64_t interval_us = picture::Track::period_us;
constexpr size_t samples = audio::rate * interval_us / 1000000;
constexpr auto snap = format::fourcc('S', 'N', 'A', 'P');
constexpr auto sound = format::fourcc('T', 'W', 'A', 'V');

struct Source : EntitySource {
    tracks::Frame value;
    bool available = true;
    bool capture(uint8_t *dst, size_t capacity, size_t &used) override {
        return available && tracks::encode(value, dst, capacity, used);
    }
};

struct Sink : ClipSink {
    picture::Track &pictures;
    std::unique_ptr<ClipSink> snapshots = make_snapshot_file_sink("entities.stage");
    explicit Sink(picture::Track &track) : pictures(track) {}
    bool begin() override { return snapshots->begin(); }
    bool append(uint64_t pts, const uint8_t *data, size_t size) override {
        return snapshots->append(pts, data, size);
    }
    bool commit() override {
        constexpr auto duration = 3 * interval_us;
        format::Clip clip;
        std::string error;
        if (!snapshots->commit() || !format::load("entities.stage", clip, error))
            return false;
        if (clip.duration_ms != 2 * interval_us / 1000)
            return false;
        clip.duration_ms = duration / 1000;
        auto saved = pictures.snapshot(origin_ns / 1000, origin_ns / 1000 + duration);
        if (saved.frames() != 3)
            return false;
        clip.tracks.push_back(saved.serialize());
        auto pcm = audio::host_capture().snapshot(origin_ns, origin_ns + duration * 1000);
        std::ostringstream wave(std::ios::binary);
        if (!pcm.write_wave(wave))
            return false;
        auto bytes = wave.str();
        clip.tracks.push_back({sound, 1, Bytes(bytes.begin(), bytes.end())});
        return format::save("rolling.vclip", clip, error);
    }
    void abort() noexcept override { snapshots->abort(); }
};

void verify_snapshots(const Bytes &bytes) {
    size_t offset = 0;
    for (unsigned i = 0; i < 3; ++i) {
        assert(bytes.size() - offset >= 12);
        uint64_t pts;
        uint32_t length;
        // SNAP v1 and the supported x64 host are little-endian.
        std::memcpy(&pts, bytes.data() + offset, 8);
        std::memcpy(&length, bytes.data() + offset + 8, 4);
        offset += 12;
        assert(pts == i * interval_us && length <= bytes.size() - offset);
        tracks::Frame frame;
        assert(tracks::decode(bytes.data() + offset, length, frame));
        assert(frame.generation == 1 && frame.world.clock && frame.world.clock->hour == 11 + i);
        assert(frame.characters && frame.characters->size() == 1);
        const auto &person = frame.characters->front();
        assert(person.handle == 42 && person.transform.position[0] == 70 + 10 * i);
        offset += length;
    }
    assert(offset == bytes.size());
}

struct Modules : controller::Modules {
    Source source;
    picture::Track *rolling = nullptr;
    std::optional<picture::Clip> pictures;
    audio::Clip pcm;
    fs::path ffmpeg;
    std::atomic<unsigned> requested_index{0}, releases{0};
    unsigned painted_index{};
    bool opened{}, playing{};
    std::string status;

    EntitySource *entities() override { return &source; }
    std::unique_ptr<ClipSink> new_clip() override { return std::make_unique<Sink>(*rolling); }
    void bind_pictures(picture::Track &track) override { rolling = &track; }
    bool needs_submission() const override { return true; }
    void snapshot(ui::Snapshot &model) override {
        status = model.status;
        if (opened)
            model.activeClip = 1;
    }
    void reopen() {
        std::vector<gallery::Entry> entries;
        std::string error;
        assert(gallery::list(fs::current_path(), gallery::Kind::clip, entries, error));
        assert(entries.size() == 1 && entries.front().file.filename() == "rolling.vclip");
        format::Clip clip;
        assert(format::load(entries.front().file, clip, error));
        assert(clip.duration_ms == 3 * interval_us / 1000 && clip.tracks.size() == 3);
        bool has_snapshots = false;
        for (const auto &track : clip.tracks) {
            assert(track.version == 1);
            const auto &bytes = track.payload;
            if (track.tag == picture::Clip::tag) {
                pictures = picture::Clip::parse(track);
                assert(pictures && pictures->frames() == 3);
            } else if (track.tag == snap) {
                verify_snapshots(bytes);
                has_snapshots = true;
            } else {
                assert(track.tag == sound);
                std::istringstream wave(std::string(bytes.begin(), bytes.end()), std::ios::binary);
                assert(audio::Clip::read_wave(wave, pcm));
            }
        }
        assert(has_snapshots && pictures && pcm.stereo.size() == 3 * samples * 2);
        opened = true;
    }
    void edit(const ui::Command &cmd, ui::Snapshot &) override {
        assert(cmd.action == ui::Action::togglePlayback && cmd.clip == 1);
        playing = true;
    }
    std::optional<controller::ExportPlan> export_plan(const ui::Command &cmd, ui::Snapshot &) override {
        assert(playing && cmd.action == ui::Action::exportClip && cmd.clip == 1);
        controller::ExportPlan plan;
        plan.settings.ffmpeg = ffmpeg;
        plan.settings.output = fs::absolute("rolling.mkv");
        plan.settings.audioWav = fs::absolute("reopened.wav");
        plan.settings.frames = 3;
        plan.settings.fpsNumerator = 8;
        plan.settings.codec = exporting::Codec::Ffv1;
        std::ofstream wave(plan.settings.audioWav, std::ios::binary);
        assert(pcm.write_wave(wave));
        plan.clock = {[] { return true; },
                      [this](unsigned num, unsigned den) {
                          assert(num == 1 && den == 8);
                          return ++requested_index < 3;
                      },
                      [this] { ++releases; }};
        return plan;
    }
    std::optional<uint64_t> rendered_index(const XiaohuPresent &) override { return painted_index; }
};
Modules *fixture;
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
} // namespace
std::unique_ptr<replay::controller::Modules> replay::controller::make_modules() {
    auto result = std::make_unique<::Modules>();
    fixture = result.get();
    return result;
}

extern "C" __declspec(dllexport) int drive_milestone(XiaohuPresentCallback present,
                                                     XiaohuInputCallback input,
                                                     XiaohuAudioCallback audio_cb,
                                                     void (*submitted)(uint64_t, void *),
                                                     const wchar_t *ffmpeg) try {
    fixture->ffmpeg = ffmpeg;
    uint64_t serial = 0;
    auto tick = [&](uint64_t time) {
        XiaohuPresent frame{};
        frame.frame = ++serial;
        frame.timestamp_ns = time;
        present(&frame);
    };
    auto key = [&](unsigned vk, bool down) {
        XiaohuInput event{1, static_cast<uint32_t>(down ? WM_KEYDOWN : WM_KEYUP), 0, vk};
        return input(&event);
    };
    auto press = [&](unsigned vk) {
        if (!key(vk, true)) throw std::runtime_error("Unconsumed test key " + std::to_string(vk));
        assert(key(vk, false));
    };
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI");
    check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "WARP");
    check(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
          "Device");
    D3D12_COMMAND_QUEUE_DESC qdesc{};
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(SUCCEEDED(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&q))), "Queue");
    check(SUCCEEDED(device->CreateCommandAllocator(qdesc.Type, IID_PPV_ARGS(&alloc))), "Allocator");
    check(SUCCEEDED(device->CreateCommandList(0, qdesc.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))),
          "List");
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.VisibleNodeMask = heap.CreationNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Width = 64;
    desc.Height = 64;
    desc.MipLevels = desc.DepthOrArraySize = 1;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> surface;
    check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_PRESENT, nullptr,
                                                    IID_PPV_ARGS(&surface))),
          "Surface");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> rtv;
    check(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv))), "RTV");
    auto handle = rtv->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(surface.Get(), nullptr, handle);

    ComPtr<ID3D12Fence> fence;
    check(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "Fence");
    auto paint = [&](const float *rgba, uint64_t time) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition = {surface.Get(), 0, D3D12_RESOURCE_STATE_PRESENT,
                              D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &barrier);
        list->ClearRenderTargetView(handle, rgba, 0, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
        ++serial;
        XiaohuPresent frame{
            device.Get(), q.Get(), surface.Get(), list.Get(), 64, 64, static_cast<uint32_t>(desc.Format), 0,
            serial,       time};
        present(&frame);
        check(SUCCEEDED(list->Close()), "Close");
        ID3D12CommandList *lists[]{list.Get()};
        q->ExecuteCommandLists(1, lists);
        submitted(serial, q.Get());
        check(SUCCEEDED(q->Signal(fence.Get(), serial)) &&
                  SUCCEEDED(fence->SetEventOnCompletion(serial, nullptr)),
              "Submit");
        check(SUCCEEDED(alloc->Reset()) && SUCCEEDED(list->Reset(alloc.Get(), nullptr)), "Reset");
    };
    fixture->source.value.generation = 1;
    const auto arm_deadline = GetTickCount64() + 5000;
    do {
        tick(0); // stale snapshot, outside the retained window
        Sleep(1);
    } while (!audio::host_capture().enabled() && GetTickCount64() < arm_deadline);
    assert(audio::host_capture().enabled());
    for (unsigned i = 0; i < 3; ++i) {
        auto &value = fixture->source.value;
        value.world.clock = world::Clock{0, 1, 0, 2026, static_cast<int>(11 + i), 0, 0, 0};
        auto &person = value.characters.emplace().emplace_back();
        person.handle = 42;
        person.transform.position[0] = float(70 + 10 * i);
        std::array<int16_t, 2 * samples> block{};
        for (size_t j = 0; j < samples; ++j) {
            block[2 * j] = static_cast<int16_t>(100 * i + j % 67);
            block[2 * j + 1] = -block[2 * j];
        }
        const auto t = origin_ns + i * interval_us * 1000;
        XiaohuAudio packet{block.data(), samples, 48000, 2, 4, 16, 1, t};
        audio_cb(&packet);
        float color[]{0, 0, 0, 1};
        color[i] = 1;
        paint(color, t);
        fixture->rolling->drain();
    }
    fixture->source.available = false;
    fixture->source.value = {};
    key(VK_SHIFT, true);
    press(VK_F4);
    key(VK_SHIFT, false);
    const auto end = origin_ns + 3 * interval_us * 1000;
    tick(end);
    fixture->reopen();
    press(VK_F2);
    const float menuBackground[]{0, 0, 0, 1};
    paint(menuBackground, end + 1);
    // The editor's window is made ready on a worker. Until it has been drawn the keys
    // belong to the game.
    const auto shown = GetTickCount64() + 10000;
    while (!key('K', true) && GetTickCount64() < shown) {
        key('K', false);
        Sleep(5);
        paint(menuBackground, end + 1);
    }
    key('K', false);
    paint(menuBackground, end + 2);
    assert(fixture->playing);
    for (unsigned i = 0; i < 3; ++i) {
        const auto pts = (i + 1) * interval_us - 1;
        const auto window = fixture->pictures->sample(pts);
        assert(window && window->width() == 64 && window->height() == 64);
        const auto *pixel = window->sample(pts);
        assert(pixel);
        for (size_t n = 0; n < 64 * 64; ++n)
            for (size_t c = 0; c < 4; ++c)
                assert(pixel[4 * n + c] == (c == i || c == 3 ? 255 : 0));
        int16_t stereo[2]{};
        fixture->pcm.render(double(i * samples + 1), 1, stereo, 1);
        assert(stereo[0] == 100 * i + 1 && stereo[1] == -stereo[0]);
    }
    key(VK_CONTROL, true); key(VK_SHIFT, true);
    press('E');
    key(VK_SHIFT, false); key(VK_CONTROL, false);
    const auto deadline = GetTickCount64() + 20000;
    while (GetTickCount64() < deadline && fixture->status != "Export complete.") {
        const unsigned index = fixture->requested_index.load();
        assert(index < 3);
        const auto window = fixture->pictures->sample(index * interval_us);
        assert(window);
        const auto *pixel = window->sample(index * interval_us);
        assert(pixel);
        float rgba[4];
        for (size_t c = 0; c < 4; ++c)
            rgba[c] = pixel[c] / 255.f;
        fixture->painted_index = index;
        paint(rgba, origin_ns + (serial + 4) * interval_us * 1000);
        Sleep(1);
    }
    if (fixture->status != "Export complete.")
        throw std::runtime_error("Export timed out: " + fixture->status);
    fixture->rolling->drain();
    assert(fixture->releases == 1);
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
