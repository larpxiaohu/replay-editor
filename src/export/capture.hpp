// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <dxgicommon.h>
#include <vector>
namespace replay::exporting {
class Capture {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D12Device> device;
    Ptr<ID3D12Resource> readback;
    Ptr<ID3D12Resource> pendingSource;
    Ptr<ID3D12Fence> fence;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    D3D12_RESOURCE_DESC shape{};
    DXGI_COLOR_SPACE_TYPE space{};
    UINT64 serial = 0;
    enum class Pixels { sdr, pq48, pq10 };
    void copyRows(std::vector<BYTE>&, Pixels);
public:
    void copyPq10(std::vector<BYTE>& frame) { copyRows(frame, Pixels::pq10); }
    void record(ID3D12GraphicsCommandList*, ID3D12Resource*, DXGI_COLOR_SPACE_TYPE);
    // An unacknowledged command list may still execute after teardown. Only the
    // copy's destination is ours to keep. The host owns the back buffer: one
    // reference left behind would block every later resize.
    void retainPendingCopy() {
        if (pendingSource) {
            pendingSource.Reset();
            readback.Detach();
        }
    }
    ~Capture() { retainPendingCopy(); }
    void wait(ID3D12CommandQueue*);
    void copyPixels(std::vector<BYTE>&, bool hdr10);
    UINT width() const { return static_cast<UINT>(shape.Width); }
    UINT height() const { return shape.Height; }
    bool bgra() const;
};
}
