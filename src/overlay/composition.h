// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "overlay.h"
#include "replay/visible_part.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace replay::overlay {

struct TextCue {
    uint64_t begin_us{}, end_us{}, fade_in_us{}, fade_out_us{};
    std::string text; // UTF-8, including newlines
    int font{}; // index returned by Overlay::add_font, or 0 for default
    float x{}, y{}; // anchor relative to the output rectangle
    float height = 0.05f; // font size relative to output height
    uint32_t rgba = 0xffffffff; // R in least significant byte
    uint32_t card_rgba{}; // optional full-screen title card behind the text
    uint8_t align{}; // 0=left, 1=center, 2=right
    bool shadow{}; // optional drop shadow behind glyphs
};

enum class TransitionKind {
    ToBlack, FromBlack, ToWhite, FromWhite, Dissolve,
    DipToBlack, DipToWhite, WipeLeft, WipeRight, WipeUp, WipeDown,
    IrisIn, IrisOut, LetterboxIn
};
struct Transition {
    TransitionKind kind{};
    uint64_t begin_us{}, end_us{}; // both endpoints sampled; end must exceed begin
};
struct Composition {
    std::vector<TextCue> text;
    std::vector<Transition> transitions; // at most one active at each sample
    Visible visible;                     // texts stay inside
};
struct IncomingPicture {
    // Opaque SDR sRGB-encoded pixels in a plain UNORM SRV, on the frame device.
    // Keep in PIXEL_SHADER_RESOURCE through submission. The outgoing picture
    // already occupies Frame::buffer. At the next clip boundary switch the base.
    ID3D12Resource* resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE srv{};
};

// Use a dedicated Overlay for project content. Call once per submitted list,
// before editor UI or in exporting::Settings::compose. E_PENDING means retry
// the same project timestamp. S_FALSE means no visible edit at this time.
HRESULT compose(Overlay&, const Frame&, const Composition&, uint64_t time_us,
                IncomingPicture incoming = {});
}
