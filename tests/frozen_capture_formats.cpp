// SPDX-License-Identifier: GPL-3.0-only
// WARP regression test for Frozen Shot dolly export (FFV1 / HDR10) and Frozen
// Shot "Save Still" (P) across R8G8B8A8, B8G8R8A8, R10G10B10A2 (SDR & HDR10),
// and R16G16B16A16_FLOAT (scRGB) back buffers with non-opaque swapchain alpha.
#include "controller/recording_modules.hpp"
#include "export/capture.hpp"
#include "replay/export.hpp"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace replay;
namespace fs = std::filesystem;

namespace {

void check(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

struct WarpDevice {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12DescriptorHeap> rtv;
    ComPtr<ID3D12Fence> fence;
    UINT64 fenceVal{0};

    WarpDevice() {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "CreateDXGIFactory1");
        check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "EnumWarpAdapter");
        check(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "D3D12CreateDevice");
        D3D12_COMMAND_QUEUE_DESC qd{};
        check(SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))), "CreateCommandQueue");
        check(SUCCEEDED(device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc))), "CreateCommandAllocator");
        check(SUCCEEDED(device->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))), "CreateCommandList");
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        check(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv))), "CreateDescriptorHeap");
        check(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "CreateFence");
    }

    ComPtr<ID3D12Resource> makeSurface(DXGI_FORMAT format, unsigned w, unsigned h) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Format = format;
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ComPtr<ID3D12Resource> tex;
        check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&tex))), "CreateCommittedResource");
        return tex;
    }

    void clearSurface(ID3D12Resource* tex, const std::array<float, 4>& rgba) {
        device->CreateRenderTargetView(tex, nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {tex, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &b);
        list->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(), rgba.data(), 0, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
    }

    void executeAndReset() {
        check(SUCCEEDED(list->Close()), "Close list");
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(SUCCEEDED(queue->Signal(fence.Get(), ++fenceVal)), "Signal");
        check(SUCCEEDED(fence->SetEventOnCompletion(fenceVal, nullptr)), "Wait fence");
        check(SUCCEEDED(alloc->Reset()), "Reset alloc");
        check(SUCCEEDED(list->Reset(alloc.Get(), nullptr)), "Reset list");
    }
};

std::vector<uint8_t> decodeMkvRgba(const fs::path& ffmpeg, const fs::path& mkv, const fs::path& scratch) {
    const fs::path raw = scratch / (mkv.stem().wstring() + L".rgba");
    std::wstring cmd = L"\"" + ffmpeg.wstring() + L"\" -v error -y -i \"" + mkv.wstring() +
        L"\" -f rawvideo -pix_fmt rgba \"" + raw.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    check(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, nullptr, &si, &pi) != 0, "Launch ffmpeg decode");
    check(WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0, "Wait ffmpeg decode");
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    check(code == 0, "ffmpeg decode failed");
    std::ifstream in(raw, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {});
}

std::vector<uint8_t> decodePngRgba(const fs::path& png, unsigned expectedW, unsigned expectedH) {
    ComPtr<IWICImagingFactory> factory;
    check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory))), "WIC factory");
    ComPtr<IWICBitmapDecoder> decoder;
    check(SUCCEEDED(factory->CreateDecoderFromFilename(png.c_str(), nullptr, GENERIC_READ,
                                                       WICDecodeMetadataCacheOnDemand, &decoder)), "WIC open PNG");
    ComPtr<IWICBitmapFrameDecode> frame;
    check(SUCCEEDED(decoder->GetFrame(0, &frame)), "WIC frame");
    UINT w = 0, h = 0;
    check(SUCCEEDED(frame->GetSize(&w, &h)) && w == expectedW && h == expectedH, "PNG size mismatch");
    ComPtr<IWICFormatConverter> conv;
    check(SUCCEEDED(factory->CreateFormatConverter(&conv)), "WIC converter");
    check(SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)), "WIC RGBA");
    std::vector<uint8_t> pixels(size_t(w) * h * 4);
    check(SUCCEEDED(conv->CopyPixels(nullptr, w * 4, UINT(pixels.size()), pixels.data())), "WIC CopyPixels");
    return pixels;
}

void assertSolidRgba(const std::vector<uint8_t>& buf, size_t byteOffset, size_t pixelCount,
                     std::array<int, 3> expectedRgb, int tol, const char* label) {
    check(byteOffset + pixelCount * 4 <= buf.size(), label);
    for (size_t i = 0; i < pixelCount; ++i) {
        const size_t o = byteOffset + i * 4;
        const int r = buf[o + 0], g = buf[o + 1], b = buf[o + 2], a = buf[o + 3];
        if (std::abs(r - expectedRgb[0]) > tol ||
            std::abs(g - expectedRgb[1]) > tol ||
            std::abs(b - expectedRgb[2]) > tol ||
            a != 255) {
            throw std::runtime_error(std::string(label) + ": got RGBA(" +
                std::to_string(r) + "," + std::to_string(g) + "," +
                std::to_string(b) + "," + std::to_string(a) + ") expected (" +
                std::to_string(expectedRgb[0]) + "," + std::to_string(expectedRgb[1]) + "," +
                std::to_string(expectedRgb[2]) + ",255)");
        }
    }
}

struct FormatCase {
    const char* name;
    DXGI_FORMAT format;
    DXGI_COLOR_SPACE_TYPE space;
    std::array<float, 4> clear0;
    std::array<float, 4> clear1;
    std::array<int, 3> expect0;
    std::array<int, 3> expect1;
    int tol;
    bool supportsHdr10Export;
};

uint64_t dummyEpoch() { return 1; }

} // namespace

int wmain(int argc, wchar_t** argv) try {
    check(argc == 2, "Expected absolute ffmpeg.exe path");
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "CoInitializeEx");
    const fs::path ffmpeg = argv[1];
    const fs::path work = fs::current_path() / (L"frozen-fmt-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(work);
    fs::create_directories(work / L"clips");

    WarpDevice warp;
    constexpr unsigned W = 66, H = 40; // Non-aligned width exercises row-pitch padding.

    // Every case intentionally sets swapchain alpha to 0.0f or 1/3 (85/255)
    // to match DXGI_ALPHA_MODE_IGNORE title back buffers.
    const std::vector<FormatCase> cases = {
        // Exact 15 Dec 08:03 swapchain format (format=28, alpha=0 and alpha=85/255).
        {"r8g8b8a8_zero_alpha", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
         {0.80f, 0.40f, 0.20f, 0.0f}, {0.20f, 0.60f, 0.80f, 85.f / 255.f},
         {204, 102, 51}, {51, 153, 204}, 1, false},
        // BGRA8 with zero alpha (verifies no R/B swap on FFV1 OR Save Still).
        {"b8g8r8a8_zero_alpha", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
         {0.80f, 0.40f, 0.20f, 0.0f}, {0.20f, 0.60f, 0.80f, 85.f / 255.f},
         {204, 102, 51}, {51, 153, 204}, 1, false},
        // 10-bit SDR R10G10B10A2_UNORM with 2-bit alpha = 0 and 1/3.
        {"r10g10b10a2_sdr", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
         {0.80f, 0.40f, 0.20f, 0.0f}, {0.50f, 0.50f, 0.50f, 1.f / 3.f},
         {204, 102, 51}, {128, 128, 128}, 2, false},
        // 10-bit HDR10 PQ R10G10B10A2_UNORM with alpha = 0.0f.
        // Frame 0: 203-nit Rec.709 red in PQ BT.2020; Frame 1: sRGB 0.5 mid-grey in PQ BT.2020.
        {"r10g10b10a2_hdr10", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
         {0.532546f, 0.327023f, 0.220068f, 0.0f}, {0.427019f, 0.427019f, 0.427019f, 0.0f},
         {238, 0, 0}, {128, 128, 128}, 3, true},
        // FP16 linear scRGB R16G16B16A16_FLOAT with alpha = 0.0f.
        // Frame 0: 203-nit red (203/80 = 2.5375); Frame 1: sRGB 0.5 mid-grey (0.54313 scRGB).
        {"r16g16b16a16_scrgb", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
         {2.5375f, 0.0f, 0.0f, 0.0f}, {0.54313f, 0.54313f, 0.54313f, 0.0f},
         {238, 0, 0}, {128, 128, 128}, 2, true},
    };

    uint64_t nextFrame = 1;
    for (const auto& tc : cases) {
        auto surface = warp.makeSurface(tc.format, W, H);

        // 1. Frozen Shot Dolly Export path: Session (FFV1 pix_fmt=bgra) -> opaque RGBA8.
        {
            exporting::Settings s{};
            s.ffmpeg = ffmpeg;
            s.output = work / (std::string(tc.name) + ".mkv");
            s.frames = 2;
            s.fpsNumerator = 60;
            s.fpsDenominator = 1;
            s.codec = exporting::Codec::Ffv1;
            exporting::Clock clk{[] { return true; }, [](unsigned, unsigned) { return true; }, [] {}};
            exporting::Session session(s, clk);

            for (unsigned f = 0; f < 2; ++f) {
                warp.clearSurface(surface.Get(), f == 0 ? tc.clear0 : tc.clear1);
                check(session.record(f, warp.list.Get(), surface.Get(), tc.space), tc.name);
                warp.executeAndReset();
                session.drain(warp.queue.Get(), true);
            }
            const auto deadline = GetTickCount64() + 20000;
            while (session.progress().phase == exporting::Phase::Encoding && GetTickCount64() < deadline) {
                Sleep(10);
                session.poll();
            }
            check(session.progress().phase == exporting::Phase::Complete, tc.name);

            const auto decoded = decodeMkvRgba(ffmpeg, s.output, work);
            check(decoded.size() == size_t(W) * H * 4 * 2, tc.name);
            assertSolidRgba(decoded, 0, size_t(W) * H, tc.expect0, tc.tol, tc.name);
            assertSolidRgba(decoded, size_t(W) * H * 4, size_t(W) * H, tc.expect1, tc.tol, tc.name);
        }

        // 2. Frozen Shot "Save Still" (P) path: RecordingModules::request_still_capture + on_retired.
        {
            surface->AddRef();
            const ULONG baselineRefs = surface->Release();

            controller::RecordingModules mods(work / L"clips", dummyEpoch);
            mods.submission_available(true);
            replay_editor::ui::Snapshot snap{};

            warp.clearSurface(surface.Get(), tc.clear0);
            XiaohuPresent p{};
            p.device = warp.device.Get();
            p.queue = warp.queue.Get();
            p.back_buffer = surface.Get();
            p.command_list = warp.list.Get();
            p.width = W;
            p.height = H;
            p.format = static_cast<uint32_t>(tc.format);
            p.frame = nextFrame++;
            p.timestamp_ns = p.frame * 16666667ull;

            check(mods.request_still_capture(p, tc.space, snap), tc.name);
            warp.executeAndReset();
            mods.frame_retired(p.frame, true);

            std::vector<controller::Modules::StillCaptureEvent> events;
            const auto deadline = GetTickCount64() + 10000;
            while (events.empty() && GetTickCount64() < deadline) {
                mods.snapshot(snap);
                events = mods.take_still_capture_events();
                if (events.empty()) Sleep(10);
            }
            check(events.size() == 1 && events[0].ok && fs::is_regular_file(events[0].path), tc.name);
            const auto pngRgba = decodePngRgba(events[0].path, W, H);
            assertSolidRgba(pngRgba, 0, size_t(W) * H, tc.expect0, tc.tol, tc.name);

            // Verify zero backbuffer COM refcount leak after on_retired still completion.
            surface->AddRef();
            const ULONG afterRefs = surface->Release();
            check(afterRefs == baselineRefs, "Still capture leaked backbuffer COM reference");
        }

        // 3. HDR10 export path (HEVC 10-bit PQ) for HDR10 and scRGB sources with alpha = 0.0f.
        if (tc.supportsHdr10Export) {
            exporting::Settings s{};
            s.ffmpeg = ffmpeg;
            s.output = work / (std::string(tc.name) + "-hdr10.mp4");
            s.frames = 2;
            s.fpsNumerator = 60;
            s.fpsDenominator = 1;
            s.codec = exporting::Codec::HevcHdr10Cpu;
            exporting::Clock clk{[] { return true; }, [](unsigned, unsigned) { return true; }, [] {}};
            exporting::Session session(s, clk);

            for (unsigned f = 0; f < 2; ++f) {
                warp.clearSurface(surface.Get(), f == 0 ? tc.clear0 : tc.clear1);
                check(session.record(f, warp.list.Get(), surface.Get(), tc.space), tc.name);
                warp.executeAndReset();
                session.drain(warp.queue.Get(), true);
            }
            const auto deadline = GetTickCount64() + 30000;
            while (session.progress().phase == exporting::Phase::Encoding && GetTickCount64() < deadline) {
                Sleep(10);
                session.poll();
            }
            check(session.progress().phase == exporting::Phase::Complete, "HDR10 export failed");
            check(fs::is_regular_file(s.output) && fs::file_size(s.output) > 0, "Empty HDR10 output");
        }

        std::cout << "frozen_capture_formats passed: " << tc.name << '\n';
    }

    fs::remove_all(work);
    CoUninitialize();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "frozen_capture_formats FAILED: " << e.what() << '\n';
    CoUninitialize();
    return 1;
}
