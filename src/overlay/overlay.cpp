// SPDX-License-Identifier: GPL-3.0-only
#include "../fence_wait.hpp"
#include "overlay.h"
#include "../color/surface.h"
#include "composite.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_dx12.h"

#include <wrl/client.h>
#include <array>
#include <bitset>
#include <chrono>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace replay::overlay {
namespace {
constexpr unsigned frames = 3;
constexpr unsigned descriptor_count = 4096;
constexpr unsigned images_per_frame = 256;
using Clock = std::chrono::steady_clock;

struct CurrentContext {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit CurrentContext(ImGuiContext* ctx) { ImGui::SetCurrentContext(ctx); }
    ~CurrentContext() { ImGui::SetCurrentContext(previous); }
};


}

struct Overlay::State {
    std::unique_ptr<Composite> composite;
    static constexpr unsigned compositeIndex = descriptor_count + images_per_frame * frames;
    ImGuiContext* ctx;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12DescriptorHeap> rtv, srv;
    ComPtr<ID3D12Fence> fence;
    std::array<UINT64, frames> stamps{};
    std::bitset<descriptor_count> descriptors;
    std::array<std::vector<ComPtr<ID3D12Resource>>, frames> images;
    bool painting = false;
    unsigned slot = 0;
    unsigned stride = 0;
    UINT64 serial = 0;
    bool recorded = false;
    bool initialized = false;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DXGI_COLOR_SPACE_TYPE color{};
    Clock::time_point last{};

    State() {
        auto* old = ImGui::GetCurrentContext();
        IMGUI_CHECKVERSION();
        ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::SetCurrentContext(old);
    }

    HRESULT mark_submission() {
        if (!recorded) return S_OK;
        auto hr = queue->Signal(fence.Get(), ++serial);
        if (FAILED(hr)) return hr;
        stamps[slot] = serial;
        recorded = false;
        slot = (slot + 1) % frames;
        return S_OK;
    }

    void clear() {
        if (initialized) ImGui_ImplDX12_Shutdown();
        initialized = false;
        composite.reset();
        device.Reset();
        queue.Reset();
        srv.Reset();
        rtv.Reset();
        fence.Reset();
        descriptors.reset();
        for (auto& owned : images) owned.clear();
        stamps.fill(0);
        slot = 0;
        serial = 0;
        recorded = false;
    }

    ~State() {
        {
            CurrentContext use(ctx);
            clear();
        }
        ImGui::DestroyContext(ctx);
    }

    static void allocate(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                         D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        auto& self = *static_cast<State*>(info->UserData);
        for (unsigned i = 0; i < descriptor_count; ++i) {
            if (self.descriptors.test(i)) continue;
            self.descriptors.set(i);
            *cpu = self.srv->GetCPUDescriptorHandleForHeapStart();
            *gpu = self.srv->GetGPUDescriptorHandleForHeapStart();
            cpu->ptr += SIZE_T(i) * self.stride;
            gpu->ptr += UINT64(i) * self.stride;
            return;
        }
        // The backend callback cannot report failure. Only its font atlas uses this pool.
        *cpu = {};
        *gpu = {};
    }

    static void release(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                        D3D12_GPU_DESCRIPTOR_HANDLE) {
        auto& self = *static_cast<State*>(info->UserData);
        self.descriptors.reset((cpu.ptr - self.srv->GetCPUDescriptorHandleForHeapStart().ptr) / self.stride);
    }

    HRESULT initialize(const Frame& f) {
        device = f.device;
        queue = f.queue;
        format = f.format;
        color = f.color_space;
        auto hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (FAILED(hr)) return hr;
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = 1; // OMSetRenderTargets copies the CPU descriptor during recording.
        hr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&rtv));
        if (FAILED(hr)) return hr;
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = compositeIndex + 2;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&srv));
        if (FAILED(hr)) return hr;
        stride = device->GetDescriptorHandleIncrementSize(desc.Type);
        ImGui_ImplDX12_InitInfo info;
        info.Device = device.Get();
        info.CommandQueue = queue.Get();
        info.NumFramesInFlight = frames;
        if (color != DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
            composite = std::make_unique<Composite>();
            auto cpu = srv->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += SIZE_T(compositeIndex) * stride;
            hr = composite->initialize(device.Get(),f.buffer->GetDesc(),format,color,cpu,stride);
            if (FAILED(hr)) return hr;
        }
        info.RTVFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
        info.OutputColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        info.UserData = this;
        info.SrvDescriptorHeap = srv.Get();
        info.SrvDescriptorAllocFn = allocate;
        info.SrvDescriptorFreeFn = release;
        initialized = ImGui_ImplDX12_Init(&info);
        return initialized && ImGui_ImplDX12_CreateDeviceObjects() ? S_OK : E_FAIL;
    }
};

Overlay::Overlay() = default;
Overlay::~Overlay() {
    if (!state_) return;
    bool retired = false;
    safety::guard([&] {
        retired = SUCCEEDED(state_->mark_submission()) &&
            SUCCEEDED(wait_for_fence(state_->fence.Get(),state_->serial));
    });
    // A hung queue or faulted renderer can still own live GPU references.
    if (!retired) state_.release();
}

UINT64 Overlay::texture(ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE srv) {
    if (!state_) return 0;
    auto& s = *state_;
    auto& owned = s.images[s.slot];
    if (!s.painting || !resource || !srv.ptr || owned.size() == images_per_frame) return 0;
    const auto index = descriptor_count + s.slot * images_per_frame + owned.size();
    auto dest = s.srv->GetCPUDescriptorHandleForHeapStart();
    auto id = s.srv->GetGPUDescriptorHandleForHeapStart();
    dest.ptr += index * s.stride;
    id.ptr += index * s.stride;
    owned.emplace_back(resource);
    s.device->CopyDescriptorsSimple(1, dest, srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return id.ptr;
}

int Overlay::add_font(const char* path) {
    if (!path || !*path) return -1;
    if (!state_) state_ = std::make_unique<State>();
    CurrentContext use(state_->ctx);
    auto* atlas = ImGui::GetIO().Fonts;
    if (atlas->Locked) return -1;
    size_t length = 0;
    void* bytes = ImFileLoadToMemory(path, "rb", &length);
    if (!bytes) return -1;
    if (!length || length > INT_MAX) {
        IM_FREE(bytes);
        return -1;
    }
    if (atlas->Fonts.empty()) atlas->AddFontDefault();
    // The atlas takes ownership of the buffer.
    return atlas->AddFontFromMemoryTTF(bytes, static_cast<int>(length)) ? atlas->Fonts.Size - 1 : -1;
}

HRESULT Overlay::present(const Frame& f, const Ui& ui, bool exact) {
    // A hidden frame still owes the queue marker for the last visible draw.
    if (!ui.paint && (!state_ || !state_->recorded)) return S_FALSE;
    if (!state_) state_ = std::make_unique<State>();
    auto& s = *state_;
    CurrentContext use(s.ctx);
    auto hr = s.mark_submission();
    if (FAILED(hr)) {
        if (FAILED(s.device->GetDeviceRemovedReason())) s.clear();
        return hr;
    }
    if (!ui.paint) return S_FALSE;
    if (!f.device || !f.queue || !f.commands || !f.buffer) return E_POINTER;
    const auto desc = f.buffer->GetDesc();
    if (!desc.Width || !desc.Height) return S_FALSE;
    if (!color::supported(f.format, f.color_space) || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        desc.SampleDesc.Count != 1 || desc.MipLevels != 1 || desc.DepthOrArraySize != 1 ||
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
        f.commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        f.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return DXGI_ERROR_UNSUPPORTED;

    if (!s.initialized || s.device.Get() != f.device || s.queue.Get() != f.queue ||
        s.format != f.format || s.color != f.color_space ||
        (s.composite && (s.composite->width != desc.Width || s.composite->height != desc.Height))) {
        if (s.fence && s.fence->GetCompletedValue() < s.serial) return exact ? E_PENDING : S_FALSE;
        s.clear();
        hr = s.initialize(f);
        if (FAILED(hr)) { s.clear(); return hr; }
    }
    if (s.fence->GetCompletedValue() < s.stamps[s.slot]) return exact ? E_PENDING : S_FALSE;
    s.images[s.slot].clear();

    auto& io = ImGui::GetIO();
    const auto now = Clock::now();
    io.DisplaySize = ImVec2(float(desc.Width), float(desc.Height));
    io.DeltaTime = s.last == Clock::time_point{} ? 1.f / 60.f : std::chrono::duration<float>(now-s.last).count();
    if (io.DeltaTime <= 0.f) io.DeltaTime = 1.f / 60.f;
    s.last = now;
    if (ui.input) ui.input(ui.user, io);
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    s.painting = true;
    try {
        ui.paint(ui.user);
    } catch (...) {
        safety::disable();
        s.painting = false;
        ImGui::EndFrame();
        return E_FAIL;
    }
    s.painting = false;
    ImGui::Render();
    auto* data = ImGui::GetDrawData();
    if (!data->TotalVtxCount) return S_FALSE;

    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = f.format;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    auto rtv = s.rtv->GetCPUDescriptorHandleForHeapStart();
    if (s.composite) {
        s.composite->begin(f,rtv);
    } else {
        f.device->CreateRenderTargetView(f.buffer,&view,rtv);
        Composite::transition(f.commands,f.buffer,f.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    f.commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {s.srv.Get()};
    f.commands->SetDescriptorHeaps(1, heaps);
    const bool drawn = ImGui_ImplDX12_RenderDrawData(data, f.commands);
    if (s.composite) {
        auto gpu = s.srv->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += UINT64(State::compositeIndex) * s.stride;
        f.commands->SetDescriptorHeaps(1,heaps);
        s.composite->finish(f,rtv,gpu);
    } else {
        Composite::transition(f.commands,f.buffer,D3D12_RESOURCE_STATE_RENDER_TARGET,f.state);
    }
    s.recorded = true;
    return drawn ? S_OK : E_FAIL;
}
} // namespace replay::overlay
