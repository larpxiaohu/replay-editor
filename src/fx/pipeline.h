// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <dxgicommon.h>
#include <wrl/client.h>
#include <cstdint>

namespace replay::fx {
struct Settings {
    float shutter = 0;             // Fraction of one source-frame interval [0,1].
    float focusDistance = 10;      // Same positive linear view-space units as depth.
    float aperturePixels = 0;      // Circle of confusion at infinity, capped at 24 px.
    float lutMix = 0;
    float shakePixels = 0;
    float shakeHz = 6;
    uint32_t shakeSeed = 0;
    float lutMin[3] = {0,0,0};
    float lutMax[3] = {1,1,1};
};

// Five contiguous shader-visible descriptors: source RGBA SRV, motion XY SRV
// (current minus previous in pixels), positive linear depth SRV, Texture3D LUT
// SRV, destination RGBA UAV. Bind typed null SRVs for unused optional inputs.
// Source and destination have identical nonzero extents, distinct resources.
// See docs/FX.md for synchronization, color and command-list contracts.
class Pipeline {
public:
    HRESULT initialize(ID3D12Device* device, ID3DBlob** compilerMessages = nullptr);
    HRESULT record(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                   UINT firstDescriptor, UINT width, UINT height,
                   double timelineSeconds, const Settings& settings) const;
    // Convert an unfiltered raw UNORM/float SRV into linear scRGB, or encode
    // linear scRGB into a raw UAV. Source and destination are distinct.
    HRESULT convert(ID3D12GraphicsCommandList*, ID3D12DescriptorHeap*, UINT first,
                    UINT width, UINT height, DXGI_COLOR_SPACE_TYPE space, bool encode) const;
    // Running linear-light average of equal-duration shutter samples. Slot 0 is
    // the new sample, slot 2 the preceding RGBA average (null for sample 1).
    // Alternate two distinct UAV-capable history textures between calls.
    HRESULT accumulate(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                       UINT firstDescriptor, UINT width, UINT height, UINT sampleNumber) const;
private:
    struct Parameters;
    HRESULT dispatch(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                     UINT firstDescriptor, const Parameters& parameters) const;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    UINT stride_ = 0;
};
}
