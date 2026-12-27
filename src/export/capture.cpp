// SPDX-License-Identifier: GPL-3.0-only
#include "capture.hpp"
#include "../fence_wait.hpp"
#include "../color/sdr_row.h"
#include "../color/hdr_row.h"
#include <stdexcept>
namespace replay::exporting {
static void require(HRESULT hr, const char* op) {
    if (FAILED(hr)) throw std::runtime_error(op);
}
bool Capture::bgra() const {
    return shape.Format == DXGI_FORMAT_B8G8R8A8_UNORM || shape.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}
void Capture::record(ID3D12GraphicsCommandList* list, ID3D12Resource* buffer, DXGI_COLOR_SPACE_TYPE colorSpace) {
    if (!list || !buffer || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        throw std::runtime_error("Missing direct queue or back buffer");
    auto desc = buffer->GetDesc();
    Ptr<ID3D12Device> commandDevice, sourceDevice;
    require(list->GetDevice(IID_PPV_ARGS(&commandDevice)), "Get capture device");
    require(buffer->GetDevice(IID_PPV_ARGS(&sourceDevice)), "Get source device");
    if (sourceDevice.Get() != commandDevice.Get() || (device && device.Get() != commandDevice.Get()))
        throw std::runtime_error("Capture device changed");
    if (!device) {
        shape = desc;
        space = colorSpace;
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
            desc.DepthOrArraySize != 1 || desc.MipLevels != 1 ||
            !color::supported(desc.Format,space))
            throw std::runtime_error("Unsupported capture format or missing swapchain color space");

        device = commandDevice;
        UINT64 size;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &size);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC staging{};
        staging.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        staging.Width = size;
        staging.Height = staging.SampleDesc.Count = 1;
        staging.DepthOrArraySize = staging.MipLevels = 1;
        staging.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        require(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&staging,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)), "Allocate readback");
        require(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)), "Create capture fence");
    } else {
        if (colorSpace != space || desc.Width != shape.Width || desc.Height != shape.Height || desc.Format != shape.Format ||
            desc.SampleDesc.Count != 1 || desc.Dimension != shape.Dimension || desc.DepthOrArraySize != 1 || desc.MipLevels != 1)
            throw std::runtime_error("Capture surface changed during export");
    }
    pendingSource = buffer;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {buffer,0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1,&barrier);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = readback.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    src.pResource = buffer;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
    std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
    list->ResourceBarrier(1,&barrier);
}
void Capture::wait(ID3D12CommandQueue* q) {
    if (!q) throw std::runtime_error("Missing submission queue");
    require(q->Signal(fence.Get(),++serial), "Signal capture fence");
    require(wait_for_fence(fence.Get(),serial,60000), "Capture fence failed or timed out");
    pendingSource.Reset();
}
void Capture::copyPixels(std::vector<BYTE>& frame, bool hdr10) {
    copyRows(frame, hdr10 ? Pixels::pq48 : Pixels::sdr);
}
void Capture::copyRows(std::vector<BYTE>& frame, Pixels layout) {
    const size_t rowBytes = size_t(width()) * (layout == Pixels::pq48 ? 6 : 4);
    // Allocate scratch before mapping. PQ swapchains are already packed RGB10.
    std::vector<BYTE> converted;
    if (layout == Pixels::pq10 && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
        converted.resize(size_t(width())*6);
    frame.resize(height() * rowBytes);
    void* mapped;
    require(readback->Map(0,nullptr,&mapped), "Map capture readback");
    const char* row = static_cast<const char*>(mapped) + footprint.Offset;
    for (UINT y=0; y<height(); ++y) {
        auto* dst = frame.data() + y * rowBytes;
        if (layout == Pixels::pq10) {
            if (converted.empty()) {
                std::memcpy(dst,row,rowBytes);
                for (UINT x=0; x<width(); ++x) {
                    uint32_t packed;
                    std::memcpy(&packed,dst+size_t(x)*4,4);
                    packed |= 3u<<30;
                    std::memcpy(dst+size_t(x)*4,&packed,4);
                }
            } else {
                color::hdrRow(reinterpret_cast<const uint8_t*>(row),converted.data(),width(),space);
                for (UINT x=0; x<width(); ++x) {
                    uint16_t rgb[3];
                    std::memcpy(rgb,converted.data()+size_t(x)*6,sizeof(rgb));
                    uint32_t packed=3u<<30;
                    for (unsigned c=0; c<3; ++c)
                        packed |= ((uint32_t(rgb[c])*1023+32767)/65535) << (10*c);
                    std::memcpy(dst+size_t(x)*4,&packed,4);
                }
            }
        } else if (layout == Pixels::pq48)
            color::hdrRow(reinterpret_cast<const uint8_t*>(row),dst,width(),space);
        else {
            if (shape.Format == DXGI_FORMAT_R10G10B10A2_UNORM || shape.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
                color::sdrRow(row,dst,width(),space);
            else
                std::memcpy(dst,row,rowBytes);
            // Swapchain back buffers present with DXGI_ALPHA_MODE_IGNORE; the
            // title leaves non-display shader data (e.g. 0 or 85) in alpha.
            // Force opaque alpha so FFV1 (bgra), PNG (rgba), and stills never
            // carry transparent holes.
            for (UINT x=0; x<width(); ++x)
                dst[size_t(x)*4+3]=255;
        }
        if (y+1 < height()) row += footprint.Footprint.RowPitch;
    }
    D3D12_RANGE written{};
    readback->Unmap(0,&written);
}
}
