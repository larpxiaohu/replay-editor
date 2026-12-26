// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <atomic>
#include <cstddef>
#include <memory>

namespace replay::overlay {

// What the card needs once to draw the interface over one kind of picture.
// The driver has answered in 20 ms and in 7.6 s for these two small pipelines,
// so they are never made on the game's present.
struct Kit {
    Microsoft::WRL::ComPtr<ID3D12RootSignature> uiRoot, blendRoot;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> uiPipeline;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> blendPipeline; // none for scRGB, drawn to directly
    HRESULT result = E_FAIL;
};

// The kit for this device and picture, shared by every overlay. Null while it
// is being made on a thread of its own, which the first call starts.
std::shared_ptr<const Kit> kit(ID3D12Device*, DXGI_FORMAT, DXGI_COLOR_SPACE_TYPE);
// The same, waited for. Tests only.
std::shared_ptr<const Kit> kit_now(ID3D12Device*, DXGI_FORMAT, DXGI_COLOR_SPACE_TYPE);

using Log = void (*)(const char* utf8, size_t length);
inline std::atomic<Log> log_sink{nullptr};
void log_line(const char* format, ...) noexcept;

// Tests: called on the making thread ahead of the work.
inline std::atomic<void (*)()> before_pipelines{nullptr};
}
