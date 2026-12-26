// SPDX-License-Identifier: GPL-3.0-only
#include "look_pass.hpp"
#include "../color/surface.h"
#include "../fence_wait.hpp"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <vector>

namespace replay::fx {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char shader[] =
#include "../color/transfer.inc"
#include "look_pass.inc"
;
struct Parameters {
    float size[2], halfSize[2];
    float picture[4];
    float depthSize[2], nearM, farM;
    float tangent[2], focus, sharp;
    float aperture, limit; UINT inverted, space;
    UINT srgbView, look; float intensity, saturation;
    float contrast, brightness, vignette, bar;
    UINT grain, seed; float outside; UINT colour;
};
static_assert(sizeof(Parameters) == 32 * sizeof(UINT));
constexpr auto half_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr unsigned slots = 6, tables = 8, views = 3;

bool srgb(DXGI_FORMAT f) { return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; }
DXGI_FORMAT plain(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM
        : f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM : f;
}
DXGI_FORMAT depthView(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
struct Pipelines {
    HRESULT result = E_FAIL;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> half, gather, focus, look;
};
Pipelines make(ComPtr<ID3D12Device> device, DXGI_FORMAT format) {
    Pipelines out;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, views, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, sizeof(Parameters) / sizeof(UINT)};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &range};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxAnisotropy = 1;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC desc{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> bytes, vs;
    out.result = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, nullptr);
    if (FAILED(out.result)) return out;
    out.result = device->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&out.root));
    if (FAILED(out.result)) return out;
    const auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& code) {
        ComPtr<ID3DBlob> messages;
        const auto hr = D3DCompile(shader, sizeof(shader) - 1, "ReplayLook", nullptr, nullptr, entry, target,
                                   D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &messages);
        if (FAILED(hr) && messages) OutputDebugStringA(static_cast<const char*>(messages->GetBufferPointer()));
        return hr;
    };
    out.result = compile("vs", "vs_5_0", vs);
    if (FAILED(out.result)) return out;
    const auto pipeline = [&](const char* entry, DXGI_FORMAT target, ComPtr<ID3D12PipelineState>& pso) {
        ComPtr<ID3DBlob> ps;
        out.result = compile(entry, "ps_5_0", ps);
        if (FAILED(out.result)) return false;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
        p.pRootSignature = out.root.Get();
        p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        p.RasterizerState.DepthClipEnable = TRUE;
        p.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        p.SampleMask = UINT_MAX;
        p.SampleDesc.Count = p.NumRenderTargets = 1;
        p.RTVFormats[0] = target;
        p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        out.result = device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&pso));
        return SUCCEEDED(out.result);
    };
    (void)(pipeline("half_ps", half_format, out.half) && pipeline("gather_ps", half_format, out.gather) &&
           pipeline("focus_ps", format, out.focus) && pipeline("look_ps", format, out.look));
    return out;
}
void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    if (a == b) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    list->ResourceBarrier(1, &barrier);
}
// The largest rectangle of this shape in the middle of `in`.
void shape(float (&in)[4], double aspect) {
    if (!(aspect > 0) || !std::isfinite(aspect)) return;
    const double w = double(in[2]) - in[0], h = double(in[3]) - in[1];
    const double fitW = std::min(w, h * aspect), fitH = std::min(h, w / aspect);
    // A shape that differs by a rounded pixel is the same one.
    if (w - fitW < 3 && h - fitH < 3) return;
    const float x = float(std::floor((w - fitW) / 2)), y = float(std::floor((h - fitH) / 2));
    in[0] += x; in[2] -= x; in[1] += y; in[3] -= y;
}
}

struct LookPass::State {
    // What a list in flight may still use. Replaced as a whole when the window changes.
    struct Surfaces {
        ComPtr<ID3D12Resource> scene, half, gathered;
        ComPtr<ID3D12DescriptorHeap> srv, rtv;
    };
    struct Retired { UINT64 serial{}; Surfaces surfaces; Pipelines pipelines; };
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    std::future<Pipelines> making;
    Pipelines pipelines;
    Surfaces surfaces;
    std::vector<Retired> retired;
    DXGI_FORMAT format{};
    UINT64 width{};
    UINT height{};
    std::array<UINT64, slots> stamps{};
    unsigned slot{}, table{};
    UINT stride{}, rtvStride{};
    UINT64 serial{};
    bool recorded{};

    ~State() {
        if (making.valid()) making.wait();
        if (!fence) return;
        bool idle = false;
        safety::guard([&] {
            if (recorded && FAILED(queue->Signal(fence.Get(), ++serial))) return;
            idle = SUCCEEDED(wait_for_fence(fence.Get(), serial));
        });
        if (idle) return;
        // The card may still read these: leave them alive.
        retired.push_back({0, std::move(surfaces), std::move(pipelines)});
        (void)new std::vector<Retired>(std::move(retired));
        fence.Detach();
        queue.Detach();
        device.Detach();
    }
    void begin() {
        if (!fence) return;
        if (recorded) {
            if (FAILED(queue->Signal(fence.Get(), ++serial))) return;
            stamps[slot] = serial;
            slot = (slot + 1) % slots;
            recorded = false;
        }
        table = 0;
        const auto done = fence->GetCompletedValue();
        retired.erase(std::remove_if(retired.begin(), retired.end(),
            [done](const Retired& r) { return r.serial <= done; }), retired.end());
    }
    static bool usable(const overlay::Frame& f, D3D12_RESOURCE_DESC& desc) {
        if (!f.device || !f.queue || !f.commands || !f.buffer) return false;
        desc = f.buffer->GetDesc();
        return desc.Width && desc.Height && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            desc.SampleDesc.Count == 1 && desc.MipLevels == 1 && desc.DepthOrArraySize == 1 &&
            (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) && color::supported(f.format, f.color_space) &&
            f.commands->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
    }
    // The serial after which nothing recorded so far is in use any more.
    UINT64 after() const { return serial + (recorded ? 1 : 0); }
    bool start(const overlay::Frame& f) {
        if (fence && device.Get() == f.device && queue.Get() == f.queue && format == f.format) return true;
        if (making.valid()) {
            if (making.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
            making.get();
        }
        if (fence && (device.Get() != f.device || queue.Get() != f.queue)) {
            // Another device or queue: everything has to be off the old one first.
            if (recorded || fence->GetCompletedValue() < serial) return false;
            retired.clear();
            surfaces = {};
            pipelines = {};
            fence.Reset();
            stamps.fill(0);
            serial = 0;
        } else if (fence) {
            retired.push_back({after(), std::move(surfaces), std::move(pipelines)});
            surfaces = {};
            pipelines = {};
        }
        device = f.device;
        queue = f.queue;
        format = f.format;
        if (!fence && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        making = std::async(std::launch::async, make, device, format);
        return true;
    }
    HRESULT ready(const overlay::Frame& f, bool exact, D3D12_RESOURCE_DESC& desc) {
        if (!usable(f, desc)) return DXGI_ERROR_UNSUPPORTED;
        if (!start(f)) return exact ? E_PENDING : S_FALSE;
        if (making.valid()) {
            if (!exact && making.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return S_FALSE;
            pipelines = making.get();
        }
        if (FAILED(pipelines.result)) return pipelines.result;
        if (stamps[slot] > fence->GetCompletedValue()) {
            if (!exact) return S_FALSE;
            const auto hr = wait_for_fence(fence.Get(), stamps[slot]);
            if (FAILED(hr)) return hr;
        }
        if (surfaces.scene && width == desc.Width && height == desc.Height) return S_OK;
        if (surfaces.scene) {
            retired.push_back({after(), std::move(surfaces), {}});
            surfaces = {};
        }
        Surfaces made;
        const auto heap = defaultHeap();
        auto tex = desc;
        tex.Alignment = 0;
        tex.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        tex.Format = plain(f.format);
        tex.Flags = D3D12_RESOURCE_FLAG_NONE;
        HRESULT hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_COPY_DEST,
                                                     nullptr, IID_PPV_ARGS(&made.scene));
        if (FAILED(hr)) return hr;
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, slots * tables * views,
                                      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        hr = device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&made.srv));
        if (FAILED(hr)) return hr;
        hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        hr = device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&made.rtv));
        if (FAILED(hr)) return hr;
        stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        rtvStride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        surfaces = std::move(made);
        width = desc.Width;
        height = desc.Height;
        return S_OK;
    }
    static D3D12_HEAP_PROPERTIES defaultHeap() {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        return heap;
    }
    // Only the depth of field needs these.
    HRESULT halves() {
        if (surfaces.half) return S_OK;
        const auto heap = defaultHeap();
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex.Width = (width + 1) / 2;
        tex.Height = (height + 1) / 2;
        tex.DepthOrArraySize = tex.MipLevels = 1;
        tex.SampleDesc.Count = 1;
        tex.Format = half_format;
        tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ComPtr<ID3D12Resource> made[2];
        for (auto& r : made) {
            const auto hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex,
                D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&r));
            if (FAILED(hr)) return hr;
        }
        surfaces.half = std::move(made[0]);
        surfaces.gathered = std::move(made[1]);
        return S_OK;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE target(unsigned index, ID3D12Resource* r, DXGI_FORMAT fmt) {
        auto h = surfaces.rtv->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(index) * rtvStride;
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = fmt;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device->CreateRenderTargetView(r, &view, h);
        return h;
    }
    struct Read { ID3D12Resource* resource; DXGI_FORMAT format; };
    void draw(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso, const Parameters& p,
              D3D12_CPU_DESCRIPTOR_HANDLE rtv, UINT64 w, UINT h, const std::array<Read, views>& reads) {
        const auto at = (slot * tables + table++ % tables) * views;
        auto cpu = surfaces.srv->GetCPUDescriptorHandleForHeapStart();
        auto gpu = surfaces.srv->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr += SIZE_T(at) * stride;
        gpu.ptr += UINT64(at) * stride;
        for (const auto& read : reads) {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = read.format;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(read.resource, &view, cpu);
            cpu.ptr += stride;
        }
        ID3D12DescriptorHeap* heaps[]{surfaces.srv.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(pipelines.root.Get());
        list->SetPipelineState(pso);
        list->SetGraphicsRoot32BitConstants(0, sizeof(p) / sizeof(UINT), &p, 0);
        list->SetGraphicsRootDescriptorTable(1, gpu);
        const D3D12_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
        const D3D12_RECT rect{0, 0, LONG(w), LONG(h)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &rect);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
    }
    Parameters parameters(const overlay::Frame& f, double pictureAspect) const {
        Parameters p{};
        p.size[0] = float(width);
        p.size[1] = float(height);
        p.halfSize[0] = float((width + 1) / 2);
        p.halfSize[1] = float((height + 1) / 2);
        p.picture[2] = p.size[0];
        p.picture[3] = p.size[1];
        shape(p.picture, pictureAspect);
        p.space = UINT(f.color_space);
        p.srgbView = srgb(f.format);
        p.outside = 1;
        return p;
    }
    void takeScene(const overlay::Frame& f) {
        transition(f.commands, f.buffer, f.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        f.commands->CopyResource(surfaces.scene.Get(), f.buffer);
        transition(f.commands, f.buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        transition(f.commands, surfaces.scene.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        recorded = true;
    }
    void giveBack(const overlay::Frame& f) {
        transition(f.commands, f.buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, f.state);
        transition(f.commands, surfaces.scene.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
};

LookPass::LookPass() = default;
LookPass::~LookPass() = default;

void LookPass::begin() { if (state_) state_->begin(); }

void LookPass::warm(const overlay::Frame& f) {
    D3D12_RESOURCE_DESC desc{};
    if (!State::usable(f, desc)) return;
    if (!state_) state_ = std::make_unique<State>();
    (void)state_->start(f);
}

HRESULT LookPass::focus(const overlay::Frame& f, const DepthPicture& depth, const Focus& want,
                        double pictureAspect, bool exact) {
    if (!std::isfinite(want.blurPercent) || want.blurPercent <= .05f || !std::isfinite(want.metres) || want.metres <= 0)
        return S_FALSE;
    if (!depth.resource || !depth.width || !depth.height || !(depth.nearMetres > 0) ||
        !(depth.farMetres > depth.nearMetres) || !std::isfinite(depth.farMetres) ||
        !(depth.verticalFov > .01f) || !(depth.verticalFov < 3.1f)) return E_INVALIDARG;
    const auto dd = depth.resource->GetDesc();
    const auto view = depthView(dd.Format);
    if (view == DXGI_FORMAT_UNKNOWN || dd.SampleDesc.Count != 1 || depth.width > dd.Width || depth.height > dd.Height)
        return DXGI_ERROR_UNSUPPORTED;
    if (!state_) state_ = std::make_unique<State>();
    auto& s = *state_;
    D3D12_RESOURCE_DESC desc{};
    HRESULT hr = s.ready(f, exact, desc);
    if (hr != S_OK) return hr;
    hr = s.halves();
    if (FAILED(hr)) return hr;
    auto p = s.parameters(f, pictureAspect > 0 ? pictureAspect : double(depth.width) / depth.height);
    p.depthSize[0] = float(depth.width);
    p.depthSize[1] = float(depth.height);
    p.nearM = depth.nearMetres;
    p.farM = depth.farMetres;
    p.inverted = depth.inverted;
    p.tangent[1] = std::tan(depth.verticalFov / 2);
    p.tangent[0] = p.tangent[1] * (p.picture[2] - p.picture[0]) / (p.picture[3] - p.picture[1]);
    p.focus = std::clamp(want.metres, .05f, 10000.f);
    p.sharp = std::isfinite(want.sharpMetres) ? std::clamp(want.sharpMetres, 0.f, p.focus * .9f) : 0.f;
    p.aperture = std::min(want.blurPercent, 100.f) / 100 * 24 * (p.picture[3] - p.picture[1]) / 1080;
    p.limit = std::max(1.f, p.aperture * 1.25f);
    constexpr auto rest = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto drawn = D3D12_RESOURCE_STATE_RENDER_TARGET;
    auto* list = f.commands;
    const auto colour = plain(f.format);
    const auto w = (s.width + 1) / 2;
    const auto h = (s.height + 1) / 2;
    s.takeScene(f);
    transition(list, depth.resource, rest, rest | read);
    s.draw(list, s.pipelines.half.Get(), p, s.target(0, s.surfaces.half.Get(), half_format), w, h,
           {{{s.surfaces.scene.Get(), colour}, {depth.resource, view}, {nullptr, half_format}}});
    transition(list, s.surfaces.half.Get(), drawn, read);
    s.draw(list, s.pipelines.gather.Get(), p, s.target(1, s.surfaces.gathered.Get(), half_format), w, h,
           {{{s.surfaces.half.Get(), half_format}, {nullptr, DXGI_FORMAT_R32_FLOAT}, {nullptr, half_format}}});
    transition(list, s.surfaces.gathered.Get(), drawn, read);
    s.draw(list, s.pipelines.focus.Get(), p, s.target(2, f.buffer, f.format), s.width, s.height,
           {{{s.surfaces.scene.Get(), colour}, {depth.resource, view}, {s.surfaces.gathered.Get(), half_format}}});
    transition(list, s.surfaces.half.Get(), read, drawn);
    transition(list, s.surfaces.gathered.Get(), read, drawn);
    transition(list, depth.resource, rest | read, rest);
    s.giveBack(f);
    return S_OK;
}

HRESULT LookPass::look(const overlay::Frame& f, const LiveLook& want, double pictureAspect, bool exact) {
    if (!want.any()) return S_FALSE;
    if (!state_) state_ = std::make_unique<State>();
    auto& s = *state_;
    D3D12_RESOURCE_DESC desc{};
    const HRESULT hr = s.ready(f, exact, desc);
    if (hr != S_OK) return hr;
    auto p = s.parameters(f, pictureAspect);
    if (want.filmWidth && want.filmHeight) shape(p.picture, double(want.filmWidth) / want.filmHeight);
    p.outside = want.outside;
    const auto& g = want.grade;
    const bool lut = gradeNeedsLut(g);
    const auto in = [](float v, float low, float high, float none) {
        return std::isfinite(v) ? std::clamp(v, low, high) : none;
    };
    p.look = lut ? UINT(g.look) : 0;
    p.intensity = in(g.intensity, 0, 1, 0);
    p.saturation = in(g.saturation, 0, 2, 1);
    p.contrast = in(g.contrast, .5f, 1.5f, 1);
    p.brightness = in(g.brightness, -.3f, .3f, 0);
    // The angle the encoder's filter gets for the same slider.
    const float v = in(g.vignette, 0, 1, 0);
    p.vignette = v > 1e-4f ? .25f + v * .95f : 0;
    p.grain = want.grain;
    p.seed = UINT(want.seed);
    p.colour = lut || p.vignette > 0 || p.grain;
    if (want.barAspect > 0) {
        const double w = double(p.picture[2]) - p.picture[0], h = double(p.picture[3]) - p.picture[1];
        const double bar = std::floor((h - w / want.barAspect) / 2);
        if (bar >= 1 && bar * 2 < h) p.bar = float(bar);
    }
    if (!p.colour && !(p.bar > 0)) return S_FALSE;
    s.takeScene(f);
    s.draw(f.commands, s.pipelines.look.Get(), p, s.target(2, f.buffer, f.format), s.width, s.height,
           {{{s.surfaces.scene.Get(), plain(f.format)}, {nullptr, DXGI_FORMAT_R32_FLOAT}, {nullptr, half_format}}});
    s.giveBack(f);
    return S_OK;
}
}
