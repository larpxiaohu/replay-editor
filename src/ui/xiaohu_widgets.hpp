// SPDX-License-Identifier: GPL-3.0-only
// The editor's own controls. Each one keeps ImGui's identity (GetID of its label) and behaviour
// (mouse, keys, controller, text entry) and only looks different. Several of them lie in one row:
// what it is at the left, the control beside it; in a narrow panel the name goes above.
#pragma once
#include "xiaohu_theme.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace replay_editor::ui::xh {
inline float unit() { return ImGui::GetFontSize() / 15.f; }
inline ImU32 tint(ImU32 colour) { return ImGui::GetColorU32(colour); } // paler while disabled
inline ImVec2 text_size(const char* words) { return ImGui::CalcTextSize(words, nullptr, true); }

// ---- drawing

inline void gradient(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 top, ImU32 bottom, float round, ImDrawFlags corners = 0) {
    const int first = draw->VtxBuffer.Size;
    draw->AddRectFilled(a, b, tint(top), round, corners);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size, a, {a.x, b.y}, tint(top), tint(bottom));
}
inline void glow(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 colour, float round, float reach, int strength) {
    constexpr int layers = 4;
    for (int i = layers; i > 0; --i) {
        const float e = reach * float(i) / layers;
        draw->AddRectFilled({a.x - e, a.y - e}, {b.x + e, b.y + e}, tint(fade(colour, strength)), round + e);
    }
}
// No heavier face is loaded; a second pass a hair to the right reads as one.
inline void strong(ImDrawList* draw, float size, ImVec2 at, ImU32 colour, const char* words, const char* end = nullptr) {
    const float off = std::max(.5f, size / 34.f);
    if (!end) end = ImGui::FindRenderedTextEnd(words);
    draw->AddText(nullptr, size, at, tint(colour), words, end);
    draw->AddText(nullptr, size, {at.x + off, at.y}, tint(colour), words, end);
}
inline float width_at(float size, const char* words, const char* end = nullptr) {
    return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, words, end).x;
}
// Every figure takes the same room, so that a running time stands still. Without a list it measures.
inline float figures(ImDrawList* draw, float size, ImVec2 at, ImU32 colour, const char* words, bool heavy = false) {
    const float cell = width_at(size, "0");
    float x = at.x;
    for (const char* p = words; *p;) {
        const char* next = p + 1;
        while ((*next & 0xc0) == 0x80) ++next; // one letter, however many bytes
        const float own = width_at(size, p, next);
        const bool digit = *p >= '0' && *p <= '9';
        if (draw) {
            const ImVec2 where{x + (digit ? (cell - own) / 2 : 0), at.y};
            if (heavy) strong(draw, size, where, colour, p, next);
            else draw->AddText(nullptr, size, where, tint(colour), p, next);
        }
        x += digit ? cell : own;
        p = next;
    }
    return x - at.x;
}
// As much of it as fits, with dots where it was cut.
inline std::string fitted(std::string words, float size, float width) {
    if (words.empty() || width <= 0) return {};
    if (width_at(size, words.c_str(), words.c_str() + words.size()) + size * .06f <= width) return words;
    if (width_at(size, "...") + size * .06f > width) return {};
    while (!words.empty()) {
        // One whole letter: its bytes from the last to the first.
        auto byte = static_cast<unsigned char>(words.back());
        words.pop_back();
        while ((byte & 0xc0) == 0x80 && !words.empty()) {
            byte = static_cast<unsigned char>(words.back());
            words.pop_back();
        }
        while (!words.empty() && words.back() == ' ') words.pop_back();
        const auto shown = words + "...";
        if (width_at(size, shown.c_str()) + size * .06f <= width) return shown;
    }
    return {};
}
// Our mark, in a square of the given size.
inline void emblem(ImDrawList* draw, ImVec2 at, float size) {
    const float k = size / 24;
    const auto p = [&](float x, float y) { return ImVec2{at.x + x * k, at.y + y * k}; };
    const ImVec2 wings[] = {p(2, 3), p(8.2f, 3), p(12, 9.2f), p(15.8f, 3), p(22, 3), p(15.2f, 12),
                            p(22, 21), p(15.8f, 21), p(12, 14.8f), p(8.2f, 21), p(2, 21), p(8.8f, 12)};
    draw->AddConcavePolyFilled(wings, IM_ARRAYSIZE(wings), tint(amber));
    draw->AddTriangleFilled(p(10.2f, 3), p(13.8f, 3), p(12, 6.4f), tint(IM_COL32(253, 230, 138, 255)));
    draw->AddTriangleFilled(p(10.2f, 21), p(12, 17.6f), p(13.8f, 21), tint(amberDeep));
}
inline void chevron(ImDrawList* draw, ImVec2 middle, float size, ImU32 colour, bool up = false) {
    const float d = up ? -size * .5f : size * .5f;
    const ImVec2 line[] = {{middle.x - size, middle.y - d}, {middle.x, middle.y + d}, {middle.x + size, middle.y - d}};
    draw->AddPolyline(line, 3, tint(colour), 0, std::max(1.4f, size * .36f));
}
// A small word in a rounded field, e.g. 3D or REC. Returns its width.
inline float chip_width(const char* words) { return width_at(ImGui::GetFontSize() * .78f, words) + 11 * unit(); }
inline float chip(ImDrawList* draw, ImVec2 at, const char* words, ImU32 colour) {
    const float u = unit(), size = ImGui::GetFontSize() * .78f, height = ImGui::GetFontSize() * 1.2f;
    const float width = chip_width(words);
    draw->AddRectFilled(at, {at.x + width, at.y + height}, tint(fade(colour, 12)), 5 * u);
    draw->AddRect(at, {at.x + width, at.y + height}, tint(fade(colour, 84)), 5 * u);
    draw->AddText(nullptr, size, {at.x + 5.5f * u, at.y + (height - size) / 2}, tint(colour), words);
    return width;
}

// ---- windows

// Call straight after Begin(): the shadow round the window and the thin light along its top edge.
inline void shell() {
    const auto* window = ImGui::GetCurrentWindow();
    if (window->Hidden || window->SkipItems) return;
    const float u = unit(), r = window->WindowRounding;
    const float deep = std::clamp(window->Size.y / (ImGui::GetFontSize() * 12), .3f, 1.f); // a small sign throws a small shadow
    const ImVec2 a = window->Pos, b{a.x + window->Size.x, a.y + window->Size.y};
    auto* under = ImGui::GetBackgroundDrawList();
    for (int i = 12; i > 0; --i) { // close together and weak, so that no step can be seen
        const float e = (float(i * i) * .16f + float(i) * .4f) * u * deep;
        under->AddRectFilled({a.x - e, a.y - e * .5f}, {b.x + e, b.y + e * 1.3f}, IM_COL32(1, 2, 4, 15), r + e);
    }
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(a, b, false);
    const float middle = a.x + (b.x - a.x) * .35f, h = std::max(1.f, std::round(1.3f * u));
    const ImU32 none = fade(amber, 0), full = fade(amberLight, 235);
    draw->AddRectFilledMultiColor({a.x + r * .6f, a.y}, {middle, a.y + h}, none, full, full, none);
    draw->AddRectFilledMultiColor({middle, a.y}, {b.x - r * .6f, a.y + h}, full, none, none, full);
    draw->PopClipRect();
}

constexpr ImGuiWindowFlags bare = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;

// The band at the top in place of ImGui's title bar: mark, name, and what closes the window.
// It never takes part in the walk with keys or controller; B and Esc close.
inline bool title_band(const char* word, bool closes = true) {
    auto* draw = ImGui::GetWindowDrawList();
    const float em = ImGui::GetFontSize(), u = unit(), big = em * 1.3f;
    const auto at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    emblem(draw, {at.x, at.y + 2 * u}, big);
    strong(draw, big, {at.x + big + 8 * u, at.y + 1 * u}, amber, word);
    bool closed = false;
    if (closes) {
        const float box = em * 1.5f;
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::SetCursorScreenPos({at.x + width - box, at.y + 2 * u - (box - big) / 2});
        closed = ImGui::InvisibleButton("##shut", {box, box});
        ImGui::PopItemFlag();
        const bool over = ImGui::IsItemHovered();
        const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 c{(a.x + b.x) / 2, (a.y + b.y) / 2};
        if (over) draw->AddRectFilled(a, b, badBed, 6 * u);
        const float s = em * .3f;
        const ImU32 ink = over ? bad : quiet;
        draw->AddLine({c.x - s, c.y - s}, {c.x + s, c.y + s}, ink, 1.6f * u);
        draw->AddLine({c.x - s, c.y + s}, {c.x + s, c.y - s}, ink, 1.6f * u);
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy({width, big + 5 * u});
    return closed;
}

// ---- the parts of a page

inline void heading(const char* title) {
    const float em = ImGui::GetFontSize(), u = unit(), size = em * 1.14f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = std::max(ImGui::GetFrameHeight(), size * 1.5f);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled({p.x, p.y + h * .2f}, {p.x + 3 * u, p.y + h * .8f}, amber, 1.5f * u);
    ImGui::PushClipRect(p, {p.x + w, p.y + h}, true);
    strong(draw, size, {p.x + 11 * u, p.y + (h - size) / 2}, text, title, title + std::strlen(title));
    ImGui::PopClipRect();
    draw->AddLine({p.x, p.y + h + 3 * u}, {p.x + w, p.y + h + 3 * u}, edge);
    ImGui::Dummy({w, h + 4 * u});
}

enum class Kind { normal, primary, danger, quiet };

inline bool button(const char* label, ImVec2 size = {0, 0}, Kind kind = Kind::normal, bool flat = false) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const auto& style = g.Style;
    const float u = unit();
    const ImGuiID id = window->GetID(label);
    const auto words = text_size(label);
    const ImVec2 pad{style.FramePadding.x, flat ? style.FramePadding.y * .45f : style.FramePadding.y};
    ImVec2 at = window->DC.CursorPos;
    if (flat && pad.y < window->DC.CurrLineTextBaseOffset) at.y += window->DC.CurrLineTextBaseOffset - pad.y;
    const auto whole = ImGui::CalcItemSize(size, words.x + pad.x * 2, words.y + pad.y * 2);
    const ImRect box(at, {at.x + whole.x, at.y + whole.y});
    ImGui::ItemSize(whole, pad.y);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    auto* draw = window->DrawList;
    const float r = style.FrameRounding;
    ImGui::RenderNavCursor(box, id);
    ImU32 ink = text;
    if (kind == Kind::primary) {
        glow(draw, box.Min, box.Max, amber, r, 6 * u, over ? 16 : 8);
        gradient(draw, box.Min, box.Max, held ? amberDeep : over ? IM_COL32(253, 211, 90, 255) : amberLight,
                 held ? amberDeep : over ? amberLight : amber, r);
        ink = amberInk;
    } else {
        constexpr ImU32 nothing = IM_COL32(0, 0, 0, 0);
        const ImU32 fill = kind == Kind::danger ? (over ? IM_COL32(64, 32, 40, 255) : badBed)
            : kind == Kind::quiet ? (over ? controlHover : nothing)
            : held ? controlActive : over ? controlHover : control;
        const ImU32 line = kind == Kind::danger ? badEdge : kind == Kind::quiet ? (over ? edgeStrong : nothing)
            : held ? amber : over ? edgeHover : edgeStrong;
        draw->AddRectFilled(box.Min, box.Max, tint(fill), r);
        draw->AddRect(box.Min, box.Max, tint(line), r);
        if (kind == Kind::danger) ink = bad;
        if (kind == Kind::quiet) ink = over ? amberLight : xh::quiet;
    }
    const float align = std::clamp(style.ButtonTextAlign.x, 0.f, 1.f);
    const ImVec2 word{box.Min.x + std::max(0.f, whole.x - words.x) * align, box.Min.y + (whole.y - words.y) / 2};
    draw->PushClipRect(box.Min, box.Max, true);
    if (kind == Kind::primary) strong(draw, ImGui::GetFontSize(), word, ink, label);
    else draw->AddText(word, tint(ink), label, ImGui::FindRenderedTextEnd(label));
    draw->PopClipRect();
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags);
    return pressed;
}
inline bool primary(const char* label, ImVec2 size = {0, 0}) { return button(label, size, Kind::primary); }
inline bool danger(const char* label, ImVec2 size = {0, 0}) { return button(label, size, Kind::danger); }
inline bool small_button(const char* label) { return button(label, {0, 0}, Kind::normal, true); }

// The round one: plays, pauses, records or stops. Only the page's main action glows in amber.
enum class Face { play, pause, record, stop };
inline bool round_button(const char* label, Face face, float size, bool calm = false) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const ImGuiID id = window->GetID(label);
    const ImVec2 at = window->DC.CursorPos;
    const ImRect box(at, {at.x + size, at.y + size});
    ImGui::ItemSize(ImVec2{size, size}, (size - ImGui::GetFontSize()) / 2);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    auto* draw = window->DrawList;
    const ImVec2 c{at.x + size / 2, at.y + size / 2};
    const float r = size / 2, u = unit();
    ImU32 ink = amberInk;
    if (calm) {
        const bool red = face == Face::stop;
        draw->AddRectFilled(box.Min, box.Max, tint(red ? over ? IM_COL32(64, 32, 40, 255) : badBed : over ? controlHover : control), r);
        draw->AddCircle(c, r - .5f, tint(red ? IM_COL32(190, 70, 78, 255) : over ? edgeHover : edgeStrong), 0, 1.6f * u);
        ink = red ? IM_COL32(255, 110, 110, 255) : live;
    } else {
        glow(draw, box.Min, box.Max, amber, r, 7 * u, over ? 16 : 8);
        gradient(draw, box.Min, box.Max, held ? amberDeep : over ? IM_COL32(253, 211, 90, 255) : amberLight, held ? amberDeep : amber, r);
    }
    if (g.NavId == id && g.NavCursorVisible) draw->AddCircle(c, r + 3 * u, tint(text), 0, 1.8f * u);
    if (face == Face::play) {
        const float w = size * .16f;
        draw->AddTriangleFilled({c.x - w * .75f, c.y - w * 1.15f}, {c.x + w * 1.25f, c.y}, {c.x - w * .75f, c.y + w * 1.15f}, tint(ink));
    } else if (face == Face::pause) {
        const float w = size * .1f, h = size * .17f;
        draw->AddRectFilled({c.x - w * 1.75f, c.y - h}, {c.x - w * .55f, c.y + h}, tint(ink), u);
        draw->AddRectFilled({c.x + w * .55f, c.y - h}, {c.x + w * 1.75f, c.y + h}, tint(ink), u);
    } else if (face == Face::record) draw->AddCircleFilled(c, size * .2f, tint(ink));
    else draw->AddRectFilled({c.x - size * .15f, c.y - size * .15f}, {c.x + size * .15f, c.y + size * .15f}, tint(ink), 2 * u);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags);
    return pressed;
}
inline bool play_button(const char* label, bool playing, float size) { return round_button(label, playing ? Face::pause : Face::play, size); }

// A line of a list: what it is, a chip, and something quiet at the right end.
inline bool row(const char* hidden, bool now, const char* words, const char* side = nullptr,
                const char* badge = nullptr, ImU32 badgeColour = amberLight, ImU32 colour = text, bool leads = false) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const auto& style = g.Style;
    const float u = unit(), em = ImGui::GetFontSize(), height = em * (leads ? 2.2f : 1.75f);
    const ImGuiID id = window->GetID(hidden);
    const ImVec2 at = window->DC.CursorPos;
    const ImVec2 size{ImGui::GetContentRegionAvail().x, height};
    const ImRect box(at, {at.x + size.x, at.y + size.y});
    ImGui::ItemSize(size, (height - em) / 2);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    auto* draw = window->DrawList;
    const float r = style.FrameRounding, y = at.y + (height - em) / 2;
    ImGui::RenderNavCursor(box, id);
    draw->AddRectFilled(box.Min, box.Max, tint(now ? chosen : over ? controlHover : card), r);
    draw->AddRect(box.Min, box.Max, tint(now ? fade(amber, 190) : over ? edgeHover : edge), r);
    float right = box.Max.x - 11 * u;
    if (leads) { // to a page of its own
        const float s = em * .22f, x = right - s, m = at.y + height / 2;
        const ImVec2 line[] = {{x - s * .5f, m - s}, {x + s * .5f, m}, {x - s * .5f, m + s}};
        draw->AddPolyline(line, 3, tint(over ? amberLight : quiet), 0, 1.7f * u);
        right -= em;
    }
    if (side && *side) {
        right -= figures(nullptr, em, {}, 0, side);
        figures(draw, em, {right, y}, quiet, side);
        right -= 10 * u;
    }
    if (badge && *badge) {
        right -= chip_width(badge);
        chip(draw, {right, at.y + (height - em * 1.2f) / 2}, badge, badgeColour);
        right -= 8 * u;
    }
    draw->PushClipRect(at, {right, box.Max.y}, true);
    draw->AddText({at.x + 11 * u, y}, tint(colour), words);
    draw->PopClipRect();
    IMGUI_TEST_ENGINE_ITEM_INFO(id, hidden, g.LastItemData.StatusFlags);
    return pressed;
}
// The bed of a larger entry, whose picture, words and small buttons are laid over it.
inline bool card_row(const char* hidden, bool now, float height) {
    ImGui::SetNextItemAllowOverlap();
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const ImGuiID id = window->GetID(hidden);
    const ImVec2 at = window->DC.CursorPos, size{ImGui::GetContentRegionAvail().x, height};
    const ImRect box(at, {at.x + size.x, at.y + size.y});
    ImGui::ItemSize(size, 0);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    const float r = ImGui::GetStyle().ChildRounding;
    ImGui::RenderNavCursor(box, id);
    window->DrawList->AddRectFilled(box.Min, box.Max, tint(now ? chosen : over ? controlHover : card), r);
    window->DrawList->AddRect(box.Min, box.Max, tint(now ? fade(amber, 190) : over ? edgeHover : edge), r);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, hidden, g.LastItemData.StatusFlags);
    return pressed;
}
enum class Sign { star, starFull, tray, bin, undo, redo, film, layers, camera, sliders, frame, people, leave, question, cross, pause };
inline void sign(ImDrawList* draw, Sign what, ImVec2 c, float s, ImU32 colour) {
    const ImU32 ink = tint(colour);
    const float w = std::max(1.2f, s * .19f);
    if (what == Sign::star || what == Sign::starFull) {
        ImVec2 p[10];
        for (int i = 0; i < 10; ++i) {
            const float a = -1.5707963f + float(i) * .62831853f, r = i % 2 ? s * .46f : s * 1.08f;
            p[i] = {c.x + r * std::cos(a), c.y + r * std::sin(a) + s * .06f};
        }
        if (what == Sign::starFull) draw->AddConcavePolyFilled(p, 10, ink);
        draw->AddPolyline(p, 10, ink, ImDrawFlags_Closed, w * .8f);
    } else if (what == Sign::tray) { // into the drawer
        const ImVec2 box[] = {{c.x - s, c.y + s * .1f}, {c.x - s, c.y + s * .85f}, {c.x + s, c.y + s * .85f}, {c.x + s, c.y + s * .1f}};
        draw->AddPolyline(box, 4, ink, 0, w);
        draw->AddLine({c.x, c.y - s * .95f}, {c.x, c.y + s * .3f}, ink, w);
        const ImVec2 tip[] = {{c.x - s * .42f, c.y - s * .1f}, {c.x, c.y + s * .34f}, {c.x + s * .42f, c.y - s * .1f}};
        draw->AddPolyline(tip, 3, ink, 0, w);
    } else if (what == Sign::bin) {
        draw->AddLine({c.x - s * .95f, c.y - s * .62f}, {c.x + s * .95f, c.y - s * .62f}, ink, w);
        draw->AddLine({c.x - s * .32f, c.y - s * .98f}, {c.x + s * .32f, c.y - s * .98f}, ink, w);
        const ImVec2 can[] = {{c.x - s * .7f, c.y - s * .55f}, {c.x - s * .56f, c.y + s}, {c.x + s * .56f, c.y + s}, {c.x + s * .7f, c.y - s * .55f}};
        draw->AddPolyline(can, 4, ink, 0, w);
        draw->AddLine({c.x, c.y - s * .25f}, {c.x, c.y + s * .6f}, ink, w);
    } else if (what == Sign::film) { // a strip with its holes
        draw->AddRect({c.x - s, c.y - s * .78f}, {c.x + s, c.y + s * .78f}, ink, s * .2f, 0, w);
        for (const float side : {-.62f, .62f}) {
            draw->AddLine({c.x + s * side, c.y - s * .7f}, {c.x + s * side, c.y + s * .7f}, ink, w * .8f);
            for (const float y : {-.3f, .3f}) draw->AddLine({c.x + s * side, c.y + s * y}, {c.x + s * (side < 0 ? -1.f : 1.f), c.y + s * y}, ink, w * .8f);
        }
    } else if (what == Sign::layers) { // clips over a song
        draw->AddRectFilled({c.x - s, c.y - s * .8f}, {c.x - s * .1f, c.y - s * .1f}, ink, s * .16f);
        draw->AddRect({c.x + s * .12f, c.y - s * .8f}, {c.x + s, c.y - s * .1f}, ink, s * .16f, 0, w);
        for (int i = 0; i < 5; ++i) {
            const float x = c.x + s * (-.85f + .425f * float(i)), h = s * (i % 2 ? .4f : .2f);
            draw->AddLine({x, c.y + s * .55f - h}, {x, c.y + s * .55f + h}, ink, w);
        }
    } else if (what == Sign::camera) {
        draw->AddRect({c.x - s, c.y - s * .62f}, {c.x + s * .38f, c.y + s * .62f}, ink, s * .22f, 0, w);
        const ImVec2 lens[] = {{c.x + s * .38f, c.y - s * .1f}, {c.x + s, c.y - s * .5f}, {c.x + s, c.y + s * .5f}, {c.x + s * .38f, c.y + s * .1f}};
        draw->AddPolyline(lens, 4, ink, 0, w);
    } else if (what == Sign::sliders) {
        const float knobs[] = {.4f, -.35f, .1f};
        for (int i = 0; i < 3; ++i) {
            const float y = c.y + s * .66f * float(i - 1);
            draw->AddLine({c.x - s, y}, {c.x + s, y}, ink, w);
            draw->AddCircleFilled({c.x + s * knobs[i], y}, s * .25f, ink);
        }
    } else if (what == Sign::frame) { // a film that can be looked at
        draw->AddRect({c.x - s, c.y - s * .75f}, {c.x + s, c.y + s * .75f}, ink, s * .22f, 0, w);
        draw->AddTriangleFilled({c.x - s * .25f, c.y - s * .38f}, {c.x + s * .42f, c.y}, {c.x - s * .25f, c.y + s * .38f}, ink);
    } else if (what == Sign::people) {
        draw->AddCircle({c.x, c.y - s * .45f}, s * .38f, ink, 0, w);
        draw->PathArcTo({c.x, c.y + s * .92f}, s * .78f, IM_PI * 1.04f, IM_PI * 1.96f, 18);
        draw->PathStroke(ink, 0, w);
    } else if (what == Sign::pause) { // the clock stands
        draw->AddCircle(c, s, ink, 0, w);
        for (const float side : {-.3f, .3f}) draw->AddLine({c.x + s * side, c.y - s * .42f}, {c.x + s * side, c.y + s * .42f}, ink, w * 1.3f);
    } else if (what == Sign::question) {
        const float size = s * 2.3f;
        const float wide = width_at(size, "?");
        strong(draw, size, {c.x - wide / 2, c.y - size / 2}, colour, "?");
    } else if (what == Sign::cross) {
        const float k = s * .72f;
        draw->AddLine({c.x - k, c.y - k}, {c.x + k, c.y + k}, ink, w);
        draw->AddLine({c.x - k, c.y + k}, {c.x + k, c.y - k}, ink, w);
    } else if (what == Sign::leave) {
        const ImVec2 door[] = {{c.x + s * .1f, c.y - s * .85f}, {c.x - s * .85f, c.y - s * .85f}, {c.x - s * .85f, c.y + s * .85f}, {c.x + s * .1f, c.y + s * .85f}};
        draw->AddPolyline(door, 4, ink, 0, w);
        draw->AddLine({c.x - s * .25f, c.y}, {c.x + s * .95f, c.y}, ink, w);
        const ImVec2 tip[] = {{c.x + s * .55f, c.y - s * .4f}, {c.x + s * .95f, c.y}, {c.x + s * .55f, c.y + s * .4f}};
        draw->AddPolyline(tip, 3, ink, 0, w);
    } else {
        const float k = what == Sign::undo ? 1.f : -1.f; // an arrow that turns back, or on again
        const ImVec2 bow[] = {{c.x - k * s * .85f, c.y - s * .25f}, {c.x + k * s * .3f, c.y - s * .25f}, {c.x + k * s * .85f, c.y + s * .02f},
                              {c.x + k * s * .85f, c.y + s * .5f}, {c.x + k * s * .3f, c.y + s * .78f}, {c.x - k * s * .3f, c.y + s * .78f}};
        draw->AddPolyline(bow, 6, ink, 0, w);
        const ImVec2 tip[] = {{c.x - k * s * .4f, c.y - s * .8f}, {c.x - k * s * .95f, c.y - s * .25f}, {c.x - k * s * .4f, c.y + s * .3f}};
        draw->AddPolyline(tip, 3, ink, 0, w);
    }
}
// The way to a page: its sign, its name and one quiet line of what can be done there.
inline bool page_row(const char* label, Sign what, const char* line) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const float u = unit(), em = ImGui::GetFontSize(), height = em * 3.05f;
    const ImGuiID id = window->GetID(label);
    const ImVec2 at = window->DC.CursorPos, size{ImGui::GetContentRegionAvail().x, height};
    const ImRect box(at, {at.x + size.x, at.y + size.y});
    ImGui::ItemSize(size, 0);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    auto* draw = window->DrawList;
    const float r = g.Style.ChildRounding;
    const bool lit = over || (g.NavId == id && g.NavCursorVisible);
    ImGui::RenderNavCursor(box, id);
    draw->AddRectFilled(box.Min, box.Max, tint(over ? controlHover : card), r);
    draw->AddRect(box.Min, box.Max, tint(over ? edgeHover : edge), r);
    const float tile = em * 2.05f, inset = (height - tile) / 2;
    const ImVec2 a{at.x + inset, at.y + inset};
    draw->AddRectFilled(a, {a.x + tile, a.y + tile}, tint(lit ? chosen : IM_COL32(26, 32, 46, 255)), 6 * u);
    draw->AddRect(a, {a.x + tile, a.y + tile}, tint(lit ? fade(amber, 150) : edgeStrong), 6 * u);
    sign(draw, what, {a.x + tile / 2, a.y + tile / 2}, em * .52f, lit ? amberLight : text);
    const float words = a.x + tile + em * .8f, right = box.Max.x - em * 1.4f;
    strong(draw, em * 1.05f, {words, at.y + height / 2 - em * 1.18f}, text, label);
    const auto shown = fitted(line, em * .92f, right - words);
    draw->AddText(nullptr, em * .92f, {words, at.y + height / 2 + em * .16f}, tint(quiet), shown.c_str());
    const float s = em * .22f, x = box.Max.x - em * .9f, m = at.y + height / 2;
    const ImVec2 on[] = {{x - s * .5f, m - s}, {x + s * .5f, m}, {x - s * .5f, m + s}};
    draw->AddPolyline(on, 3, tint(lit ? amberLight : quiet), 0, 1.7f * u);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags);
    return pressed;
}
// A small square button with a sign; its name is the tooltip.
inline bool sign_button(const char* label, Sign what, ImU32 colour = quiet, bool framed = false) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const float size = ImGui::GetFrameHeight();
    const ImGuiID id = window->GetID(label);
    const ImVec2 at = window->DC.CursorPos;
    const ImRect box(at, {at.x + size, at.y + size});
    ImGui::ItemSize(ImVec2{size, size}, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    const float r = ImGui::GetStyle().FrameRounding;
    ImGui::RenderNavCursor(box, id);
    if (framed || over) {
        window->DrawList->AddRectFilled(box.Min, box.Max, tint(held ? controlActive : over ? controlHover : control), r);
        window->DrawList->AddRect(box.Min, box.Max, tint(over ? edgeHover : edgeStrong), r);
    }
    sign(window->DrawList, what, {at.x + size / 2, at.y + size / 2}, ImGui::GetFontSize() * .4f, over ? amberLight : colour);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags);
    ImGui::SetItemTooltip("%s", label);
    return pressed;
}
// The next button stays in the row if it fits.
inline void beside(float width) {
    const float right = ImGui::GetCurrentWindow()->DC.CursorPosPrevLine.x + ImGui::GetStyle().ItemSpacing.x + width;
    if (right <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x + 1) ImGui::SameLine();
}
inline void beside(const char* next) { beside(text_size(next).x + ImGui::GetStyle().FramePadding.x * 2); }

// "F4 Record    Ctrl+F2 Camera" or "F4: Record | ...": the keys in amber, the words quiet, broken
// between them only.
inline void key_line(const char* words, float width) {
    const float gap = ImGui::GetFontSize() * 1.1f;
    float x = 0;
    bool first = true;
    for (const char* p = words; *p;) {
        while (*p == ' ' || *p == '|') ++p;
        const char* end = p;
        while (*end && *end != '|' && !(end[0] == ' ' && end[1] == ' ' && end[2] == ' ')) ++end;
        const char* next = end;
        while (end > p && end[-1] == ' ') --end;
        if (end == p) { p = next; if (!*p) break; continue; }
        const char* key = p;
        const char* after = nullptr; // where the words begin
        for (const char* q = p; q < end && !after; ++q) {
            if (*q == ':' && q > p) { key = q; after = q + 1; }
            else if (end - q >= 3 && !std::memcmp(q, "\xef\xbc\x9a", 3)) { key = q; after = q + 3; } // the wide colon
        }
        if (!after) {
            for (;;) { // "LT / RT", "Alt + wheel" and "<- ->" are one key
                while (key < end && *key != ' ') ++key;
                if (end - key > 3 && (key[1] == '/' || key[1] == '+') && key[2] == ' ') key += 3;
                else if (end - key > 3 && key[1] == '-' && key[2] == '>') key += 3;
                else break;
            }
            if (key == end) for (key = p; key < end && static_cast<unsigned char>(*key) < 0x80;) ++key; // no gaps in this script
            after = key;
        }
        while (after < end && *after == ' ') ++after;
        const float space = ImGui::GetFontSize() * .32f;
        const float wide = ImGui::CalcTextSize(p, key).x + (after < end ? space + ImGui::CalcTextSize(after, end).x : 0);
        if (!first && x + gap + wide <= width) { ImGui::SameLine(0, gap); x += gap + wide; }
        else x = wide;
        first = false;
        if (key > p) {
            ImGui::PushStyleColor(ImGuiCol_Text, amberLight);
            ImGui::TextUnformatted(p, key);
            ImGui::PopStyleColor();
            if (after < end) ImGui::SameLine(0, space);
        }
        if (after < end) {
            ImGui::PushStyleColor(ImGuiCol_Text, quiet);
            ImGui::TextUnformatted(after, end);
            ImGui::PopStyleColor();
        }
        p = next;
    }
}

// Text over ImGui::Selectable("##..."), whose rectangle reaches half a gap further than its line.
inline void over_selectable(const char* words, ImU32 colour = text) {
    const auto& gap = ImGui::GetStyle().ItemSpacing;
    const auto a = ImGui::GetItemRectMin();
    ImGui::GetWindowDrawList()->AddText({a.x + gap.x * .5f, a.y + gap.y * .5f}, tint(colour), words);
}
inline void say(ImU32 colour, const char* format, ...) IM_FMTARGS(2);
inline void say(ImU32 colour, const char* format, ...) {
    va_list values;
    va_start(values, format);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::TextWrappedV(format, values);
    ImGui::PopStyleColor();
    va_end(values);
}
inline void note(const char* words) { say(quiet, "%s", words); }
inline void separator_text(const char* words) {
    const float em = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x;
    const auto at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    strong(draw, em, {at.x, at.y + em * .3f}, amberLight, words);
    const float x = at.x + text_size(words).x + em * .7f;
    if (x < at.x + w) draw->AddLine({x, at.y + em * .95f}, {at.x + w, at.y + em * .95f}, edge);
    ImGui::Dummy({w, em * 1.6f});
}

// What folds: a chevron, the name, and a bed of its own unless it lies inside something.
inline bool fold(const char* label, ImGuiTreeNodeFlags flags, bool plain) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    const float u = unit(), em = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const ImGuiID id = window->GetID(label);
    const ImVec2 at = window->DC.CursorPos, size{ImGui::GetContentRegionAvail().x, h};
    const ImRect box(at, {at.x + size.x, at.y + size.y});
    bool open = ImGui::TreeNodeUpdateNextOpen(id, flags);
    ImGui::ItemSize(size, g.Style.FramePadding.y);
    if (!ImGui::ItemAdd(box, id)) return open;
    bool over, held;
    if (ImGui::ButtonBehavior(box, id, &over, &held)) {
        open = !open;
        window->DC.StateStorage->SetInt(id, open);
        g.LastItemData.StatusFlags |= ImGuiItemStatusFlags_ToggledOpen;
    }
    auto* draw = window->DrawList;
    ImGui::RenderNavCursor(box, id);
    if (!plain || over) {
        draw->AddRectFilled(box.Min, box.Max, tint(over ? controlHover : IM_COL32(22, 28, 41, 255)), g.Style.FrameRounding);
        draw->AddRect(box.Min, box.Max, tint(over ? edgeHover : edge), g.Style.FrameRounding);
    }
    const ImVec2 c{at.x + (plain ? 6 : 14) * u, at.y + h / 2};
    const float s = em * .22f;
    const ImVec2 right[] = {{c.x - s * .5f, c.y - s}, {c.x + s * .5f, c.y}, {c.x - s * .5f, c.y + s}};
    if (open) chevron(draw, c, s, amberLight);
    else draw->AddPolyline(right, 3, tint(over ? amberLight : quiet), 0, 1.7f * u);
    const ImVec2 words{c.x + 13 * u, at.y + (h - em) / 2};
    if (plain) draw->AddText(words, tint(over ? text : IM_COL32(204, 212, 226, 255)), label, ImGui::FindRenderedTextEnd(label));
    else strong(draw, em, words, text, label);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags | ImGuiItemStatusFlags_Openable | (open ? ImGuiItemStatusFlags_Opened : 0));
    return open;
}
inline bool CollapsingHeader(const char* label, ImGuiTreeNodeFlags flags = 0) { return fold(label, flags, false); }
inline bool TreeNode(const char* label) { // ends with ImGui::TreePop()
    const ImGuiID id = ImGui::GetID(label);
    const bool open = fold(label, 0, true);
    if (open && !ImGui::GetCurrentWindow()->SkipItems) ImGui::TreePushOverrideID(id);
    return open && !ImGui::GetCurrentWindow()->SkipItems;
}

// ---- name and control in one row

// Side by side while the panel is wide enough and the name fits into its column.
inline bool beside_name(const char* label, float whole) {
    return whole >= ImGui::GetFontSize() * 23 && text_size(label).x <= whole * .4f - ImGui::GetFontSize() * .6f;
}
struct Slot { bool stacked; float width; };
// Writes the name and leaves the cursor where the control goes.
inline Slot slot(const char* label, const char* value = nullptr) {
    const float em = ImGui::GetFontSize(), whole = ImGui::GetContentRegionAvail().x;
    if (text_size(label).x <= 0) return {false, whole};
    ImGui::PushStyleColor(ImGuiCol_Text, quiet);
    const bool stacked = !beside_name(label, whole);
    if (!stacked) {
        const float start = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label, ImGui::FindRenderedTextEnd(label));
        ImGui::SameLine();
        ImGui::SetCursorPosX(start + whole * .4f);
    } else {
        const auto at = ImGui::GetCursorScreenPos();
        const float w = value && *value ? figures(nullptr, em, at, 0, value) : 0;
        ImGui::PushClipRect(at, {at.x + whole - (w > 0 ? w + em * .5f : 0), at.y + em * 1.5f}, true);
        ImGui::TextUnformatted(label, ImGui::FindRenderedTextEnd(label));
        ImGui::PopClipRect();
        if (w > 0) figures(ImGui::GetWindowDrawList(), em, {at.x + whole - w, at.y}, amberLight, value);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y * .6f);
    }
    ImGui::PopStyleColor();
    return {stacked, stacked ? whole : whole * .6f};
}
// Any ImGui control that writes its name to its right: the name goes to the left instead.
template<typename F> bool labelled(const char* label, F control) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return control();
    const auto place = slot(label);
    const auto at = window->DC.CursorPos;
    const float right = at.x + place.width, most = std::max(window->DC.CursorMaxPos.x, right);
    ImGui::SetNextItemWidth(place.width);
    ImGui::PushClipRect({at.x - 4 * unit(), window->ClipRect.Min.y}, {right + 1, window->ClipRect.Max.y}, true);
    const bool changed = control();
    ImGui::PopClipRect();
    window->DC.CursorMaxPos.x = most;
    window->DC.CursorPosPrevLine.x = right;
    return changed;
}

// The way with its knob. `value` is written with its right end at valueRight, or not at all.
inline bool slider_in(const char* label, const ImRect& all, const ImRect& track, ImGuiDataType type, void* value,
                      const void* low, const void* high, const char* format, ImGuiSliderFlags flags, float valueRight) {
    auto* window = ImGui::GetCurrentWindow();
    auto& g = *GImGui;
    const ImGuiID id = window->GetID(label);
    const float u = unit(), em = ImGui::GetFontSize();
    const bool types = !(flags & ImGuiSliderFlags_NoInput);
    if (!ImGui::ItemAdd(all, id, &track, types ? ImGuiItemFlags_Inputable : 0)) return false;
    const bool over = ImGui::ItemHoverable(track, id, g.LastItemData.ItemFlags);
    bool typing = types && ImGui::TempInputIsActive(id);
    if (!typing) {
        const bool clicked = over && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, id);
        const bool begins = clicked || g.NavActivateId == id;
        if (clicked) ImGui::SetKeyOwner(ImGuiKey_MouseLeft, id);
        if (begins && types && ((clicked && g.IO.KeyCtrl) || (g.NavActivateId == id && (g.NavActivateFlags & ImGuiActivateFlags_PreferInput)))) typing = true;
        if (begins) std::memcpy(&g.ActiveIdValueOnActivation, value, ImGui::DataTypeGetInfo(type)->Size);
        if (begins && !typing) {
            ImGui::SetActiveID(id, window);
            ImGui::SetFocusID(id, window);
            ImGui::FocusWindow(window);
            g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
        }
    }
    if (typing) {
        const bool clamp = (flags & ImGuiSliderFlags_ClampOnInput) != 0;
        // The way of a slider under its name is lower than a field to write in.
        const ImRect field(track.Min, {track.Max.x, std::max(track.Max.y, track.Min.y + ImGui::GetFrameHeight())});
        ImGui::PushClipRect(field.Min, field.Max, true);
        const bool changed = ImGui::TempInputScalar(field, id, label, type, value, format, clamp ? low : nullptr, clamp ? high : nullptr);
        ImGui::PopClipRect();
        return changed;
    }
    ImRect grab;
    const bool changed = ImGui::SliderBehavior(track, id, type, value, low, high, format, flags, &grab);
    if (changed) ImGui::MarkItemEdited(id);
    auto* draw = window->DrawList;
    const bool busy = g.ActiveId == id, awake = over || busy;
    const float y = (track.Min.y + track.Max.y) / 2, h = 1.9f * u, knob = 6 * u;
    // The knob goes all the way; ImGui's grab stops half its own width before the ends.
    float part = 0;
    if (grab.Max.x > grab.Min.x) {
        const float half = (grab.Max.x - grab.Min.x) / 2, from = track.Min.x + 2 + half, to = track.Max.x - 2 - half;
        part = to > from ? std::clamp(((grab.Min.x + grab.Max.x) / 2 - from) / (to - from), 0.f, 1.f) : 0;
    }
    const float left = track.Min.x + knob, x = left + part * (track.Max.x - knob - left);
    ImGui::RenderNavCursor(track, id);
    draw->AddRectFilled({track.Min.x, y - h}, {track.Max.x, y + h}, tint(edgeStrong), h);
    draw->AddRectFilled({track.Min.x, y - h}, {x, y + h}, tint(amber), h);
    if (awake) draw->AddCircleFilled({x, y}, knob + 4 * u, tint(fade(amber, busy ? 80 : 46)));
    draw->AddCircleFilled({x, y}, knob, tint(awake ? amberLight : amber));
    draw->AddCircleFilled({x, y}, knob - 2.3f * u, tint(IM_COL32_WHITE));
    if (valueRight > 0) {
        char words[64];
        ImGui::DataTypeFormatString(words, IM_ARRAYSIZE(words), type, value, format);
        figures(draw, em, {valueRight - figures(nullptr, em, {}, 0, words), y - em / 2}, amberLight, words);
    }
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags | (types ? ImGuiItemStatusFlags_Inputable : 0));
    return changed;
}
inline bool SliderScalar(const char* label, ImGuiDataType type, void* value, const void* low, const void* high,
                         const char* format = nullptr, ImGuiSliderFlags flags = 0) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    if (!format) format = ImGui::DataTypeGetInfo(type)->PrintFmt;
    const float em = ImGui::GetFontSize();
    char words[64];
    ImGui::DataTypeFormatString(words, IM_ARRAYSIZE(words), type, value, format);
    const auto place = slot(label, words);
    const ImVec2 at = window->DC.CursorPos;
    const float height = place.stacked ? em * 1.2f : ImGui::GetFrameHeight();
    const float room = place.stacked ? 0 : std::max(em * 4.6f, figures(nullptr, em, {}, 0, words) + em * .8f);
    const ImRect all(at, {at.x + place.width, at.y + height});
    const ImRect track(at, {at.x + place.width - room, at.y + height});
    ImGui::ItemSize(ImVec2{place.width, height}, ImGui::GetStyle().FramePadding.y);
    return slider_in(label, all, track, type, value, low, high, format, flags, place.stacked ? 0 : all.Max.x);
}
inline bool SliderFloat(const char* label, float* v, float low, float high, const char* format = "%.3f", ImGuiSliderFlags flags = 0) {
    return SliderScalar(label, ImGuiDataType_Float, v, &low, &high, format, flags);
}
inline bool SliderInt(const char* label, int* v, int low, int high, const char* format = "%d", ImGuiSliderFlags flags = 0) {
    return SliderScalar(label, ImGuiDataType_S32, v, &low, &high, format, flags);
}
// The one that lies under a time line: all its width, so that knob and play head stand over each other.
inline bool line_slider(const char* label, ImGuiDataType type, void* value, const void* low, const void* high,
                        const char* format, ImGuiSliderFlags flags = 0) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const ImVec2 at = window->DC.CursorPos, size{ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 1.3f};
    const ImRect track(at, {at.x + size.x, at.y + size.y});
    ImGui::ItemSize(size, 0);
    const bool changed = slider_in(label, track, track, type, value, low, high, format, flags, 0);
    ImGui::SetItemTooltip("%s", label);
    return changed;
}
// The short one for a tool row: name, way, value.
inline float short_slider_width(const char* label) { return text_size(label).x + ImGui::GetFontSize() * 11; }
inline bool short_slider(const char* label, float* v, float low, float high, const char* format, ImGuiSliderFlags flags = 0) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const float em = ImGui::GetFontSize(), height = ImGui::GetFrameHeight(), width = short_slider_width(label);
    const ImVec2 at = window->DC.CursorPos;
    window->DrawList->AddText({at.x, at.y + (height - em) / 2}, tint(quiet), label, ImGui::FindRenderedTextEnd(label));
    const ImRect all(at, {at.x + width, at.y + height});
    const ImRect track({at.x + text_size(label).x + em * .6f, at.y}, {all.Max.x - em * 3.4f, all.Max.y});
    ImGui::ItemSize(ImVec2{width, height}, ImGui::GetStyle().FramePadding.y);
    return slider_in(label, all, track, ImGuiDataType_Float, v, &low, &high, format, flags, all.Max.x);
}

inline bool toggle_box(const char* label, bool* on, const ImRect& box, ImVec2 at, ImVec2 words, ImU32 ink, float wrap = 0) {
    auto* window = ImGui::GetCurrentWindow();
    auto& g = *GImGui;
    const ImGuiID id = window->GetID(label);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    if (pressed) { *on = !*on; ImGui::MarkItemEdited(id); }
    const float u = unit(), w = ImGui::GetFontSize() * 2.05f, h = ImGui::GetFontSize() * 1.14f;
    auto* draw = window->DrawList;
    ImGui::RenderNavCursor(box, id);
    draw->AddRectFilled(at, {at.x + w, at.y + h}, tint(*on ? over ? amberLight : amber : over ? controlHover : control), h / 2);
    draw->AddRect(at, {at.x + w, at.y + h}, tint(*on ? amberLight : edgeHover), h / 2);
    draw->AddCircleFilled({*on ? at.x + w - h / 2 : at.x + h / 2, at.y + h / 2}, h / 2 - 2.6f * u, tint(*on ? IM_COL32_WHITE : quiet));
    draw->AddText(nullptr, 0, words, tint(ink), label, ImGui::FindRenderedTextEnd(label), wrap);
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags | ImGuiItemStatusFlags_Checkable | (*on ? ImGuiItemStatusFlags_Checked : 0));
    return pressed;
}
// Switch first, name behind it: for tool rows.
inline bool Toggle(const char* label, bool* on) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const float em = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const ImVec2 at = window->DC.CursorPos;
    const float width = em * 2.6f + text_size(label).x;
    ImGui::ItemSize(ImVec2{width, h}, ImGui::GetStyle().FramePadding.y);
    return toggle_box(label, on, {at, {at.x + width, at.y + h}}, {at.x, at.y + (h - em * 1.14f) / 2},
                      {at.x + em * 2.6f, at.y + (h - em) / 2}, text);
}
// Name at the left, switch in the column of the controls, or at the right end of a narrow panel.
inline bool Checkbox(const char* label, bool* on) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const float em = ImGui::GetFontSize(), whole = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = window->DC.CursorPos;
    const bool wide = beside_name(label, whole);
    const float room = std::max(em * 4, whole - em * 2.6f); // for the name, where the switch is at the right end
    const float tall = wide ? em : ImGui::CalcTextSize(label, ImGui::FindRenderedTextEnd(label), false, room).y;
    const float h = std::max(ImGui::GetFrameHeight(), tall + ImGui::GetStyle().FramePadding.y);
    ImGui::ItemSize(ImVec2{whole, h}, ImGui::GetStyle().FramePadding.y);
    return toggle_box(label, on, {at, {at.x + whole, at.y + h}},
                      {wide ? at.x + whole * .4f : at.x + whole - em * 2.05f, at.y + (h - em * 1.14f) / 2},
                      {at.x, at.y + (h - tall) / 2}, quiet, wide ? 0 : room);
}

// `fixed`: this wide and without a name in front, for a tool row.
inline bool BeginCombo(const char* label, const char* preview, float fixed = 0) {
    auto& g = *GImGui;
    auto* window = ImGui::GetCurrentWindow();
    const auto asked = g.NextWindowData.HasFlags;
    g.NextWindowData.ClearFlags();
    if (window->SkipItems) return false;
    const auto& style = g.Style;
    const float width = fixed > 0 ? fixed : slot(label).width;
    const ImGuiID id = window->GetID(label);
    const ImVec2 at = window->DC.CursorPos;
    const float h = ImGui::GetFrameHeight(), em = ImGui::GetFontSize();
    const ImRect box(at, {at.x + width, at.y + h});
    ImGui::ItemSize(ImVec2{width, h}, style.FramePadding.y);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool over, held;
    const bool pressed = ImGui::ButtonBehavior(box, id, &over, &held);
    const ImGuiID popupId = ImHashStr("##ComboPopup", 0, id);
    bool open = ImGui::IsPopupOpen(popupId, ImGuiPopupFlags_None);
    if (pressed && !open) { ImGui::OpenPopupEx(popupId, ImGuiPopupFlags_None); open = true; }
    auto* draw = window->DrawList;
    ImGui::RenderNavCursor(box, id);
    draw->AddRectFilled(box.Min, box.Max, tint(over || open ? IM_COL32(22, 28, 41, 255) : bed), style.FrameRounding);
    draw->AddRect(box.Min, box.Max, tint(open ? amber : over ? edgeHover : edgeStrong), style.FrameRounding);
    chevron(draw, {box.Max.x - h * .5f, at.y + h * .5f}, em * .24f, open || over ? amberLight : quiet, open);
    if (preview) {
        draw->PushClipRect(box.Min, {box.Max.x - h, box.Max.y}, true);
        draw->AddText({at.x + style.FramePadding.x, at.y + (h - em) / 2}, tint(text), preview, ImGui::FindRenderedTextEnd(preview));
        draw->PopClipRect();
    }
    IMGUI_TEST_ENGINE_ITEM_INFO(id, label, g.LastItemData.StatusFlags);
    if (!open) return false;
    g.NextWindowData.HasFlags = asked;
    return ImGui::BeginComboPopup(popupId, box, ImGuiComboFlags_None);
}
inline bool Combo(const char* label, int* now, const char* const items[], int count, float fixed = 0) {
    if (!BeginCombo(label, *now >= 0 && *now < count ? items[*now] : "", fixed)) return false;
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        ImGui::PushID(i);
        if (ImGui::Selectable(items[i], i == *now) && i != *now) { *now = i; changed = true; }
        if (i == *now) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return changed;
}
// Few and short choices stand side by side. Where the words do not fit, it is a list.
inline bool Segmented(const char* label, int* now, const char* const items[], int count) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const float em = ImGui::GetFontSize(), whole = ImGui::GetContentRegionAvail().x, u = unit();
    float widest = 0;
    for (int i = 0; i < count; ++i) widest = std::max(widest, text_size(items[i]).x);
    const float room = text_size(label).x > 0 && beside_name(label, whole) ? whole * .6f : whole;
    if (count > 5 || (widest + em) * float(count) > room) return Combo(label, now, items, count);
    const auto place = slot(label);
    const ImVec2 at = window->DC.CursorPos;
    const float h = ImGui::GetFrameHeight(), each = (place.width - 4 * u) / float(count);
    auto* draw = window->DrawList;
    auto& g = *GImGui;
    const float r = g.Style.FrameRounding;
    draw->AddRectFilled(at, {at.x + place.width, at.y + h}, tint(bed), r);
    draw->AddRect(at, {at.x + place.width, at.y + h}, tint(edgeStrong), r);
    bool changed = false;
    ImGui::PushID(label);
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine(0, 0);
        const ImVec2 p{at.x + 2 * u + each * float(i), at.y};
        window->DC.CursorPos = p;
        const ImGuiID id = window->GetID(items[i]);
        const ImRect box(p, {p.x + each, p.y + h});
        ImGui::ItemSize(ImVec2{each, h}, g.Style.FramePadding.y);
        if (!ImGui::ItemAdd(box, id)) continue;
        bool over, held;
        if (ImGui::ButtonBehavior(box, id, &over, &held) && *now != i) { *now = i; changed = true; ImGui::MarkItemEdited(id); }
        const bool on = *now == i;
        const ImVec2 a{box.Min.x + u, box.Min.y + 3 * u}, b{box.Max.x - u, box.Max.y - 3 * u};
        if (on) gradient(draw, a, b, amberLight, amber, r - 2 * u);
        else if (over) draw->AddRectFilled(a, b, tint(controlHover), r - 2 * u);
        ImGui::RenderNavCursor(box, id);
        const auto size = text_size(items[i]);
        const ImVec2 w{p.x + (each - size.x) / 2, p.y + (h - size.y) / 2};
        if (on) strong(draw, em, w, amberInk, items[i]);
        else draw->AddText(w, tint(over ? text : quiet), items[i]);
        IMGUI_TEST_ENGINE_ITEM_INFO(id, items[i], g.LastItemData.StatusFlags);
    }
    ImGui::PopID();
    return changed;
}

inline bool InputText(const char* label, char* into, std::size_t size, ImGuiInputTextFlags flags = 0) {
    return labelled(label, [&] { return ImGui::InputText(label, into, size, flags); });
}
inline bool InputScalar(const char* label, ImGuiDataType type, void* v, const void* step = nullptr, const void* fast = nullptr) {
    return labelled(label, [&] { return ImGui::InputScalar(label, type, v, step, fast); });
}
inline bool InputInt(const char* label, int* v) { return labelled(label, [&] { return ImGui::InputInt(label, v); }); }
inline bool DragFloat3(const char* label, float v[3], float speed = 1, float low = 0, float high = 0, const char* format = "%.3f") {
    return labelled(label, [&] { return ImGui::DragFloat3(label, v, speed, low, high, format); });
}
inline bool DragFloatRange2(const char* label, float* a, float* b, float speed, float low, float high, const char* format,
                            const char* formatHigh, ImGuiSliderFlags flags = 0) {
    return labelled(label, [&] { return ImGui::DragFloatRange2(label, a, b, speed, low, high, format, formatHigh, flags); });
}
inline bool ColorEdit4(const char* label, float v[4]) { return labelled(label, [&] { return ImGui::ColorEdit4(label, v); }); }
}
