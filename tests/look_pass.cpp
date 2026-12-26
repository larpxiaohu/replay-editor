// SPDX-License-Identifier: GPL-3.0-only
// The live look and the depth of field on the software device, pixel by pixel. No window, no game.
#include "fx/look_pass.hpp"
#include "replay/clip_world.hpp"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <vector>
using Microsoft::WRL::ComPtr;
using namespace replay;

static void need(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "failed: %s\n", what); std::exit(1); }
}
static void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) { std::fprintf(stderr, "failed: %s %08lx\n", what, static_cast<unsigned long>(hr)); std::exit(1); }
}
constexpr unsigned W = 320, H = 180;
struct Pixel { uint8_t c[4]; };
using Picture = std::vector<Pixel>;

struct Fixture {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12InfoQueue> messages;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 serial{};
    fx::LookPass pass;

    Fixture() {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "factory");
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "warp");
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "device");
        device.As(&messages);
        std::printf("debug layer: %s\n", messages ? "on" : "not installed");
        D3D12_COMMAND_QUEUE_DESC q{};
        check(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "queue");
        check(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)), "allocator");
        check(device->CreateCommandList(0, q.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
    }
    ComPtr<ID3D12Resource> make(D3D12_RESOURCE_DESC desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        ComPtr<ID3D12Resource> r;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)), "resource");
        return r;
    }
    static D3D12_RESOURCE_DESC bytes(UINT64 size) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = size;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return d;
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{};
        x.Transition = {r, 0, a, b};
        list->ResourceBarrier(1, &x);
    }
    std::vector<ComPtr<ID3D12Resource>> held;
    ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, const void* data, unsigned width,
                                   unsigned height, D3D12_RESOURCE_STATES rest) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = width;
        d.Height = height;
        d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Format = format;
        d.Flags = flags;
        auto tex = make(d, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT at{};
        UINT64 size{};
        device->GetCopyableFootprints(&d, 0, 1, 0, &at, nullptr, nullptr, &size);
        auto up = make(bytes(size), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t* to{};
        check(up->Map(0, nullptr, reinterpret_cast<void**>(&to)), "map");
        for (unsigned y = 0; y < height; ++y)
            std::memcpy(to + size_t(y) * at.Footprint.RowPitch, static_cast<const uint8_t*>(data) + size_t(y) * width * 4, size_t(width) * 4);
        up->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION dst{tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION src{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        src.PlacedFootprint = at;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, rest);
        held.push_back(up);
        held.push_back(tex);
        return tex;
    }
    // One Present: the picture goes in, `draw` records, the picture comes out.
    Picture present(const Picture& in, const std::function<void(const overlay::Frame&)>& draw) {
        auto back = texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, in.data(), W, H,
                            D3D12_RESOURCE_STATE_PRESENT);
        pass.begin();
        draw({device.Get(), queue.Get(), list.Get(), back.Get(), DXGI_FORMAT_R8G8B8A8_UNORM,
              DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, D3D12_RESOURCE_STATE_PRESENT});
        const auto d = back->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT at{};
        UINT64 size{};
        device->GetCopyableFootprints(&d, 0, 1, 0, &at, nullptr, nullptr, &size);
        auto read = make(bytes(size), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        barrier(back.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dst{read.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint = at;
        D3D12_TEXTURE_COPY_LOCATION src{back.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        check(list->Close(), "close");
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(queue->Signal(fence.Get(), ++serial), "signal");
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        check(fence->SetEventOnCompletion(serial, event), "event");
        need(WaitForSingleObject(event, 30000) == WAIT_OBJECT_0, "the device finished");
        CloseHandle(event);
        Picture out(size_t(W) * H);
        const uint8_t* from{};
        check(read->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint8_t**>(&from))), "map result");
        for (unsigned y = 0; y < H; ++y) std::memcpy(&out[size_t(y) * W], from + size_t(y) * at.Footprint.RowPitch, W * 4);
        read->Unmap(0, nullptr);
        held.clear();
        check(allocator->Reset(), "allocator reset");
        check(list->Reset(allocator.Get(), nullptr), "list reset");
        if (messages) {
            const auto n = messages->GetNumStoredMessages();
            for (UINT64 i = 0; i < n; ++i) {
                SIZE_T length = 0;
                messages->GetMessage(i, nullptr, &length);
                std::vector<char> room(length);
                auto* m = reinterpret_cast<D3D12_MESSAGE*>(room.data());
                messages->GetMessage(i, m, &length);
                if (m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
                    std::fprintf(stderr, "debug layer: %s\n", m->pDescription);
                    std::exit(1);
                }
            }
            messages->ClearStoredMessages();
        }
        return out;
    }
};

static Picture colours() {
    Picture p(size_t(W) * H);
    for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x)
        p[size_t(y) * W + x] = {{uint8_t(x * 255 / (W - 1)), uint8_t(y * 255 / (H - 1)), uint8_t((x * 7 + y * 3) % 256), 255}};
    return p;
}
static bool same(const Pixel& a, const Pixel& b, int by = 0) {
    for (int i = 0; i < 3; ++i) if (std::abs(int(a.c[i]) - b.c[i]) > by) return false;
    return true;
}

static void look(Fixture& f) {
    const auto in = colours();
    const auto run = [&](const fx::LiveLook& want, double aspect = 0) {
        HRESULT hr = E_FAIL;
        auto out = f.present(in, [&](const overlay::Frame& frame) { hr = f.pass.look(frame, want, aspect, true); });
        need(hr == S_OK, "look drawn");
        return out;
    };
    const auto none = f.present(in, [&](const overlay::Frame& frame) {
        need(f.pass.look(frame, {}, 0, true) == S_FALSE, "nothing set, nothing drawn");
    });
    for (size_t i = 0; i < in.size(); ++i) need(same(in[i], none[i]), "the untouched picture");
    std::vector<fx::Grade> grades;
    for (size_t i = 1; i < fx::lookCount; ++i) grades.push_back({static_cast<fx::Look>(i), i % 2 ? 1.f : .55f});
    grades.push_back({fx::Look::original, 1, 1.6f, .8f, .1f});
    grades.push_back({fx::Look::tealOrange, .7f, .4f, 1.3f, -.12f});
    for (const auto& grade : grades) {
        fx::LiveLook want;
        want.grade = grade;
        const auto out = run(want);
        for (size_t i = 0; i < in.size(); ++i) {
            const auto c = fx::gradeColor({in[i].c[0] / 255.f, in[i].c[1] / 255.f, in[i].c[2] / 255.f}, grade);
            const Pixel expect{{uint8_t(std::lround(c[0] * 255)), uint8_t(std::lround(c[1] * 255)), uint8_t(std::lround(c[2] * 255)), 255}};
            if (!same(out[i], expect, 1)) {
                std::fprintf(stderr, "look %d pixel %zu\n", int(grade.look), i);
                need(false, "the picture has the colours of the film");
            }
        }
    }
    {   // Bars as the encoder draws them: 320 / 2.39 = 133.9 lines, (180 - 133.9) / 2 = 23.05.
        fx::LiveLook want;
        want.barAspect = 2.39;
        const auto out = run(want);
        for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; x += 13) {
            const bool bar = y < 23 || y >= H - 23;
            need(same(out[size_t(y) * W + x], bar ? Pixel{{0, 0, 0, 255}} : in[size_t(y) * W + x]), "bars");
        }
    }
    {   // A square film out of a 16:9 picture: the rest stays, darker.
        fx::LiveLook want;
        want.grade.look = fx::Look::noir;
        want.filmWidth = want.filmHeight = 1080;
        const auto out = run(want);
        need(out[size_t(90) * W + 160].c[0] == out[size_t(90) * W + 160].c[1], "inside the film");
        const auto beside = out[size_t(170) * W + 20], before = in[size_t(170) * W + 20];
        need(beside.c[1] < before.c[1] * 3 / 4 && beside.c[1] > before.c[1] / 3, "beside the film");
    }
    {   // The encoder's vignette: cos^4 of the angle, on the code values.
        fx::LiveLook want;
        want.grade.vignette = .5f;
        const auto out = run(want);
        const float angle = .25f + .5f * .95f;
        for (unsigned y = 0; y < H; y += 11) for (unsigned x = 0; x < W; x += 7) {
            const float d = std::hypot(x + .5f - W / 2.f, y + .5f - H / 2.f) / std::hypot(W / 2.f, H / 2.f);
            const float c = std::pow(std::cos(angle * d), 4.f);
            const auto& i = in[size_t(y) * W + x];
            need(same(out[size_t(y) * W + x], {{uint8_t(std::lround(i.c[0] * c)), uint8_t(std::lround(i.c[1] * c)),
                                               uint8_t(std::lround(i.c[2] * c)), 255}}, 1), "vignette");
        }
    }
    {   // Grain: small, both ways, and another one in the next frame.
        fx::LiveLook want;
        want.grain = 6;
        want.seed = 1;
        const auto a = run(want);
        want.seed = 2;
        const auto b = run(want);
        size_t moved = 0;
        for (size_t i = 0; i < in.size(); ++i) {
            need(same(a[i], in[i], 3) && same(b[i], in[i], 3), "grain strength");
            moved += !same(a[i], b[i]);
        }
        need(moved > in.size() / 2, "grain moves");
    }
}

struct Spread { double mean, deviation; };
static Spread measure(const Picture& p, unsigned x0, unsigned x1, unsigned y0, unsigned y1) {
    double sum = 0, square = 0, n = 0;
    for (unsigned y = y0; y < y1; ++y) for (unsigned x = x0; x < x1; ++x) {
        const double v = p[size_t(y) * W + x].c[1];
        sum += v; square += v * v; ++n;
    }
    return {sum / n, std::sqrt(std::max(0., square / n - sum / n * sum / n))};
}

static void depth(Fixture& f, bool inverted) {
    // Stripes everywhere. Left third 1.2 m away, middle 5 m, right third 200 m.
    Picture in(size_t(W) * H);
    for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x) {
        const uint8_t v = ((x / 3) + (y / 3)) % 2 ? 200 : 60;
        in[size_t(y) * W + x] = {{v, v, v, 255}};
    }
    constexpr unsigned dw = W / 2, dh = H / 2, room = dw + 32; // the title's texture is larger than the part it uses
    constexpr float nearM = .1f, farM = 1000.f, fov = 1.f;
    std::vector<float> d(size_t(room) * dh, .5f);
    for (unsigned y = 0; y < dh; ++y) for (unsigned x = 0; x < dw; ++x) {
        const float away = x < dw / 3 ? 1.2f : x < dw * 2 / 3 ? 5.f : 200.f;
        const float ty = std::tan(fov / 2), tx = ty * W / H;
        const float rx = ((x + .5f) / dw * 2 - 1) * tx, ry = ((y + .5f) / dh * 2 - 1) * ty;
        const float z = away / std::sqrt(1 + rx * rx + ry * ry);
        d[size_t(y) * room + x] = inverted ? nearM * (farM - z) / (z * (farM - nearM)) : farM * (z - nearM) / (z * (farM - nearM));
    }
    const auto run = [&](fx::Focus focus, HRESULT expect) {
        HRESULT hr = E_FAIL;
        auto out = f.present(in, [&](const overlay::Frame& frame) {
            auto tex = f.texture(DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, d.data(), room, dh,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            hr = f.pass.focus(frame, {tex.Get(), dw, dh, nearM, farM, fov, inverted}, focus, 0, true);
        });
        need(hr == expect, "focus result");
        return out;
    };
    const auto sharp = run({5, 0}, S_FALSE);
    for (size_t i = 0; i < in.size(); ++i) need(same(in[i], sharp[i]), "no blur asked for, nothing touched");

    // 100 %: 4 pixels here (24 at 1080 lines).
    const auto subject = run({5, 100, .1f}, S_OK);
    const auto original = measure(in, 120, 200, 20, 160);
    const auto middle = measure(subject, 120, 200, 20, 160);
    const auto far_ = measure(subject, 230, 310, 20, 160);
    const auto near_ = measure(subject, 10, 90, 20, 160);
    std::printf("%s: stripes %.1f, subject %.1f, far %.1f, near %.1f (mean %.0f %.0f %.0f)\n", inverted ? "inverted" : "plain",
                original.deviation, middle.deviation, far_.deviation, near_.deviation, middle.mean, far_.mean, near_.mean);
    for (unsigned y = 20; y < 160; ++y) for (unsigned x = 122; x < 198; ++x)
        need(same(in[size_t(y) * W + x], subject[size_t(y) * W + x]), "the subject stays as it is");
    need(far_.deviation < original.deviation * .35, "the background is blurred");
    need(near_.deviation < original.deviation * .35, "what is close is blurred");
    // Half the light of 200 and half that of 60 is code 151.
    need(std::abs(far_.mean - 151) < 3 && std::abs(near_.mean - 151) < 3, "brightness holds");

    const auto distant = run({200, 100, 0}, S_OK);
    need(measure(distant, 230, 310, 20, 160).deviation > original.deviation * .95, "focus on the background");
    need(measure(distant, 120, 200, 20, 160).deviation < original.deviation * .35, "then the middle is soft");
    const auto light = run({5, 25, .1f}, S_OK);
    need(measure(light, 230, 310, 20, 160).deviation > far_.deviation, "less strength, less blur");
}

static void world_edit() {
    using format::ClipWorld;
    std::vector<format::Track> tracks;
    ClipWorld read;
    need(!format::read_world(tracks, read) && !read.any(), "no choice made");
    format::store_world(tracks, {true, 23 * 60 + 30, tracks::weather_hash("rain")});
    format::store_world(tracks, {true, 23 * 60 + 50, tracks::weather_hash("fog")});
    need(tracks.size() == 1 && format::read_world(tracks, read) && read.minute == 23 * 60 + 50, "kept once");
    need(tracks::weather_hash("highpressure") == 0xf5a87b65u, "the title's own number for a weather"); // seen in a run
    need(std::string(tracks::weather_name(read.weather)->label) == "Fog", "its name");
    bool refused = false;
    tracks[0].payload.pop_back();
    try { format::read_world(tracks, read); } catch (const std::exception&) { refused = true; }
    need(refused, "a damaged choice");
    struct Frame { struct { std::optional<world::Clock> clock; } world; uint32_t weather_from{1}, weather_to{2}; float weather_blend{.5f}; };
    Frame frame;
    const world::Clock first{3, 7, 4, 2026, 9, 0, 0, 0};
    frame.world.clock = first;
    frame.world.clock->minute = 15; // 15 minutes into the recording
    tracks::apply_world(frame, {}, first);
    need(frame.world.clock->hour == 9 && frame.weather_from == 1 && frame.weather_blend == .5f, "nothing chosen, nothing changed");
    tracks::apply_world(frame, read, first);
    need(frame.world.clock->hour == 0 && frame.world.clock->minute == 5 && frame.world.clock->day == 7, "runs on over midnight, same day");
    need(frame.weather_from == read.weather && frame.weather_to == read.weather && frame.weather_blend == 0, "one weather");
}

int main() {
    world_edit();
    Fixture f;
    look(f);
    depth(f, true);
    depth(f, false);
    std::puts("look_pass ok");
}
