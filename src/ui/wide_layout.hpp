// SPDX-License-Identifier: GPL-3.0-only
// The editor on a wide picture: tabs along the top, the time line along the lower edge, the
// settings of what is chosen at the right, the game free in the middle. One window without a face
// holds the panels, so that keys and controller walk from one to the next.
// Included by editor_ui.cpp only (it uses that file's small helpers).
#pragma once
#include <cstring>
#include <utility>

namespace replay_editor::ui {
namespace {
constexpr float barPad = 8; // round what stands in the bar

float tab_width(const char* words) { return xh::text_size(words).x + ImGui::GetFontSize() * 1.7f; }
bool tab(const char* words, bool now, bool on = true) {
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    auto& g = *GImGui;
    ImGui::BeginDisabled(!on);
    const ImGuiID id = window->GetID(words);
    const ImVec2 at = window->DC.CursorPos, size{tab_width(words), ImGui::GetFrameHeight()};
    const ImRect box(at, {at.x + size.x, at.y + size.y});
    ImGui::ItemSize(size, ImGui::GetStyle().FramePadding.y);
    bool pressed = false;
    if (ImGui::ItemAdd(box, id)) {
        bool over, held;
        pressed = ImGui::ButtonBehavior(box, id, &over, &held);
        const float r = ImGui::GetStyle().FrameRounding;
        ImGui::RenderNavCursor(box, id);
        if (now) {
            window->DrawList->AddRectFilled(box.Min, box.Max, xh::chosen, r);
            window->DrawList->AddRect(box.Min, box.Max, xh::fade(xh::amber, 130), r);
        } else if (over) window->DrawList->AddRectFilled(box.Min, box.Max, xh::controlHover, r);
        const ImVec2 w{at.x + (size.x - xh::text_size(words).x) / 2, at.y + (size.y - ImGui::GetFontSize()) / 2};
        if (now) xh::strong(window->DrawList, ImGui::GetFontSize(), w, xh::amberLight, words);
        else window->DrawList->AddText(w, xh::tint(over ? xh::text : xh::quiet), words);
        IMGUI_TEST_ENGINE_ITEM_INFO(id, words, g.LastItemData.StatusFlags);
    }
    ImGui::EndDisabled();
    return pressed;
}
// A panel of glass in the window without a face. Always ends with ImGui::EndChild().
bool panel(const char* name, ImVec2 at, ImVec2 size, ImGuiWindowFlags flags = 0) {
    ImGui::SetCursorScreenPos(at);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, xh::glass);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 11 * xh::unit());
    const bool open = ImGui::BeginChild(name, size, ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding |
                                                        ImGuiChildFlags_Borders, flags);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (open) xh::shell();
    return open;
}
struct Tabs { const char *clips, *film, *camera, *director, *films, *settings, *exportFilm, *exportClip; };
Tabs tabs_of(Services& api) {
    return {api.label("tab.clips", "Clips"), api.label("tab.film", "Film"), api.label("tab.camera", "Camera"),
            api.label("tab.director", "Director"), api.label("tab.films", "Films"), api.label("tab.settings", "Settings"),
            api.label("tab.export_film", "Export film"), api.label("tab.export_clip", "Export clip")};
}
} // namespace

// Below this, and in a language whose tabs need more, the page stays in one column.
bool EditorUi::wideFits(Services& api) {
    const auto* view = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    if (view->WorkSize.x < 1280 || view->WorkSize.x < em * 66 || view->WorkSize.y < em * 40) return false;
    const auto w = tabs_of(api);
    float bar = em * 28; // mark and name, gaps, the recording, help and close
    for (const char* words : {w.clips, w.film, w.camera, w.director, w.films, w.settings}) bar += tab_width(words);
    bar += std::max(xh::text_size(w.exportFilm).x, xh::text_size(w.exportClip).x) + em * 2;
    return bar < view->WorkSize.x;
}

void EditorUi::drawWide(const Snapshot& s, Services& api, const Clip* clip) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto* view = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize(), u = xh::unit(), margin = em * .75f, gap = em * .6f;
    const ImVec2 from = view->WorkPos, size = view->WorkSize;
    // The message stands at the end of a panel that scrolls. A new one is also said over the picture.
    if (!wasWide_) { lineHeight_ = wantedHeight_ = 0; wasWide_ = true; statusSeen_ = s.status; statusAt_ = -10; }
    else if (statusSeen_ != s.status) { statusSeen_ = s.status; statusAt_ = ImGui::GetTime(); }
    ImGui::SetNextWindowPos(from, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    const bool begun = ImGui::Begin("Replay Editor###victory_replay_editor", nullptr,
        xh::bare | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    bool open = true;
    if (begun) {
        const auto w = tabs_of(api);
        const auto go = [&](Page to) {
            if (to == page_) return;
            page_ = to;
            if (to == Page::movies) api.submit({Action::refreshMovies});
            if (to == Page::director) api.submit({Action::directorRefreshScenes});
        };
        // L1 and R1 go from tab to tab, past what cannot be opened now.
        const bool free = !widgetOwnedCancel_ && !ImGui::IsKeyDown(ImGuiKey_GamepadFaceLeft) &&
            ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
        const int step = !free ? 0 : ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) ? 1 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) ? -1 : 0;
        if (step) {
            constexpr Page order[] = {Page::home, Page::gallery, Page::projects, Page::edit, Page::director, Page::movies, Page::settings};
            constexpr int count = int(std::size(order));
            int at = 0;
            while (at + 1 < count && order[at] != page_) ++at;
            do at = (at + step + count) % count; while ((order[at] == Page::edit && !clip) || (order[at] == Page::settings && !api.settingsDraft()));
            go(order[at]);
        }
        const Page previous = turnPage(s, api, open);
        const bool focusPage = ImGui::GetIO().NavVisible && previous != page_;
        const Page now = page_;

        // ---- the bar
        const float frame = ImGui::GetFrameHeight(), barHeight = frame + 2 * barPad * u;
        const float left = from.x + margin, right = from.x + size.x - margin, barTop = from.y + margin;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{12 * u, barPad * u});
        const bool bar = panel("##bar", {left, barTop}, {right - left, barHeight}, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        if (bar) {
            auto* draw = ImGui::GetWindowDrawList();
            const auto at = ImGui::GetCursorScreenPos();
            const float end = at.x + ImGui::GetContentRegionAvail().x, big = em * 1.3f;
            const float name = big + 8 * u + xh::width_at(big, "Replay");
            // The mark leads home.
            if (ImGui::InvisibleButton(t("ui.home", "Home"), {name + 4 * u, frame}, ImGuiButtonFlags_EnableNav)) go(Page::home);
            if (now == Page::home && focusPage) ImGui::SetKeyboardFocusHere(-1);
            const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            xh::emblem(draw, {at.x, at.y + (frame - big) / 2}, big);
            xh::strong(draw, big, {at.x + big + 8 * u, at.y + (frame - big) / 2 - u}, lit ? xh::amberLight : xh::amber, "Replay");
            ImGui::SetItemTooltip("%s", t("ui.home", "Home"));
            ImGui::SameLine(0, em * 1.4f);
            const auto one = [&](const char* words, Page page, bool on = true) {
                if (focusPage && page == now) ImGui::SetKeyboardFocusHere();
                if (tab(words, page == now, on)) go(page);
                ImGui::SameLine(0, 5 * u);
            };
            one(w.clips, Page::gallery);
            one(w.film, Page::projects);
            one(w.camera, Page::edit, clip != nullptr);
            one(w.director, Page::director);
            one(w.films, Page::movies);

            const bool film = now == Page::projects && s.activeProject, cam = now == Page::edit && clip;
            const char* make = s.exporting ? t("export.cancel", "Cancel export") : film ? w.exportFilm : w.exportClip;
            float x = end - frame; // from the right end: close, help, export, settings, the recording
            const float closeAt = x;
            x -= frame + 4 * u;
            const float helpAt = x;
            float exportAt = 0;
            if (film || cam || s.exporting) exportAt = x -= xh::text_size(make).x + ImGui::GetStyle().FramePadding.x * 2 + 9 * u;
            const float settingsAt = x -= tab_width(w.settings) + 9 * u;
            if (s.recording) {
                char clock[24];
                const int whole = static_cast<int>(std::clamp(std::isfinite(s.recordingSeconds) ? s.recordingSeconds : 0., 0., 359999.));
                std::snprintf(clock, sizeof(clock), "%d:%02d", whole / 60, whole % 60);
                const auto words = std::string(t("notice.rec", "REC")) + "  " + clock;
                const float wide = xh::figures(nullptr, em, {}, 0, words.c_str());
                const ImVec2 dot{x - wide - 22 * u, at.y + frame / 2};
                for (int i = 3; i > 0; --i) draw->AddCircleFilled(dot, (4.5f + 1.6f * float(i)) * u, xh::fade(xh::live, 20));
                draw->AddCircleFilled(dot, 4.5f * u, xh::live);
                xh::figures(draw, em, {x - wide - 9 * u, at.y + (frame - em) / 2}, xh::bad, words.c_str());
            }
            ImGui::SetCursorScreenPos({settingsAt, at.y});
            if (focusPage && now == Page::settings) ImGui::SetKeyboardFocusHere();
            if (tab(w.settings, now == Page::settings, api.settingsDraft() != nullptr)) go(Page::settings);
            if (exportAt > 0) {
                ImGui::SetCursorScreenPos({exportAt, at.y});
                ImGui::BeginDisabled(film && s.segments.empty() && !s.exporting);
                const bool pressed = xh::button(make, {0, 0}, s.exporting ? xh::Kind::danger : cam && s.guideVisible ? xh::Kind::normal : xh::Kind::primary);
                if (stopExport(api, s.exporting, pressed && s.exporting)) api.submit({Action::stop});
                else if (pressed && !s.exporting)
                    api.submit(film ? Command{Action::exportProject, 0, 0, 0., {}, s.activeProject}
                                    : Command{Action::exportClip, clip->id, 0, 0., {}, s.activeProject, s.activeSegment});
                ImGui::EndDisabled();
            }
            ImGui::SetCursorScreenPos({helpAt, at.y});
            if (xh::sign_button(s.helpVisible ? t("help.hide_button", "Hide Help (F1)") : t("help.show_button", "Help / Controls (F1)"),
                                xh::Sign::question)) api.submit({Action::toggleHelp});
            ImGui::SetCursorScreenPos({closeAt, at.y});
            if (xh::sign_button(t("home.back_to_game", "Back to Game"), xh::Sign::cross)) open = false;
        }
        ImGui::EndChild();
        barFrame_ = ImGui::GetFrameCount();
        barBottom_ = barTop + barHeight;
        hudRight_ = right;
        nowTop_ = 0;

        const float top = barBottom_ + gap;
        const bool film = now == Page::projects && s.activeProject && !s.segments.empty(), cam = now == Page::edit && clip;
        const auto tail = [&] { // what the controller's buttons do, and what happened last
            statusLine(s, api);
        };
        if (film || cam) {
            // ---- the time line along the lower edge, as high as it needs
            const float most = size.y * .5f, wanted = lineHeight_ > 0 ? lineHeight_ : em * 14;
            const float height = std::min(most, wanted), lineTop = from.y + size.y - margin - height;
            const float side = std::min(em * 23.5f, size.x * .34f);
            // With the pad the time line lay behind thirty presses down the panel. A press to the
            // left that finds nothing more there leads to it.
            const auto& g = *GImGui;
            bool toLine = std::exchange(leftFrom_, 0) == g.NavId && g.NavId && ImGui::GetIO().NavVisible;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) {
                bool chosen = false;
                for (const auto* w = g.NavWindow; w; w = w->ParentWindow) chosen |= std::strstr(w->Name, "/##chosen") != nullptr;
                if (chosen && !widgetOwnedCancel_ && !g.ActiveId) leftFrom_ = g.NavId;
                toLine = false;
            }
            // ---- what is chosen, at the right
            if (panel("##chosen", {right - side, top}, {side, lineTop - gap - top})) {
                if (film) {
                    filmClip(s, api, true);
                    xh::Checkbox(t("film.snap", "Snap to beat and marks"), &filmSnap_);
                    ImGui::SetItemTooltip("%s", t("film.snap_tip", "Hold Alt to go between them."));
                    filmMusic(s, api, true);
                    projects(s, api, 2);
                    exportOptionsPanel(s, api);
                    exportLook(s, api);
                    filmNeeds3d(s, api);
                    if (xh::button(t("help.save_the_project","Save project"))) api.submit({Action::saveProject, 0, 0, 0., {}, s.activeProject});
                    beside(t("edit.save_still","Save still"));
                    if (xh::button(t("edit.save_still","Save still"))) api.submit({Action::saveStill, 0, 0, 0., {}, s.activeProject});
                } else {
                    guide(s, api);
                    if (titleOf_ != clip->name) { titleOf_ = clip->name; title_ = first_run::clip_title(clip->name); }
                    heading(title_.c_str());
                    timeline(*clip, s, api, 2);
                    exportOptionsPanel(s, api);
                    exportLook(s, api);
                    clipWorldPanel(s, api);
                }
                tail();
            }
            ImGui::EndChild();
            if (panel("##line", {left, lineTop}, {right - left, height})) {
                if (toLine) ImGui::SetKeyboardFocusHere();
                if (film) { filmTools(s, api); filmLine(s, api, true); }
                else timeline(*clip, s, api, 1);
                const auto& laid = ImGui::GetCurrentWindow()->DC;
                lineHeight_ = laid.CursorMaxPos.y - laid.CursorStartPos.y + ImGui::GetStyle().WindowPadding.y * 2 + 1;
            }
            ImGui::EndChild();
            hudRight_ = right - side - gap;
            nowTop_ = lineTop;
        } else {
            // ---- every other page: a panel at the left, as high as it needs
            const float most = from.y + size.y - em * 4.6f - top;
            const float height = wantedHeight_ > 0 ? std::min(wantedHeight_, most) : most;
            if (panel("##page", {left, top}, {std::min(em * 40.f, right - left), height})) {
                if (now == Page::home) xh::key_line(keyHint(s, api), ImGui::GetContentRegionAvail().x);
                pageBody(s, api, clip, focusPage, previous, open);
                ImGui::Dummy({0, 0});
                tail();
                const auto& laid = ImGui::GetCurrentWindow()->DC;
                wantedHeight_ = laid.CursorMaxPos.y - laid.CursorStartPos.y + ImGui::GetStyle().WindowPadding.y * 2 + 2;
            }
            ImGui::EndChild();
        }
        widgetOwnedCancel_ = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    }
    ImGui::End();
    if (((page_ == Page::projects && s.activeProject) || page_ == Page::edit) && s.toast.empty() && ImGui::GetTime() - statusAt_ < 5)
        drawToast(sayStatus(api, s.status));
    if (!open) leave(s, api);
}
}
