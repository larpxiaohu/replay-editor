#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>
#include <memory>
#include <string>
#include <vector>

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

// Readable from 720 lines up: 14 pixels there, 18 at 1080, 36 at 2160. Only
// the height counts, so an ultrawide picture gets no larger letters.
inline float text_size(unsigned height) {
    const float size = float(int(float(height) / 60.f + .5f));
    return size < 14.f ? 14.f : size > 48.f ? 48.f : size;
}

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
    // Typefaces for text and titles, first the main one, then those that fill in
    // what it lacks (`text_faces` in fonts.hpp). One choice for all overlays and
    // for stills. Takes effect with the next drawn frame. The size of the
    // editor's own text follows the height of the picture.
    static void set_text(const std::vector<std::string>& trusted_paths);
    // S_FALSE: nothing drawn, and that includes the first frames, for which the
    // pipelines are still being made on another thread. Exact mode reports
    // E_PENDING instead, as when the current GPU slot is still in use.
    HRESULT present(const Frame&, const Ui&, bool exact = false);
private:
    struct Stage;
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace replay::overlay
