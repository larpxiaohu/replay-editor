// SPDX-License-Identifier: GPL-3.0-only
#include "../src/overlay/composition.h"
#include "../src/overlay/pipelines.h"
#include "../src/export/capture.hpp"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

using namespace replay::overlay;
using Microsoft::WRL::ComPtr;

namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void require(HRESULT hr) { check(SUCCEEDED(hr), "D3D12 operation failed"); }

struct Fixture {
    static constexpr unsigned width = 127, height = 80;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> output, incoming;
    ComPtr<ID3D12DescriptorHeap> targets, images;
    replay::exporting::Capture capture;
    Overlay renderer;

    Fixture() {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        require(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        require(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        D3D12_COMMAND_QUEUE_DESC q{};
        require(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
        require(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)));
        require(device->CreateCommandList(0,q.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)));
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.NumDescriptors = 2;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        require(device->CreateDescriptorHeap(&heap,IID_PPV_ARGS(&targets)));
        heap.NumDescriptors = 1;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        require(device->CreateDescriptorHeap(&heap,IID_PPV_ARGS(&images)));
        // In the game they are ready long before the first title. Here nothing came before.
        require(kit_now(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)->result);
        output = surface();
        incoming = surface();
        device->CreateShaderResourceView(incoming.Get(),nullptr,images->GetCPUDescriptorHandleForHeapStart());
        const float blue[] = {0,0,1,1};
        clear(incoming.Get(),1,blue);
        barrier(incoming.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    ComPtr<ID3D12Resource> surface() {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES memory{};
        memory.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> result;
        require(device->CreateCommittedResource(&memory,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET,nullptr,IID_PPV_ARGS(&result)));
        return result;
    }
    void barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {resource,0,before,after};
        list->ResourceBarrier(1,&b);
    }
    void clear(ID3D12Resource* resource, unsigned index, const float* color) {
        auto h = targets->GetCPUDescriptorHandleForHeapStart();
        h.ptr += index * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        device->CreateRenderTargetView(resource,nullptr,h);
        list->ClearRenderTargetView(h,color,0,nullptr);
    }
    std::vector<BYTE> render(const Composition& edits, uint64_t time, bool withIncoming = true) {
        const float red[] = {1,0,0,1};
        clear(output.Get(),0,red);
        barrier(output.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        Frame f{device.Get(),queue.Get(),list.Get(),output.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,
                DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,D3D12_RESOURCE_STATE_PRESENT};
        IncomingPicture inc = withIncoming
            ? IncomingPicture{incoming.Get(), images->GetCPUDescriptorHandleForHeapStart()}
            : IncomingPicture{};
        require(compose(renderer,f,edits,time,inc));
        capture.record(list.Get(), output.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        barrier(output.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        require(list->Close());
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1,lists);
        capture.wait(queue.Get());
        std::vector<BYTE> pixels;
        capture.copyPixels(pixels, false);
        require(allocator->Reset());
        require(list->Reset(allocator.Get(),nullptr));
        return pixels;
    }
};

void solid(const std::vector<BYTE>& image, int red, int green, int blue) {
    for (size_t i = 0; i < image.size(); i += 4)
        check(abs(image[i]-red) <= 1 && abs(image[i+1]-green) <= 1 && abs(image[i+2]-blue) <= 1,
              "Unexpected transition or card pixel");
}
}

int main() try {
    Fixture f;
    Composition edits;
    edits.transitions.push_back({TransitionKind::Dissolve,10,30});
    solid(f.render(edits,10),255,0,0);
    solid(f.render(edits,20),187,0,188);
    solid(f.render(edits,30),0,0,255);
    for (auto kind : {TransitionKind::ToBlack, TransitionKind::FromBlack,
                      TransitionKind::ToWhite, TransitionKind::FromWhite}) {
        edits.transitions.front().kind = kind;
        const bool white = kind == TransitionKind::ToWhite || kind == TransitionKind::FromWhite;
        const bool from = kind == TransitionKind::FromWhite || kind == TransitionKind::FromBlack;
        const int value = white ? 255 : 0;
        solid(f.render(edits, from ? 10 : 30),value,value,value);
        solid(f.render(edits, from ? 30 : 10),255,0,0);
        solid(f.render(edits,20),white ? 255 : 187,white ? 188 : 0,white ? 188 : 0);
    }
    edits.transitions = {{TransitionKind::ToBlack,0,16667}, {TransitionKind::FromBlack,16667,33333}};
    solid(f.render(edits,16667),0,0,0);
    std::reverse(edits.transitions.begin(), edits.transitions.end());
    edits.transitions.front().kind = TransitionKind::FromWhite;
    solid(f.render(edits,16667),255,255,255);
    edits.transitions.clear();
    TextCue cue;
    cue.text = "Title";
    cue.begin_us = 10; cue.end_us = 50; cue.fade_in_us = cue.fade_out_us = 10;
    cue.height = .25f; cue.x = .25f; cue.y = .25f;
    cue.rgba = 0xff00ff00;
    edits.text.push_back(cue);
    solid(f.render(edits,10),255,0,0);
    const auto full = f.render(edits,20);
    const auto half = f.render(edits,45);
    check(f.render(edits,15) == half, "Fade directions differ");
    unsigned glyphs = 0;
    for (unsigned y=0; y<f.height; ++y) for (unsigned x=0; x<f.width; ++x) {
        auto i = 4*(y*f.width + x);
        if (!full[i+1]) continue;
        check(x >= 31 && y >= 20 && y < 42, "Caption position or size");
        const auto linear = [](int value) { double v = value / 255.; return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        check(std::abs(2*linear(half[i+1])-linear(full[i+1])) <= 0.015 && full[i+2] == 0, "Caption opacity or colour");
        ++glyphs;
    }
    check(glyphs > 20, "Caption missing");
    solid(f.render(edits,50),255,0,0);
    char windows[MAX_PATH]{};
    check(GetWindowsDirectoryA(windows, MAX_PATH) > 0, "Windows font directory");
    const auto font = f.renderer.add_font((std::string(windows) + "/Fonts/arial.ttf").c_str());
    check(font > 0, "Could not register system font");
    edits.text[0].font = font;
    check(f.render(edits,20) != full, "Selected typeface did not change glyphs");
    edits.text[0].text.clear();
    edits.text[0].card_rgba = 0xff000000;
    solid(f.render(edits,15),187,0,0);

    // Exhaustive coverage checks at start (p=0), middle (p=0.5), and end (p=1) for all remaining
    // Wave 4 transitions (DipToBlack/White, 4 Wipes standalone & two-shot, IrisIn/Out, LetterboxIn).
    edits.text.clear();
    auto pixelAt = [&](const std::vector<BYTE>& img, unsigned x, unsigned y) {
        const size_t i = 4 * (size_t(y) * f.width + x);
        return std::array<int, 3>{img[i], img[i + 1], img[i + 2]};
    };
    auto isColor = [](std::array<int, 3> px, int r, int g, int b) {
        return abs(px[0] - r) <= 2 && abs(px[1] - g) <= 2 && abs(px[2] - b) <= 2;
    };
    auto fractionMatching = [&](const std::vector<BYTE>& img, int r, int g, int b) {
        size_t hits = 0;
        for (size_t i = 0; i < img.size(); i += 4)
            if (abs(img[i] - r) <= 2 && abs(img[i + 1] - g) <= 2 && abs(img[i + 2] - b) <= 2) ++hits;
        return double(hits) / double(f.width * f.height);
    };

    // DipToBlack & DipToWhite: 0% -> 100% -> 0%
    for (auto kind : {TransitionKind::DipToBlack, TransitionKind::DipToWhite}) {
        const int v = kind == TransitionKind::DipToWhite ? 255 : 0;
        edits.transitions = {{kind, 100, 300}};
        solid(f.render(edits, 100, false), 255, 0, 0);
        solid(f.render(edits, 200, false), v, v, v);
        solid(f.render(edits, 300, false), 255, 0, 0);
    }

    // 4 Wipes WITHOUT incoming (single-shot reveal from black):
    // p=0 -> 100% black, p=0.5 -> 50% shot on revealed side + 50% black on matte side, p=1 -> 100% shot!
    for (auto kind : {TransitionKind::WipeLeft, TransitionKind::WipeRight,
                      TransitionKind::WipeUp, TransitionKind::WipeDown}) {
        edits.transitions = {{kind, 100, 300}};
        solid(f.render(edits, 100, false), 0, 0, 0);
        const auto mid = f.render(edits, 200, false);
        const double redFrac = fractionMatching(mid, 255, 0, 0);
        const double blkFrac = fractionMatching(mid, 0, 0, 0);
        check(redFrac > 0.45 && redFrac < 0.55 && blkFrac > 0.45 && blkFrac < 0.55,
              "Standalone wipe midpoint must reveal ~50% shot and cover ~50%");
        if (kind == TransitionKind::WipeLeft) {
            check(isColor(pixelAt(mid, 5, f.height / 2), 0, 0, 0), "WipeLeft left side covered at midpoint");
            check(isColor(pixelAt(mid, f.width - 5, f.height / 2), 255, 0, 0), "WipeLeft right side revealed at midpoint");
        } else if (kind == TransitionKind::WipeRight) {
            check(isColor(pixelAt(mid, 5, f.height / 2), 255, 0, 0), "WipeRight left side revealed at midpoint");
            check(isColor(pixelAt(mid, f.width - 5, f.height / 2), 0, 0, 0), "WipeRight right side covered at midpoint");
        } else if (kind == TransitionKind::WipeUp) {
            check(isColor(pixelAt(mid, f.width / 2, 5), 0, 0, 0), "WipeUp top covered at midpoint");
            check(isColor(pixelAt(mid, f.width / 2, f.height - 5), 255, 0, 0), "WipeUp bottom revealed at midpoint");
        } else {
            check(isColor(pixelAt(mid, f.width / 2, 5), 255, 0, 0), "WipeDown top revealed at midpoint");
            check(isColor(pixelAt(mid, f.width / 2, f.height - 5), 0, 0, 0), "WipeDown bottom covered at midpoint");
        }
        // At p=0.80 (matching playhead 0.60 s on wipe 200..700): ~80% shot revealed, ~20% matte.
        const auto p80 = f.render(edits, 260, false);
        const double red80 = fractionMatching(p80, 255, 0, 0);
        check(red80 > 0.76 && red80 < 0.84, "Standalone wipe at p=0.80 must reveal ~80% of shot");
        solid(f.render(edits, 300, false), 255, 0, 0);
    }

    // 4 Wipes WITH incoming (blue): p=0 -> 100% red, p=0.5 -> 50% blue on entry side + 50% red, p=1 -> 100% blue!
    for (auto kind : {TransitionKind::WipeLeft, TransitionKind::WipeRight,
                      TransitionKind::WipeUp, TransitionKind::WipeDown}) {
        edits.transitions = {{kind, 100, 300}};
        solid(f.render(edits, 100, true), 255, 0, 0);
        const auto mid = f.render(edits, 200, true);
        const double redFrac = fractionMatching(mid, 255, 0, 0);
        const double bluFrac = fractionMatching(mid, 0, 0, 255);
        check(redFrac > 0.45 && redFrac < 0.55 && bluFrac > 0.45 && bluFrac < 0.55,
              "Two-shot wipe midpoint must show ~50% outgoing and ~50% incoming");
        if (kind == TransitionKind::WipeLeft)
            check(isColor(pixelAt(mid, f.width - 5, f.height / 2), 0, 0, 255), "Two-shot WipeLeft incoming enters right");
        else if (kind == TransitionKind::WipeRight)
            check(isColor(pixelAt(mid, 5, f.height / 2), 0, 0, 255), "Two-shot WipeRight incoming enters left");
        else if (kind == TransitionKind::WipeUp)
            check(isColor(pixelAt(mid, f.width / 2, f.height - 5), 0, 0, 255), "Two-shot WipeUp incoming enters bottom");
        else
            check(isColor(pixelAt(mid, f.width / 2, 5), 0, 0, 255), "Two-shot WipeDown incoming enters top");
        solid(f.render(edits, 300, true), 0, 0, 255);
    }

    // IrisIn (100% black -> center open / corners black -> 100% shot) & IrisOut (reverse)
    {
        edits.transitions = {{TransitionKind::IrisIn, 100, 300}};
        solid(f.render(edits, 100, false), 0, 0, 0);
        const auto mid = f.render(edits, 200, false);
        check(isColor(pixelAt(mid, f.width / 2, f.height / 2), 255, 0, 0), "IrisIn center open at midpoint");
        check(isColor(pixelAt(mid, 1, 1), 0, 0, 0), "IrisIn corner covered at midpoint");
        solid(f.render(edits, 300, false), 255, 0, 0);

        edits.transitions = {{TransitionKind::IrisOut, 100, 300}};
        solid(f.render(edits, 100, false), 255, 0, 0);
        const auto midOut = f.render(edits, 200, false);
        check(isColor(pixelAt(midOut, f.width / 2, f.height / 2), 255, 0, 0), "IrisOut center open at midpoint");
        check(isColor(pixelAt(midOut, 1, 1), 0, 0, 0), "IrisOut corner covered at midpoint");
        solid(f.render(edits, 300, false), 0, 0, 0);
    }

    // LetterboxIn: 0% bars -> ~14% bars -> ~28% bars (center always untouched)
    {
        edits.transitions = {{TransitionKind::LetterboxIn, 100, 300}};
        solid(f.render(edits, 100, false), 255, 0, 0);
        const auto mid = f.render(edits, 200, false);
        check(isColor(pixelAt(mid, f.width / 2, 1), 0, 0, 0) &&
              isColor(pixelAt(mid, f.width / 2, f.height - 2), 0, 0, 0) &&
              isColor(pixelAt(mid, f.width / 2, f.height / 2), 255, 0, 0),
              "LetterboxIn midpoint bars");
        const auto end = f.render(edits, 300, false);
        const double blkEnd = fractionMatching(end, 0, 0, 0);
        const double redEnd = fractionMatching(end, 255, 0, 0);
        check(blkEnd > 0.24 && blkEnd < 0.32 && redEnd > 0.68 && redEnd < 0.76,
              "LetterboxIn end coverage ~28% bars / ~72% shot");
    }

    std::puts("WARP composition and export readback passed");
    return 0;
} catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
