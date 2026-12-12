#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>
#include <memory>

struct ImGuiIO;

namespace replay::overlay {

// Called on the Present thread, after the last game draw. The host submits
// this open DIRECT list to queue before invoking us again (or detaching).
struct Frame {
    ID3D12Device* device;
    ID3D12CommandQueue* queue;
    ID3D12GraphicsCommandList* commands;
    ID3D12Resource* buffer;
    DXGI_FORMAT format;
    DXGI_COLOR_SPACE_TYPE color_space;
    D3D12_RESOURCE_STATES state; // entry and exit state
};

struct Ui {
    void* user = nullptr;
    void (*input)(void*, ImGuiIO&) = nullptr; // drain events on render thread
    void (*paint)(void*) = nullptr;
};

class Overlay {
public:
    Overlay();
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;
    // Inside paint(), import a CPU SRV from a non-shader-visible heap. The
    // resource must stay in PIXEL_SHADER_RESOURCE through submission. The ID
    // is valid only for this draw. Zero means skip this image.
    UINT64 texture(ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE srv);
    int add_font(const char* trusted_ttf_path);
    // Exact mode reports E_PENDING when the current GPU slot is still in use.
    HRESULT present(const Frame&, const Ui&, bool exact = false);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace replay::overlay
