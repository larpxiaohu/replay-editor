// SPDX-License-Identifier: GPL-3.0-only
// Standalone D3D12 software-device pixel test. No window, game or host executable.
#include "overlay.h"
#include "../src/overlay/host_overlay.h"
#include "imgui.h"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace replay::overlay;
using Microsoft::WRL::ComPtr;

static void check(HRESULT hr) {
    if (FAILED(hr)) { std::fprintf(stderr, "HRESULT %08lx\n", static_cast<unsigned long>(hr)); std::exit(1); }
}

static void white(void*) {
    auto size = ImGui::GetIO().DisplaySize;
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled({0,0},{size.x/2,size.y},IM_COL32(255,255,255,128));
    draw->AddRectFilled({size.x/2,0},size,IM_COL32_WHITE);
}

static XiaohuPresentCallbackV2 negotiated{};
extern "C" __declspec(dllexport) int32_t xiaohu_on_present_v2(XiaohuPresentCallbackV2 cb) {
    negotiated = cb;
    return 1;
}

struct Fixture {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 serial{};
    HostOverlay host{[](void*, const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE&) noexcept {
        return Ui{nullptr,nullptr,white};
    }, nullptr};

    Fixture() {
        XiaohuModApi api{};
        api.version = XIAOHU_MOD_API_VERSION;
        api.size = sizeof(api);
        api.on_present = [](XiaohuPresentCallback) { return 0; };
        if (!host.attach(api) || !negotiated) std::exit(1);
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        D3D12_COMMAND_QUEUE_DESC q{};
        check(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
        check(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)));
        check(device->CreateCommandList(0, q.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
        check(list->Close());
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }

    void frame(unsigned size, DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE color) {
        check(allocator->Reset());
        check(list->Reset(allocator.Get(), nullptr));
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex.Width = tex.Height = size;
        tex.DepthOrArraySize = tex.MipLevels = tex.SampleDesc.Count = 1;
        tex.Format = fmt;
        tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ComPtr<ID3D12Resource> target, readback;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_PRESENT,
                                              nullptr, IID_PPV_ARGS(&target)));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors=1;
        ComPtr<ID3D12DescriptorHeap> clearHeap;
        check(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&clearHeap)));
        auto handle=clearHeap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(target.Get(),nullptr,handle);
        D3D12_RESOURCE_BARRIER clearBarrier{};
        clearBarrier.Transition={target.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&clearBarrier);
        constexpr float black[4]={0,0,0,1};
        list->ClearRenderTargetView(handle,black,0,nullptr);
        std::swap(clearBarrier.Transition.StateBefore,clearBarrier.Transition.StateAfter);
        list->ResourceBarrier(1,&clearBarrier);
        Frame f{device.Get(),queue.Get(),list.Get(),target.Get(),fmt,color,D3D12_RESOURCE_STATE_PRESENT};
        XiaohuPresentV2 p{sizeof(XiaohuPresentV2),
            {device.Get(),queue.Get(),target.Get(),list.Get(),size,size,UINT(fmt)}, UINT(color)};
        negotiated(&p);
        HRESULT hr = host.last_result();
        // A format change can skip until the previous list's queue marker retires.
        // The first of a format or size is made on another thread meanwhile.
        for (int i = 0; hr == S_FALSE && i < 4000; ++i) {
            sync();
            Sleep(5);
            negotiated(&p);
            hr = host.last_result();
        }
        if (hr != S_OK) { std::fprintf(stderr,"overlay %08lx\n", static_cast<unsigned long>(hr)); std::exit(1); }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 bytes{};
        device->GetCopyableFootprints(&tex,0,1,0,&footprint,nullptr,nullptr,&bytes);
        D3D12_RESOURCE_DESC buf{};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Width = bytes;
        buf.Height = buf.DepthOrArraySize = buf.MipLevels = buf.SampleDesc.Count = 1;
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        check(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buf,D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr,IID_PPV_ARGS(&readback)));
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {target.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1,&barrier);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = target.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.pResource = readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        check(list->Close());
        ID3D12CommandList* submit[] = {list.Get()};
        queue->ExecuteCommandLists(1, submit);
        if (size == 113) {
            // Hold the overlay's queue marker behind a CPU-controlled fence.
            // A format switch must return promptly until that marker retires.
            ComPtr<ID3D12Fence> gate;
            check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)));
            check(queue->Wait(gate.Get(), 1));
            ComPtr<ID3D12CommandAllocator> nextAllocator;
            ComPtr<ID3D12GraphicsCommandList> nextList;
            check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&nextAllocator)));
            check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, nextAllocator.Get(), nullptr, IID_PPV_ARGS(&nextList)));
            Frame next = f;
            next.commands = nextList.Get();
            next.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            if (host.renderer().present(next, {nullptr,nullptr,white}) != S_FALSE) std::exit(1);
            check(nextList->Close());
            check(gate->Signal(1));
            sync();
        }
        sync();
        void* mapped{};
        check(readback->Map(0,nullptr,&mapped));
        const auto* row = static_cast<unsigned char*>(mapped) + (size/2) * footprint.Footprint.RowPitch;
        const unsigned stride = fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
        unsigned pixel{};
        std::memcpy(&pixel,row+(size/2)*stride,4);
        unsigned half{};
        std::memcpy(&half,row+(size/4)*stride,4);
        readback->Unmap(0,nullptr);
        // Check white at 203 nits in HDR10 (PQ 0.5807) and scRGB (half 2.5375).
        bool ok = pixel == 0xffffffff;
        if (color == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            ok = (pixel & 1023) >= 593 && (pixel & 1023) <= 596;
        if (color == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
            ok = (pixel & 65535) >= 0x4112 && (pixel & 65535) <= 0x4114;
        if (color == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            ok &= (half & 1023) >= 519 && (half & 1023) <= 524;
        else if (color == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
            ok &= (half & 65535) >= 0x3d15 && (half & 65535) <= 0x3d1b;
        else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM)
            ok &= (half & 1023) >= 751 && (half & 1023) <= 756;
        else
            ok &= (half & 255) >= 187 && (half & 255) <= 189;
        std::printf("half %08x ",half);
        std::printf("%ux%u format %d color %d pixel %08x %s\n",size,size,fmt,color,pixel,ok?"PASS":"FAIL");
        if (!ok) std::exit(1);
    }

    void sync() {
        check(queue->Signal(fence.Get(), ++serial));
        check(fence->SetEventOnCompletion(serial, nullptr));
        check(device->GetDeviceRemovedReason());
    }
};

int main() {
    XiaohuPresent p{};
    p.format = DXGI_FORMAT_R10G10B10A2_UNORM;
    if (host_frame(p).color_space != DXGI_COLOR_SPACE_CUSTOM ||
        host_frame(p,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709).color_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)
        return 1;
    Fixture t;
    t.frame(64, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    t.frame(113, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    t.frame(80, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    t.frame(82, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    t.frame(96, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    t.frame(97, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    t.frame(64, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
}
