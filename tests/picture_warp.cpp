// SPDX-License-Identifier: GPL-3.0-only
#include "picture/track.hpp"
#include <array>
#include <cassert>
#include <dxgi1_4.h>
using Microsoft::WRL::ComPtr;
using namespace replay::picture;
static std::atomic<uint64_t> epoch{1};
static uint64_t authority() { return epoch.load(); }
static void check(bool ok, const char *) { assert(ok); }
int main(int argc, char** argv) {
    const bool highres = argc > 1 && std::string(argv[1]) == "highres";
    const bool hardware = argc > 1 && std::string(argv[1]) == "hardware";
    const bool hdr = argc >= 2 && !hardware && !highres && std::string(argv[1]) != "no-encoder";
    const uint64_t interval = hardware ? 16667 : Track::period_us;
    const bool scRGB = argc == 3 && std::string(argv[2]) == "scrgb";
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI");
    check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "WARP");
    check(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "Device");
    D3D12_COMMAND_QUEUE_DESC qdesc{};
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(SUCCEEDED(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&q))), "Queue");
    check(SUCCEEDED(device->CreateCommandAllocator(qdesc.Type, IID_PPV_ARGS(&alloc))), "Allocator");
    check(SUCCEEDED(device->CreateCommandList(0, qdesc.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))),
          "List");
    if (highres) {
        auto checkSize = [&](unsigned w, unsigned h, bool expectAccepted) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            hp.VisibleNodeMask = hp.CreationNodeMask = 1;
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.Width = w;
            d.Height = h;
            d.MipLevels = d.DepthOrArraySize = d.SampleDesc.Count = 1;
            d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            ComPtr<ID3D12Resource> tex;
            check(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d,
                                                            D3D12_RESOURCE_STATE_PRESENT, nullptr,
                                                            IID_PPV_ARGS(&tex))),
                  "HighresSurface");
            D3D12_DESCRIPTOR_HEAP_DESC rhd{};
            rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            rhd.NumDescriptors = 1;
            ComPtr<ID3D12DescriptorHeap> rtvHeap;
            check(SUCCEEDED(device->CreateDescriptorHeap(&rhd, IID_PPV_ARGS(&rtvHeap))), "HighresRTV");
            auto rtvHandle = rtvHeap->GetCPUDescriptorHandleForHeapStart();
            device->CreateRenderTargetView(tex.Get(), nullptr, rtvHandle);
            Track t(authority);
            epoch = 1;
            XiaohuPresent pr{};
            pr.queue = q.Get();
            pr.command_list = list.Get();
            pr.back_buffer = tex.Get();
            pr.width = w;
            pr.height = h;
            pr.format = DXGI_FORMAT_R8G8B8A8_UNORM;
            pr.frame = 1;
            pr.timestamp_ns = 0;
            D3D12_RESOURCE_BARRIER br{};
            br.Transition = {tex.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
            list->ResourceBarrier(1, &br);
            const float red[] = {1.f, 0.f, 0.f, 1.f};
            list->ClearRenderTargetView(rtvHandle, red, 0, nullptr);
            std::swap(br.Transition.StateBefore, br.Transition.StateAfter);
            list->ResourceBarrier(1, &br);
            const bool recorded = t.record(true, pr, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            assert(recorded == expectAccepted);
            assert(SUCCEEDED(list->Close()));
            ID3D12CommandList* lists[] = {list.Get()};
            q->ExecuteCommandLists(1, lists);
            if (recorded) {
                t.retired(pr.frame, true);
                t.drain();
                auto snap = t.snapshot(0, 500000);
                assert(snap.frames() == 1 && snap.width() == w && snap.height() == h);
                auto wire = snap.serialize();
                auto parsed = Clip::parse(wire);
                assert(parsed && parsed->width() == w && parsed->height() == h && parsed->frames() == 1);
                auto win = parsed->sample(0);
                assert(win && win->width() == w && win->height() == h);
                auto px = win->sample(0);
                assert(px && px[0] >= 220 && px[1] <= 35 && px[2] <= 35 && px[3] == 255);
            }
            ComPtr<ID3D12Fence> done;
            check(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done))), "Fence");
            assert(SUCCEEDED(q->Signal(done.Get(), 1)));
            assert(SUCCEEDED(done->SetEventOnCompletion(1, nullptr)));
            assert(SUCCEEDED(alloc->Reset()));
            assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        };
        checkSize(2560, 1440, true);
        checkSize(3440, 1440, true);
        checkSize(3840, 2160, true);
        checkSize(4098, 2160, false);
        return 0;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.VisibleNodeMask = heap.CreationNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Format = scRGB ? DXGI_FORMAT_R16G16B16A16_FLOAT : hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Width = hardware ? 256 : hdr ? 64 : 7;
    desc.Height = hardware ? 256 : hdr ? 64 : 5;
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

    Track track(authority);
    XiaohuPresent p{};
    p.queue = q.Get();
    p.command_list = list.Get();
    p.back_buffer = surface.Get();
    const auto space = scRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    assert(!track.record(false, p, space));
    epoch = 0;
    assert(!track.record(true, p, space));
    epoch = 1;
    auto draw = [&](uint64_t time, bool red, bool drain = true, bool failRetirement = false) {
        if (p.frame) {
            if (drain) assert(SUCCEEDED(alloc->Reset()));
            assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        }
        ++p.frame;
        p.timestamp_ns = time * 1000;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition = {surface.Get(), 0, D3D12_RESOURCE_STATE_PRESENT,
                              D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &barrier);
        float clear[] = {float(red), float(!red), 0, 1};
        // scRGB 12.5 represents 1000 cd/m2, well above SDR diffuse white.
        if (scRGB) clear[0]=clear[1]=clear[2]=12.5f;
        list->ClearRenderTargetView(handle, clear, 0, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
        assert(track.record(true, p, space));
        assert(!track.record(true, p, space));
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList *lists[] = {list.Get()};
        q->ExecuteCommandLists(1, lists);
        track.submitted(p.frame - 1, q.Get());
        if (failRetirement) {
            auto pending = track.snapshot(time - interval,time);
            assert(pending.sample(interval - 1) && !pending.sample(interval));
            track.retired(p.frame, false);
            track.retired(p.frame, true); // A duplicate cannot revive the dropped copy.
        } else track.submitted(p.frame, q.Get());
        if (drain) track.drain();
        assert(!track.record(true, p, space));
    };
    draw(0, true);
    draw(interval, false);
    auto clip = track.snapshot(0, 2 * interval);
    assert(clip.frames() == 2);
    auto stored = clip.serialize();
    assert(stored.version == (hdr ? 3 : hardware ? 2 : 1));
    if (hdr) {
        assert(stored.version == 3);
        replay::format::Clip file{250,{stored}};
        std::string error;
        assert(replay::format::save(argv[1],file,error));
        auto reopened=Clip::parse(stored);
        assert(reopened && reopened->hdr() && reopened->sample(0));
        std::vector<uint8_t> rgb;
        assert(reopened->read_hdr(Track::period_us,rgb) && rgb.size()==64*64*6);
        if (scRGB) {
            for (size_t i=0; i<rgb.size(); i+=2) {
                const unsigned channel=rgb[i] | unsigned(rgb[i+1])<<8;
                assert(channel>49150 && channel<49350);
            }
        } else {
            for (size_t i=0; i<rgb.size(); i+=6)
                assert(!rgb[i] && !rgb[i+1] && rgb[i+2]==255 && rgb[i+3]==255 && !rgb[i+4] && !rgb[i+5]);
        }
        p.timestamp_ns = 2 * interval * 1000;
        assert(!track.record(false,p,space));
        auto bounded = track.snapshot(0,3*interval).serialize();
        auto reopenedGap = Clip::parse(bounded);
        assert(bounded.version == 6 && reopenedGap);
        assert(reopenedGap->read_hdr(2*interval-1,rgb));
        assert(!reopenedGap->read_hdr(2*interval,rgb));
        stored.payload.pop_back();
        assert(!Clip::parse(stored));
        return 0;
    }
    auto limited = Clip::parse(clip.serialize(20 + (stored.payload.size() - 20) / 2));
    assert(limited && limited->frames() == 1 && limited->sample(0));
    replay::format::Clip container{250, {stored}}, reopened;
    replay::format::Bytes encoded;
    std::string error;
    assert(replay::format::encode(container, encoded, error));
    assert(replay::format::decode(encoded, reopened, error));
    auto restored = Clip::parse(reopened.tracks.at(0));
    assert(restored);
    for (uint64_t t : {uint64_t(0), interval - 1, interval}) {
        auto window = restored->sample(t);
        assert(window && window->width() == desc.Width && window->height() == desc.Height);
        auto pixels = window->sample(t);
        assert(pixels);
        for (size_t i = 0; i < desc.Width * desc.Height; ++i) {
            assert(std::abs(pixels[4 * i] - (t < interval ? 255 : 0)) <= (hardware ? 10 : 0));
            assert(std::abs(pixels[4 * i + 1] - (t < interval ? 0 : 255)) <= (hardware ? 10 : 0));
            assert(pixels[4 * i + 2] <= (hardware ? 10 : 0) && pixels[4 * i + 3] == 255);
        }
    }
    auto trim = track.snapshot(interval / 2, interval);
    assert(trim.frames() == 2 && trim.sample(0)->sample(0)[0] >= 245);
    assert(!restored->sample(2 * interval + 1));
    stored.payload.pop_back();
    assert(!Clip::parse(stored));
    p.timestamp_ns = 2 * interval * 1000;
    assert(!track.record(false, p, space));
    assert(!track.snapshot(9000000, 9500000).frames());
    draw(10000000, true);
    assert(!track.snapshot(9000000, 9500000).frames());
    auto bounded = track.snapshot(0, 10000000).serialize();
    assert(bounded.version == (hardware ? 5 : 4));
    auto spanning = Clip::parse(bounded);
    assert(spanning && spanning->sample(2 * interval - 1));
    assert(!spanning->sample(2 * interval) && !spanning->sample(9999999));
    assert(spanning->sample(10000000));
    draw(Track::window_us, true);
    assert(track.snapshot(0, Track::window_us).frames() == 3);
    epoch = 2;
    assert(!track.snapshot(0, Track::window_us).frames());
    draw(Track::window_us + 1, false);
    assert(track.snapshot(0, Track::window_us + 1).frames() == 1);

    // Hold the GPU queue to make three in-flight readbacks deterministic.
    ComPtr<ID3D12Fence> gate;
    assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    assert(SUCCEEDED(q->Wait(gate.Get(), 1)));
    auto base = Track::window_us + 1;
    for (unsigned i = 1; i <= 3; ++i)
        draw(base + i * interval, i % 2 == 0, false);
    p.timestamp_ns = (base + 4 * interval) * 1000;
    assert(!track.record(true, p, space));
    assert(SUCCEEDED(gate->Signal(1)));
    track.drain();
    draw(base + 4 * interval, false, true, true);
    draw(base + 5 * interval, true);
    auto gap = Clip::parse(track.snapshot(base, base + 5 * interval).serialize());
    assert(gap && gap->sample(4 * interval - 1));
    assert(!gap->sample(4 * interval) && !gap->sample(5 * interval - 1));
    assert(gap->sample(5 * interval));
    // The host has sent none of them yet: with frame generation it records a picture ahead.
    const auto ahead = base + 6 * interval;
    std::array<uint64_t, 3> frames{};
    for (unsigned i = 0; i < 3; ++i) {
        assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        frames[i] = ++p.frame;
        p.timestamp_ns = (ahead + i * interval) * 1000;
        assert(track.record(true, p, space));
        assert(SUCCEEDED(list->Close()));
        ID3D12CommandList *lists[] = {list.Get()};
        q->ExecuteCommandLists(1, lists);
    }
    p.timestamp_ns = (ahead + 3 * interval) * 1000;
    assert(!track.record(true, p, space)); // Three are all there is room for.
    // Up to the oldest that waits, and no further, the picture before it stands.
    {
        auto waiting = track.snapshot(base + 5 * interval, ahead + interval);
        assert(waiting.sample(interval - 1) && !waiting.sample(interval));
    }
    track.retired(frames[0], true);
    track.drain();
    assert(track.snapshot(ahead, ahead + 2 * interval).frames() == 1);
    // The host says nothing of the second: it ends the run, and the third, of the same run, goes too.
    track.retired(frames[2], true);
    track.retired(frames[1], true);
    track.drain();
    {
        auto after = Clip::parse(track.snapshot(ahead, ahead + 3 * interval).serialize());
        assert(after && after->sample(interval - 1) && !after->sample(interval) && !after->sample(2 * interval));
    }
    draw(ahead + 3 * interval, true);
    assert(track.snapshot(ahead + 3 * interval, ahead + 4 * interval).frames() == 1);
    auto batch = track.snapshot(base + interval, base + 3 * interval);
    assert(batch.frames() == 3);
    for (unsigned i = 0; i < 3; ++i) {
        auto window = batch.sample(i * interval);
        assert(window && window->sample(i * interval)[i % 2 ? 0 : 1] >= 245);
    }
}
