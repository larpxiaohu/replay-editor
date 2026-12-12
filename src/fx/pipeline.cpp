// SPDX-License-Identifier: GPL-3.0-only
#include "pipeline.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>

#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"d3d12.lib")

namespace replay::fx {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char kernel[] =
#include "../color/transfer.inc"
#include "kernel.inc"
;
}
struct Pipeline::Parameters {
    UINT width, height;
    float shutter, focus, aperture, lutMix, shakeX, shakeY;
    float lutMin[3]; UINT sampleNumber; float lutMax[3]; UINT conversion;
};
namespace {

float noise(uint32_t i) {
    i ^= i >> 16;
    i *= 0x7feb352du;
    i ^= i >> 15;
    i *= 0x846ca68bu;
    i ^= i >> 16;
    return (i >> 8) * (2.0f / 16777215.0f) - 1.0f;
}
float displacement(double phase, uint32_t seed) {
    const double whole = std::floor(phase);
    // Keep signed timeline positions periodic without overflowing integer casts.
    const auto index = static_cast<uint32_t>(static_cast<int64_t>(std::fmod(whole,4294967296.0)));
    float t = static_cast<float>(phase - whole);
    t = t*t*(3-2*t);
    const float a = noise(index + seed);
    return a + t * (noise(index + seed + 1) - a);
}
bool between(float v, float low, float high) { return v >= low && v <= high; }
}

HRESULT Pipeline::initialize(ID3D12Device* device, ID3DBlob** errors) {
    if (errors) *errors = nullptr;
    if (!device) return E_POINTER;
    ComPtr<ID3DBlob> shader, messages, signature;
    HRESULT hr = D3DCompile(kernel,sizeof(kernel)-1,"ReplayFx",nullptr,nullptr,"main",
                            "cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&shader,&messages);
    if (FAILED(hr)) {
        if (errors) *errors = messages.Detach();
        return hr;
    }
    D3D12_DESCRIPTOR_RANGE ranges[] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,4,0,0,0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,4}
    };
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0,0,sizeof(Parameters)/sizeof(UINT)};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2,ranges};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxAnisotropy = 1;
    D3D12_ROOT_SIGNATURE_DESC desc{2,params,1,&sampler,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    messages.Reset();
    hr = D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&messages);
    if (FAILED(hr)) {
        if (errors) *errors = messages.Detach();
        return hr;
    }
    ComPtr<ID3D12RootSignature> root;
    hr = device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),
                                     IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root.Get();
    pipeline.CS = {shader->GetBufferPointer(),shader->GetBufferSize()};
    ComPtr<ID3D12PipelineState> pso;
    hr = device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&pso));
    if (FAILED(hr)) return hr;
    root_.Swap(root);
    pso_.Swap(pso);
    stride_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return S_OK;
}

HRESULT Pipeline::record(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                         UINT first, UINT width, UINT height, double time, const Settings& s) const {
    const double phase = time * s.shakeHz;
    if (!std::isfinite(phase) || !between(s.shutter,0,1) || !between(s.lutMix,0,1) ||
        !between(s.aperturePixels,0,24) || !std::isfinite(s.focusDistance) || s.focusDistance <= 0 ||
        !between(s.shakeHz,0,120) || !between(s.shakePixels,0,256)) return E_INVALIDARG;
    Parameters p{width,height,s.shutter,s.focusDistance,s.aperturePixels,s.lutMix};
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(s.lutMin[axis]) || !std::isfinite(s.lutMax[axis]) ||
            s.lutMin[axis] >= s.lutMax[axis]) return E_INVALIDARG;
    }
    std::memcpy(p.lutMin,s.lutMin,sizeof(p.lutMin));
    std::memcpy(p.lutMax,s.lutMax,sizeof(p.lutMax));
    p.shakeX = s.shakePixels * displacement(phase,s.shakeSeed);
    p.shakeY = s.shakePixels * displacement(phase,s.shakeSeed ^ 0xb5297a4du);
    return dispatch(list,heap,first,p);
}

HRESULT Pipeline::convert(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                          UINT first, UINT width, UINT height, DXGI_COLOR_SPACE_TYPE space, bool encode) const {
    if (space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 &&
        space != DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 &&
        space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return E_INVALIDARG;
    Parameters p{};
    p.width = width;
    p.height = height;
    p.conversion = (encode ? 0x200u : 0x100u) | static_cast<UINT>(space);
    return dispatch(list,heap,first,p);
}

HRESULT Pipeline::accumulate(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                             UINT first, UINT width, UINT height, UINT sampleNumber) const {
    if (!sampleNumber || sampleNumber > 65536) return E_INVALIDARG;
    Parameters p{};
    p.width = width;
    p.height = height;
    p.sampleNumber = sampleNumber;
    return dispatch(list,heap,first,p);
}

HRESULT Pipeline::dispatch(ID3D12GraphicsCommandList* list, ID3D12DescriptorHeap* heap,
                           UINT first, const Parameters& p) const {
    static_assert(sizeof(Parameters) == 16 * sizeof(UINT));
    const UINT width = p.width, height = p.height;
    if (!list || !heap) return E_POINTER;
    if (!pso_) return E_UNEXPECTED;
    auto desc = heap->GetDesc();
    if (desc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
        !(desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ||
        desc.NumDescriptors < 5 || first > desc.NumDescriptors - 5 ||
        width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return E_INVALIDARG;
    auto table = heap->GetGPUDescriptorHandleForHeapStart();
    table.ptr += UINT64(first) * stride_;
    list->SetDescriptorHeaps(1,&heap);
    list->SetComputeRootSignature(root_.Get());
    list->SetPipelineState(pso_.Get());
    list->SetComputeRoot32BitConstants(0,sizeof(p)/sizeof(UINT),&p,0);
    list->SetComputeRootDescriptorTable(1,table);
    list->Dispatch((width+7)/8,(height+7)/8,1);
    return S_OK;
}
}
