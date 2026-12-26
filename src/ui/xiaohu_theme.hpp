// SPDX-License-Identifier: GPL-3.0-only
// One look for every window of the editor: dark obsidian glass, thin edges, amber for what counts.
// Sizes are those of a 15 pixel text; the overlay scales them with the letters.
#pragma once
#include <imgui.h>

namespace replay_editor::ui::xh {
// The interface is laid over the picture in linear light, where a little of a bright sky shows
// through a lot. These opacities keep the small grey text above 4.5 : 1 over a white picture.
constexpr ImU32 glass = IM_COL32(14, 18, 26, 247);
constexpr ImU32 popup = IM_COL32(18, 23, 34, 252);
constexpr ImU32 card = IM_COL32(18, 23, 34, 250);
constexpr ImU32 bed = IM_COL32(9, 12, 18, 250);      // what lies lowest: tracks, inputs, the time line
constexpr ImU32 edge = IM_COL32(31, 39, 56, 255);
constexpr ImU32 edgeStrong = IM_COL32(46, 54, 72, 255);
constexpr ImU32 edgeHover = IM_COL32(70, 81, 107, 255);
constexpr ImU32 control = IM_COL32(30, 36, 50, 255);
constexpr ImU32 controlHover = IM_COL32(39, 47, 66, 255);
constexpr ImU32 controlActive = IM_COL32(24, 29, 41, 255);
constexpr ImU32 amber = IM_COL32(245, 158, 11, 255);
constexpr ImU32 amberLight = IM_COL32(251, 191, 36, 255);
constexpr ImU32 amberDeep = IM_COL32(217, 119, 6, 255);
constexpr ImU32 amberInk = IM_COL32(26, 18, 4, 255);  // text on amber
constexpr ImU32 chosen = IM_COL32(43, 33, 17, 255);   // the bed of a selected row
constexpr ImU32 text = IM_COL32(238, 242, 248, 255);
constexpr ImU32 quiet = IM_COL32(158, 170, 192, 255);
constexpr ImU32 faint = IM_COL32(128, 140, 164, 255);
constexpr ImU32 warn = IM_COL32(252, 211, 77, 255);
constexpr ImU32 bad = IM_COL32(255, 154, 154, 255);
constexpr ImU32 badBed = IM_COL32(44, 26, 32, 255);
constexpr ImU32 badEdge = IM_COL32(122, 58, 68, 255);
constexpr ImU32 live = IM_COL32(239, 68, 68, 255);
constexpr ImU32 good = IM_COL32(110, 231, 183, 255);
constexpr ImU32 wave = IM_COL32(63, 207, 142, 255);
constexpr ImU32 mark = IM_COL32(125, 211, 252, 255);

constexpr ImU32 fade(ImU32 colour, int alpha) {
    return (colour & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
}

inline void apply(ImGuiStyle& style) {
    style.WindowPadding = {13, 11};
    style.WindowRounding = 11;
    style.WindowBorderSize = 1;
    style.WindowTitleAlign = {0, .5f};
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.ChildRounding = 8;
    style.PopupRounding = 8;
    style.FramePadding = {10, 5};
    style.FrameRounding = 6;
    style.FrameBorderSize = 1;
    style.ItemSpacing = {7, 6};
    style.ItemInnerSpacing = {7, 5};
    style.CellPadding = {4, 3};
    style.IndentSpacing = 14;
    style.ScrollbarSize = 9;
    style.ScrollbarRounding = 5;
    style.ScrollbarPadding = 2;
    style.GrabMinSize = 12;
    style.GrabRounding = 6;
    style.TabRounding = 6;
    style.DisabledAlpha = .45f;
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = {12, 4};

    const auto set = [&](ImGuiCol which, ImU32 colour) { style.Colors[which] = ImGui::ColorConvertU32ToFloat4(colour); };
    set(ImGuiCol_Text, text);
    set(ImGuiCol_TextDisabled, quiet);
    set(ImGuiCol_WindowBg, glass);
    set(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    set(ImGuiCol_PopupBg, popup);
    set(ImGuiCol_Border, edge);
    set(ImGuiCol_BorderShadow, IM_COL32(0, 0, 0, 0));
    set(ImGuiCol_FrameBg, bed);
    set(ImGuiCol_FrameBgHovered, IM_COL32(22, 28, 41, 255));
    set(ImGuiCol_FrameBgActive, IM_COL32(26, 33, 48, 255));
    set(ImGuiCol_TitleBg, glass);
    set(ImGuiCol_TitleBgActive, IM_COL32(18, 23, 34, 252));
    set(ImGuiCol_TitleBgCollapsed, glass);
    set(ImGuiCol_MenuBarBg, card);
    set(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    set(ImGuiCol_ScrollbarGrab, IM_COL32(46, 54, 72, 255));
    set(ImGuiCol_ScrollbarGrabHovered, IM_COL32(70, 81, 107, 255));
    set(ImGuiCol_ScrollbarGrabActive, amber);
    set(ImGuiCol_CheckMark, amber);
    set(ImGuiCol_SliderGrab, amber);
    set(ImGuiCol_SliderGrabActive, amberLight);
    set(ImGuiCol_Button, control);
    set(ImGuiCol_ButtonHovered, controlHover);
    set(ImGuiCol_ButtonActive, controlActive);
    set(ImGuiCol_Header, IM_COL32(24, 30, 43, 255));
    set(ImGuiCol_HeaderHovered, IM_COL32(33, 41, 58, 255));
    set(ImGuiCol_HeaderActive, IM_COL32(43, 33, 17, 255));
    set(ImGuiCol_Separator, edge);
    set(ImGuiCol_SeparatorHovered, amber);
    set(ImGuiCol_SeparatorActive, amberLight);
    set(ImGuiCol_ResizeGrip, IM_COL32(0, 0, 0, 0));
    set(ImGuiCol_ResizeGripHovered, fade(amber, 150));
    set(ImGuiCol_ResizeGripActive, amber);
    set(ImGuiCol_InputTextCursor, amberLight);
    set(ImGuiCol_Tab, control);
    set(ImGuiCol_TabHovered, controlHover);
    set(ImGuiCol_TabSelected, chosen);
    set(ImGuiCol_TabSelectedOverline, amber);
    set(ImGuiCol_PlotLines, wave);
    set(ImGuiCol_PlotHistogram, amber);
    set(ImGuiCol_PlotHistogramHovered, amberLight);
    set(ImGuiCol_TableHeaderBg, card);
    set(ImGuiCol_TableBorderStrong, edge);
    set(ImGuiCol_TableBorderLight, edge);
    set(ImGuiCol_TextLink, amberLight);
    set(ImGuiCol_TextSelectedBg, fade(amber, 90));
    set(ImGuiCol_TreeLines, edge);
    set(ImGuiCol_DragDropTarget, amber);
    set(ImGuiCol_NavCursor, amberLight);
    set(ImGuiCol_ModalWindowDimBg, IM_COL32(4, 6, 10, 150));
}
}
