// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <bitset>
#include <cstdio>
#include <string_view>

namespace replay_editor::ui {
namespace {
constexpr ImU32 paper = IM_COL32(239, 228, 207, 255);
constexpr ImU32 gold = IM_COL32(224, 177, 86, 255);
constexpr ImU32 red = IM_COL32(154, 37, 38, 255);

void exportLook(const Snapshot& s, Services& api) {
    if (!ImGui::CollapsingHeader(api.label("fx.export_look","Export colour look"))) return;
    const char* names[] = {api.label("fx.original","Original"), api.label("fx.warm","Warm"),
        api.label("fx.cool","Cool"), api.label("fx.noir","Noir"), api.label("fx.vintage","Vintage"),
        api.label("fx.high_contrast","High contrast")};
    auto grade = s.exportGrade;
    int selected = static_cast<int>(grade.look);
    bool changed = ImGui::Combo(api.label("fx.preset","Preset"), &selected, names, IM_ARRAYSIZE(names));
    grade.look = static_cast<replay::fx::Look>(selected);
    float percent = grade.intensity * 100.f;
    if (ImGui::SliderFloat(api.label("fx.intensity","Intensity"), &percent, 0, 100, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.intensity = percent / 100.f;
        changed = true;
    }
    if (changed) {
        Command cmd{Action::setExportGrade};
        cmd.exportGrade = grade;
        api.submit(cmd);
    }
    ImGui::TextUnformatted(api.label("fx.preview","Swatches (original above, preview below)"));
    constexpr replay::fx::Rgb swatches[] = {{0,0,0},{.25f,.25f,.25f},{.5f,.5f,.5f},{1,1,1},
        {.75f,.5f,.375f},{.5f,.625f,.25f},{.25f,.5f,.75f},{.75f,.25f,.375f}};
    const auto pos = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x / IM_ARRAYSIZE(swatches);
    const float h = ImGui::GetTextLineHeight();
    for (int row=0; row<2; ++row) {
        for (int i=0; i<IM_ARRAYSIZE(swatches); ++i) {
            auto c = row ? replay::fx::gradeColor(swatches[i],grade) : swatches[i];
            ImGui::GetWindowDrawList()->AddRectFilled({pos.x+i*w,pos.y+row*h}, {pos.x+(i+1)*w,pos.y+(row+1)*h},
                ImGui::ColorConvertFloat4ToU32({c[0],c[1],c[2],1}));
        }
    }
    ImGui::Dummy({w*IM_ARRAYSIZE(swatches),2*h});
}

void heading(const char* title) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetFrameHeight() * 1.35f;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x+w-4, p.y+h}, red);
    for (int row = 0; row < static_cast<int>(h); row += 2) {
        const float edge = w - static_cast<float>((row*19)%13);
        draw->AddLine({p.x+edge-12,p.y+row}, {p.x+w,p.y+row}, IM_COL32(112,30,28,255));
    }
    draw->AddText({p.x+8, p.y+(h-ImGui::GetTextLineHeight())/2}, paper, title);
    ImGui::Dummy({w, h});
}

void pushStableId(Id id) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(id));
    ImGui::PushID(buffer);
}

void timeText(double seconds, char (&buffer)[48]) {
    seconds = std::clamp(std::isfinite(seconds) ? seconds : 0., 0., 35999999.);
    const auto ms = static_cast<long long>(std::round(seconds*1000));
    std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld.%03lld", ms/60000, (ms/1000)%60, ms%1000);
}

bool row(const char* label) {
    return ImGui::Button(label, {-1, 0});
}

bool confirmRemoval(Id owner, Id item, const char* action, const char* question, Services& api) {
    ImGui::PushID(std::to_string(owner).c_str());
    ImGui::PushID(std::to_string(item).c_str());
    if (ImGui::Button(action)) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    if (ImGui::BeginPopupModal("##confirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(question);
        const bool cancel = ImGui::Button(api.label("help.cancel", "Cancel"));
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        confirmed = ImGui::Button(action);
        if (cancel || confirmed || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::PopID();
    return confirmed;
}

void padHint(const char* glyph, ImU32 color, const char* caption) {
    const float size = ImGui::GetTextLineHeight();
    const auto pos = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddCircleFilled({pos.x + size/2, pos.y + size/2}, size/2, color);
    draw->AddText({pos.x + (size-ImGui::CalcTextSize(glyph).x)/2, pos.y}, IM_COL32_WHITE, glyph);
    ImGui::Dummy({size,size});
    ImGui::SameLine();
    ImGui::TextUnformatted(caption);
}

template<typename Range, typename Entry>
bool targetPicker(const char* label, Id& selected, const Range& choices, Entry entry, Services& api) {
    char unresolved[24];
    std::snprintf(unresolved, sizeof(unresolved), "#%llu", static_cast<unsigned long long>(selected));
    const char* none = api.label("common.none", "None");
    const char* preview = selected ? unresolved : none;
    for (const auto& choice : choices) {
        if (selected && entry(choice).id == selected) preview = entry(choice).name.c_str();
    }
    if (!ImGui::BeginCombo(label, preview)) return false;
    const Id previous = selected;
    if (ImGui::Selectable(none, !selected)) selected = 0;
    for (const auto& choice : choices) {
        const auto& item = entry(choice);
        if (!item.id) continue;
        pushStableId(item.id);
        const auto pos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##target", selected == item.id)) selected = item.id;
        ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), item.name.c_str());
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return previous != selected;
}

bool targetBinding(TargetBinding& binding, const char* label, const char* boneLabel,
                   const Snapshot& snapshot, Services& api) {
    bool changed = targetPicker(label, binding.entity, snapshot.cameraTargets,
        [](const CameraTarget& target) -> const NamedTarget& { return target.entity; }, api);
    if (changed) binding.bone = 0;
    for (const auto& target : snapshot.cameraTargets) {
        if (!binding.entity || target.entity.id != binding.entity) continue;
        if (!target.bones.empty() || binding.bone)
            changed |= targetPicker(boneLabel, binding.bone, target.bones,
                [](const NamedTarget& bone) -> const NamedTarget& { return bone; }, api);
        break;
    }
    return changed;
}

bool splineInspector(Marker& marker, const Snapshot& snapshot, Services& api) {
    if (!ImGui::TreeNode(api.label("marker.spline_options", "Spline Options"))) return false;
    bool own = marker.spline.has_value();
    bool changed = ImGui::Checkbox(api.label("ui.custom_spline", "Override spline defaults"), &own);
    auto settings = marker.spline.value_or(snapshot.splineDefaults);
    ImGui::BeginDisabled(!own);
    int profile = static_cast<int>(settings.profile);
    const char* profiles[] = {api.label("ui.natural", "Natural"), api.label("ui.continuous", "Continuous"),
                              api.label("ui.per_segment", "Per Segment")};
    if (ImGui::Combo(api.label("spline.profile", "Speed Profile"), &profile, profiles, 3)) {
        settings.profile = static_cast<SplineProfile>(profile);
        changed = true;
    }
    const auto slider = [&](const char* key, const char* fallback, float& value) {
        return ImGui::SliderFloat(api.label(key, fallback), &value, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    };
    ImGui::BeginDisabled(settings.profile == SplineProfile::natural);
    changed |= slider("spline.curve_shape", "Curve Shape", settings.curveShape);
    ImGui::EndDisabled();
    changed |= slider("spline.ease_in", "Ease In", settings.easeIn);
    changed |= slider("spline.ease_out", "Ease Out", settings.easeOut);
    changed |= slider("spline.weight", "Camera Weight", settings.weight);
    ImGui::EndDisabled();
    ImGui::TreePop();
    if (changed) marker.spline = own ? std::optional<SplineSettings>(settings) : std::nullopt;
    return changed;
}
}

void EditorUi::drawCaptureHud(bool recording, bool bufferSaved, Services& api) {
    if (!recording && !bufferSaved) return;
    const auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({view->WorkPos.x + view->WorkSize.x - 12, view->WorkPos.y + 12},
                            ImGuiCond_Always, {1, 0});
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                           ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##capture_status", nullptr, flags)) {
        if (recording) ImGui::TextColored({1,.4f,.36f,1}, "%s", api.label("notice.rec", "REC"));
        if (bufferSaved) ImGui::TextUnformatted(api.label("notice.clip_saved", "CLIP SAVED"));
    }
    ImGui::End();
}

void EditorUi::draw(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const Clip* clip = activeClipIndex_.find(s.clips, s.activeClip);
    if (observedClip_ != s.activeClip) {
        observedClip_ = s.activeClip;
        draggingMarker_ = selectedMarker_ = 0;
        if (clip) page_ = Page::edit;
    }
    if (observedProject_ != s.activeProject) {
        observedProject_ = s.activeProject;
        selectedSegment_ = 0;
        if (s.activeProject) page_ = Page::projects;
    }
    if (observedSegment_ != s.activeSegment) {
        observedSegment_ = s.activeSegment;
        if (clip && s.activeSegment) page_ = Page::edit;
    }
    if (!clip && page_ == Page::edit) page_ = Page::gallery;
    const auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize({std::min(620.f, view->WorkSize.x),std::min(615.f, view->WorkSize.y)}, ImGuiCond_FirstUseEver);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(28,24,21,246));
    ImGui::PushStyleColor(ImGuiCol_Text, paper);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(62,53,47,255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(125,48,43,255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, red);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, gold);
    bool open = true;
    if (ImGui::Begin("Replay Editor###victory_replay_editor", &open)) {
        // ImGui processes cancel before draw. Let an active editor or popup from
        // the preceding frame handle B without also navigating out of its page.
        const bool back = ImGui::IsWindowFocused() && !widgetOwnedCancel_ &&
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
        if (back) {
            if (page_ == Page::home) open = false;
            else page_ = Page::home;
        }
        const Page previous = drawnPage_;
        const bool focusPage = ImGui::GetIO().NavVisible && previous != page_;
        drawnPage_ = page_;
        ImGui::TextWrapped("%s", t("ui.hotkey_hint", "F4 Record / stop    Shift+F4 Save buffer    F11 Free camera    Ctrl+E Export"));
        if (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) {
            padHint("A", IM_COL32(40,105,53,255), t("keys.select", "Select"));
            ImGui::SameLine();
            padHint("B", red, t("ui.back", "Back"));
        }
        ImGui::Separator();
        if (focusPage && page_ != Page::home) ImGui::SetKeyboardFocusHere();
        if (page_ != Page::home && ImGui::Button(t("ui.home", "Home"))) page_ = Page::home;
        if (page_ == Page::home) {
            heading("Replay Editor");
            ImGui::BeginDisabled(!s.canRecord && !s.recording);
            if (row(s.recording ? t("home.stop_recording","Stop Recording") : t("home.start_recording","Start Recording")))
                api.submit({Action::toggleRecording});
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!s.canSaveBuffer);
            if (row(t("home.save_buffer","Save Replay Buffer"))) api.submit({Action::saveBuffer});
            ImGui::EndDisabled();
            if (focusPage && previous == Page::gallery) ImGui::SetKeyboardFocusHere();
            if (row(t("home.recorded_clips","Recorded Clips"))) page_ = Page::gallery;
            if (focusPage && previous == Page::projects) ImGui::SetKeyboardFocusHere();
            if (row(t("home.projects","Projects"))) page_ = Page::projects;
            if (focusPage && previous == Page::edit && clip) ImGui::SetKeyboardFocusHere();
            if (clip && row(t("home.edit_clip","Edit Clip"))) page_ = Page::edit;
            if (focusPage && previous == Page::settings && api.settingsDraft()) ImGui::SetKeyboardFocusHere();
            if (api.settingsDraft() && row(t("home.replay_settings","Replay Settings"))) page_ = Page::settings;
            const auto& presets = replay::exporting::presets;
            if (ImGui::BeginCombo(t("export.preset", "Export preset"), presets.at(static_cast<size_t>(s.exportPreset)).label)) {
                for (size_t i = 0; i < presets.size(); ++i) {
                    const auto preset = static_cast<replay::exporting::Preset>(i);
                    if (ImGui::Selectable(presets[i].label, preset == s.exportPreset)) {
                        Command command{Action::selectExportPreset};
                        command.preset = preset;
                        api.submit(command);
                    }
                    if (preset == s.exportPreset) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (row(t("home.back_to_game","Back to Game"))) open = false;
        } else if (page_ == Page::settings) {
            if (auto* draft = api.settingsDraft()) {
                using namespace replay::settings;
                heading(t("home.replay_settings","Replay Settings"));
                if (ImGui::BeginCombo(t("settings.language","Language"),draft->language.c_str())) {
                    for (auto language : languages)
                        if (ImGui::Selectable(language,draft->language==language)) draft->language=language;
                    ImGui::EndCombo();
                }
                ImGui::Combo(t("settings.codec","Export codec"),&draft->codec,codecs,static_cast<int>(std::size(codecs)));
                ImGui::SliderInt(t("settings.fps","Export frames per second"),&draft->fps,1,240);
                ImGui::SliderInt(t("settings.buffer_seconds","Replay buffer (seconds)"),&draft->bufferSeconds,1,60);
                ImGui::SliderInt(t("settings.capture","Recording volume"),&draft->capturePercent,0,100,"%d%%");
                ImGui::SliderInt(t("settings.preview","Preview volume"),&draft->previewPercent,0,100,"%d%%");
                if (ImGui::TreeNode(t("settings.bindings","Key bindings"))) {
                    ImGui::TextWrapped("%s",t("settings.key_hint","Enter a Windows virtual-key code in hexadecimal. Use 00 to disable."));
                    for (size_t i=0;i<draft->bindings.size();++i) {
                        auto& b=draft->bindings[i];
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::TextUnformatted(commands[i]);
                        ImGui::InputScalar("Key",ImGuiDataType_U32,&b.vk,nullptr,nullptr,"%02X",ImGuiInputTextFlags_CharsHexadecimal);
                        ImGui::CheckboxFlags("Shift",&b.modifiers,1u); ImGui::SameLine();
                        ImGui::CheckboxFlags("Ctrl",&b.modifiers,2u); ImGui::SameLine();
                        ImGui::CheckboxFlags("Alt",&b.modifiers,4u); ImGui::SameLine();
                        ImGui::CheckboxFlags("Win",&b.modifiers,8u);
                        ImGui::PopID();
                    }
                    ImGui::TreePop();
                }
                if (row(t("settings.defaults","Restore defaults"))) *draft=Values{};
                if (row(t("settings.save","Save for next launch"))) api.saveSettings();
            }
        } else if (page_ == Page::projects) {
            projects(s, api);
            if (s.activeProject) exportLook(s, api);
        } else if (page_ == Page::gallery) {
            gallery(s, api);
        } else if (clip) {
            heading(clip->name.c_str());
            exportLook(s, api);
            timeline(*clip, s, api);
        }
        widgetOwnedCancel_ = ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        if (!s.status.empty()) ImGui::TextWrapped("%s", s.status.c_str());
    }
    ImGui::End();
    ImGui::PopStyleColor(6);
    if (!open) api.submit({Action::closeEditor});
}

void EditorUi::projects(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    auto send = [&](Action action, Id segment = 0, double delta = 0, Id clip = 0) {
        api.submit({action,clip,0,delta,{},s.activeProject,segment});
    };
    heading(t("home.projects","Projects"));
    if (ImGui::Button(t("home.new_project","New Project"))) send(Action::newProject);
    for (const auto& project : s.projects) {
        pushStableId(project.id);
        // Draw file names as text so user-supplied ## never alters the widget ID.
        if (ImGui::Selectable("##project",project.id == s.activeProject))
            api.submit({Action::openProject,0,0,0,{},project.id});
        ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(),paper,project.name.c_str());
        ImGui::PopID();
    }
    if (!s.activeProject) return;
    ImGui::Separator();
    ImGui::PushID("sequence");
    for (const auto& item : s.segments) {
        pushStableId(item.id);
        if (ImGui::Selectable("##segment",item.id == selectedSegment_)) selectedSegment_ = item.id;
        char duration[48]; timeText(item.outSeconds-item.inSeconds,duration);
        const auto line = std::string(duration)+"    "+item.name;
        ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(),paper,line.c_str());
        ImGui::PopID();
    }
    ImGui::PopID();
    const auto it = std::find_if(s.segments.begin(),s.segments.end(),
        [&](const Segment& segment){ return segment.id == selectedSegment_; });
    if (it != s.segments.end()) {
        if (ImGui::Button(t("keys.edit_clip","Edit clip"))) {
            send(Action::openSegment,it->id);
            if (it->id == s.activeSegment && activeClipIndex_.find(s.clips, s.activeClip)) page_ = Page::edit;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(it == s.segments.begin());
        if (ImGui::Button(t("ui.earlier","Earlier"))) send(Action::moveSegment,it->id,-1);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(it+1 == s.segments.end());
        if (ImGui::Button(t("ui.later","Later"))) send(Action::moveSegment,it->id,1);
        ImGui::EndDisabled();
        if (ImGui::Button(t("ui.duplicate","Duplicate"))) send(Action::duplicateSegment,it->id);
        ImGui::SameLine();
        if (confirmRemoval(s.activeProject, it->id, t("keys.remove","Remove"),
                           t("ui.remove_segment_confirm","Remove this clip from the project?"), api)) send(Action::removeSegment,it->id);
    }
    if (ImGui::BeginCombo(t("keys.add_clip","Add clip"),"")) {
        for (const auto& clip : s.clips) {
            pushStableId(clip.id);
            if (ImGui::Selectable("##append")) send(Action::appendSegment,0,0,clip.id);
            ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(),paper,clip.name.c_str());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    audioPanel(s,api);
    if (ImGui::Button(t("help.save_the_project","Save project"))) send(Action::saveProject);
    ImGui::SameLine();
    ImGui::BeginDisabled(s.segments.empty());
    if (ImGui::Button(t("edit.export","Export video"))) send(Action::exportProject);
    ImGui::EndDisabled();
}

void EditorUi::gallery(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    heading(t("gallery.title","RECORDED CLIPS"));
    if (s.clips.empty()) ImGui::TextWrapped("%s", t("gallery.empty","No clips yet. Record one from the home screen."));
    ImGui::InputText(t("ui.clip_filter","Filter by name"), clipFilter_, sizeof(clipFilter_));
    const char* orders[] = {t("ui.library_order","Library order"), t("ui.name_order","Name (A-Z)"),
                            t("ui.longest_first","Longest first")};
    ImGui::Combo(t("gallery.sort_by","Sort by"), &gallerySort_, orders, 3);
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a'-'A')) : c; };
    const std::string_view filter(clipFilter_);
    std::vector<const Clip*> visible;
    for (const auto& clip : s.clips) {
        if (filter.empty() || std::search(clip.name.begin(), clip.name.end(), filter.begin(), filter.end(),
            [&](char a, char b) { return fold(a) == fold(b); }) != clip.name.end()) visible.push_back(&clip);
    }
    if (gallerySort_ == 1) {
        std::stable_sort(visible.begin(), visible.end(), [&](const Clip* a, const Clip* b) {
            return std::lexicographical_compare(a->name.begin(), a->name.end(), b->name.begin(), b->name.end(),
                [&](char x, char y) { return static_cast<unsigned char>(fold(x)) < static_cast<unsigned char>(fold(y)); });
        });
    } else if (gallerySort_ == 2) {
        std::stable_sort(visible.begin(), visible.end(), [](const Clip* a, const Clip* b) {
            return (std::isfinite(a->durationSeconds) ? a->durationSeconds : 0.) >
                   (std::isfinite(b->durationSeconds) ? b->durationSeconds : 0.);
        });
    }
    if (visible.empty() && !s.clips.empty()) ImGui::TextUnformatted(t("ui.no_matches","No matching clips."));
    for (const Clip* item : visible) {
        const auto& entry = *item;
        const std::string id = std::to_string(entry.id);
        ImGui::PushID(id.c_str());
        if (entry.thumbnail) {
            ImGui::Image((ImTextureID)(intptr_t)entry.thumbnail, {72, 40});
            ImGui::SameLine();
        } else if (entry.preview) {
            const auto& image=*entry.preview;
            const auto pos=ImGui::GetCursorScreenPos();
            if (ImGui::IsRectVisible({72,40})) {
                auto* draw=ImGui::GetWindowDrawList();
                for (int y=0;y<image.height;++y) for (int x=0;x<image.width;++x) {
                    const ImVec2 a{pos.x+x*2,pos.y+y*2};
                    draw->AddRectFilled(a,{a.x+2,a.y+2},image.rgba[y*image.width+x]);
                }
            }
            ImGui::Dummy({72,40});
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        if (ImGui::Selectable("##clip", entry.id == s.activeClip, 0, {0, ImGui::GetTextLineHeight()})) {
            if (entry.id == s.activeClip) page_ = Page::edit;
            else api.submit({Action::openClip, entry.id});
        }
        ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(), paper, entry.name.c_str());
        char duration[48]; timeText(entry.durationSeconds, duration);
        ImGui::TextDisabled("%s", duration);
        ImGui::EndGroup();
        if (ImGui::BeginPopupContextItem("clip options")) {
            if (ImGui::MenuItem(t("ui.archive","Archive clip"))) archiveCandidate_ = entry.id;
            ImGui::EndPopup();
        }
        bool favourite = entry.favourite;
        if (ImGui::Checkbox(t("ui.favourite", "Favourite"), &favourite))
            api.submit({Action::setFavourite, entry.id, 0, favourite ? 1. : 0.});
        ImGui::SameLine();
        if (ImGui::SmallButton(t("ui.archive", "Archive clip"))) archiveCandidate_ = entry.id;
        ImGui::PopID();
    }

    const auto candidate = std::find_if(s.clips.begin(), s.clips.end(),
        [&](const Clip& item) { return item.id == archiveCandidate_; });
    if (archiveCandidate_ && candidate != s.clips.end()) {
        if (!ImGui::IsPopupOpen("##archive")) ImGui::OpenPopup("##archive");
        if (ImGui::BeginPopupModal("##archive",nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(t("ui.archive_confirm","Archive this clip?"));
            ImGui::TextUnformatted(candidate->name.c_str());
            const bool cancel = ImGui::Button(t("help.cancel","Cancel"));
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            const bool confirm = ImGui::Button(t("ui.archive","Archive clip"));
            if (confirm) api.submit({Action::archiveClip, archiveCandidate_});
            if (confirm || cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                archiveCandidate_ = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    } else archiveCandidate_ = 0;
}

void EditorUi::timeline(const Clip& clip, const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, Id marker = 0, double value = 0.) {
        api.submit({action, clip.id, marker, value, {}, s.activeProject, s.activeSegment});
    };
    const double end = clip.durationSeconds;
    if (!std::isfinite(end) || end <= 0.) return;
    const double now = std::clamp(std::isfinite(s.playheadSeconds) ? s.playheadSeconds : 0., 0., end);
    char current[48], duration[48];
    timeText(now,current); timeText(end,duration);
    ImGui::Text("%s / %s", current, duration);
    if (ImGui::Button(s.playing ? t("keys.pause","Pause") : t("keys.play","Play"))) send(Action::togglePlayback);
    ImGui::SameLine();
    if (ImGui::Button(t("edit.add_marker","Add marker here"))) send(Action::addMarker, 0, now);
    float rate = s.playbackPercent;
    if (ImGui::SliderFloat(t("help.playback_speed","Playback speed"), &rate, 5, 200, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
        send(Action::playbackSpeed, 0, rate);

    const auto p = ImGui::GetCursorScreenPos();
    const float width = std::max(20.f, ImGui::GetContentRegionAvail().x);
    const float height = ImGui::GetFrameHeight()*2;
    const float mid = p.y+height*.5f;
    const auto x = [&](double seconds) { return p.x+6+static_cast<float>(std::clamp(seconds/end,0.,1.))*(width-12); };
    ImGui::InvisibleButton("##timeline", {width,height});
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p,{p.x+width,p.y+height},IM_COL32(55,46,38,255));
    draw->AddLine({x(0),mid},{x(end),mid},paper);
    const auto mouse = ImGui::GetIO().MousePos;
    const double cursor = std::clamp(static_cast<double>((mouse.x-p.x-6)/(width-12)),0.,1.)*end;
    const Marker* hit = nullptr;
    float nearest = 8.f;
    // Subpixel-overlapping markers share a glyph. Keep hit testing at their
    // original times and draw the selected glyph on top.
    std::bitset<4096> drawnColumns;
    const auto diamondAt = [&](float mx, ImU32 color) {
        const ImVec2 diamond[] = {{mx,mid-7},{mx+5,mid},{mx,mid+7},{mx-5,mid}};
        draw->AddConvexPolyFilled(diamond,4,color);
    };
    const Marker* selected = selectedMarkerIndex_.find(s.markers, selectedMarker_);
    for (const auto& marker : s.markers) {
        const float mx = x(marker.id == draggingMarker_ ? dragSeconds_ : marker.seconds);
        if (!std::isfinite(mx)) continue;
        const auto column = static_cast<std::size_t>(std::clamp(
            (mx - p.x) * std::min(1.f, 4095.f / width), 0.f, 4095.f));
        if (!drawnColumns.test(column)) {
            drawnColumns.set(column);
            diamondAt(mx, gold);
        }
        const float distance = std::abs(mouse.x-mx);
        if (distance < nearest && std::abs(mouse.y-mid)<10) { hit = &marker; nearest = distance; }
    }
    if (selected) {
        const float mx = x(selected->id == draggingMarker_ ? dragSeconds_ : selected->seconds);
        if (std::isfinite(mx)) diamondAt(mx, paper);
    }
    draw->AddLine({x(now),p.y},{x(now),p.y+height},red,2.5f);
    if (ImGui::IsItemClicked()) {
        draggingMarker_ = 0;
        if (hit) {
            selectedMarker_ = hit->id;
            selected = hit;
            if (!hit->boundary) { draggingMarker_ = hit->id; dragSeconds_ = hit->seconds; }
            send(Action::seek,0,hit->seconds);
        }
    }
    if (ImGui::IsItemActive()) {
        if (draggingMarker_ && ImGui::IsMouseDragging(0)) dragSeconds_ = cursor;
        else if (!draggingMarker_ && !(hit && ImGui::IsItemClicked())) send(Action::seek,0,cursor);
    }
    if (draggingMarker_ && !ImGui::IsMouseDown(0)) {
        if (ImGui::IsItemDeactivated() && ImGui::GetIO().MouseDragMaxDistanceSqr[0] >=
            ImGui::GetIO().MouseDragThreshold*ImGui::GetIO().MouseDragThreshold)
            send(Action::moveMarker,draggingMarker_,cursor);
        draggingMarker_ = 0;
    }
    // The numeric playhead also supports keyboard/gamepad navigation.
    double position = now, start = 0.;
    if (ImGui::SliderScalar(t("ui.playhead","Playhead"), ImGuiDataType_Double, &position, &start, &end,
                            "%.3f s", ImGuiSliderFlags_AlwaysClamp)) send(Action::seek,0,position);
    if (ImGui::CollapsingHeader(t("ui.dolly_preview","Dolly preview"))) {
        if (const auto preview = api.dollyPreview()) {
            const auto& points = preview->path;
            auto low = preview->eye, high = low;
            for (size_t i=0; i<points.size(); ++i) {
                for (int axis=0; axis<2; ++axis) {
                    low[axis] = std::min(low[axis],points[i][axis]);
                    high[axis] = std::max(high[axis],points[i][axis]);
                }
            }
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const ImVec2 size{width,90.f};
            ImGui::Dummy(size);
            const double scale = std::min((width-16)/std::max(1e-6,high[0]-low[0]),
                                          (size.y-16)/std::max(1e-6,high[1]-low[1]));
            const auto project = [&](const DollyPreview::Point& v) -> ImVec2 {
                return {origin.x+width*.5f+float(scale*(v[0]-(low[0]+high[0])*.5)),
                        origin.y+size.y*.5f-float(scale*(v[1]-(low[1]+high[1])*.5))};
            };
            for (size_t i=1; i<points.size(); ++i)
                draw->AddLine(project(points[i-1]),project(points[i]),gold,2.f);
            const auto eye = project(preview->eye);
            const double yaw = preview->headingRadians;
            draw->AddCircleFilled(eye,4.f,paper);
            draw->AddLine(eye,{eye.x-8*float(std::sin(yaw)),eye.y-8*float(std::cos(yaw))},paper,2.f);
            ImGui::Text("XYZ  %.2f  %.2f  %.2f",preview->eye[0],preview->eye[1],preview->eye[2]);
        } else ImGui::TextUnformatted(t("ui.dolly_hint","Choose Dolly on the starting marker and scrub to the shot."));
    }
    const char* preview = t("common.none","None");
    if (selected) {
        timeText(selected->seconds,current);
        preview = current;
    }
    if (ImGui::BeginCombo(t("edit.markers","Markers"), preview)) {
        for (const auto& m : s.markers) {
            timeText(m.seconds,current);
            pushStableId(m.id);
            if (ImGui::Selectable(current,m.id == selectedMarker_)) { selected = &m; selectedMarker_ = m.id; send(Action::seek,0,m.seconds); }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (selected) {
        auto marker = *selected;
        heading(t("edit.title.marker","MARKER"));
        const char* blends[] = {t("marker.blend.none","No Blend"), t("marker.blend.linear","Linear"),
                                t("marker.blend.smooth","Smooth"), t("marker.blend.spline","Spline"), t("marker.blend.ease","Ease"), t("marker.blend.dolly","Dolly")};
        int blend = static_cast<int>(marker.blend);
        bool changed = ImGui::Combo(t("marker.blend","Blend"), &blend, blends,IM_ARRAYSIZE(blends));
        marker.blend = static_cast<Blend>(blend);
        if (marker.blend == Blend::spline) changed |= splineInspector(marker, s, api);
        if (marker.blend == Blend::dolly) {
            auto settings = marker.spline.value_or(s.splineDefaults);
            bool eased = ImGui::SliderFloat(t("spline.ease_in","Ease In"), &settings.easeIn, 0, 1);
            eased |= ImGui::SliderFloat(t("spline.ease_out","Ease Out"), &settings.easeOut, 0, 1);
            if (eased) { marker.spline = settings; changed = true; }
        }
        const char* cameras[] = {t("camera.game","Game Camera"), t("camera.free","Free Camera"),
            t("camera.front","Front"), t("camera.back","Back"), t("camera.side","Side"),
            t("camera.top","Top"), t("camera.look_at","Look At"), t("camera.attached","Attached")};
        int camera = static_cast<int>(marker.camera);
        if (ImGui::Combo(t("marker.camera","Camera"), &camera, cameras, IM_ARRAYSIZE(cameras))) {
            marker.camera = static_cast<Camera>(camera);
            changed = true;
        }
        if (marker.camera == Camera::free || marker.camera == Camera::attached || marker.blend == Blend::dolly) {
            changed |= targetBinding(marker.attach, t("marker.attach", "Attach Target"),
                                     t("marker.attach_bone", "Attach Bone"), s, api);
        }
        if (marker.camera != Camera::recorded || marker.blend == Blend::dolly) {
            changed |= targetBinding(marker.lookAt, t("marker.look_at", "Look At Target"),
                                     t("marker.look_at_bone", "Look At Bone"), s, api);
        }
        if (marker.camera >= Camera::front && marker.camera <= Camera::top) {
            changed |= ImGui::SliderFloat(t("camera.preset_distance","Distance (m)"),
                &marker.presetDistanceMeters, .1f, 100.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        } else if (marker.camera != Camera::recorded || marker.blend == Blend::dolly) {
            if (ImGui::DragFloat3(t("marker.position","Position"), marker.position, .05f)) changed = true;
            if (ImGui::DragFloat3(t("ui.rotation","Rotation"), marker.rotationDegrees, .25f)) changed = true;
        }
        if (!marker.boundary) {
            double timestamp = marker.seconds;
            if (ImGui::SliderScalar(t("ui.marker_time","Marker time"), ImGuiDataType_Double, &timestamp,
                                    &start, &end, "%.3f s", ImGuiSliderFlags_AlwaysClamp))
                send(Action::moveMarker, marker.id, timestamp);
        }
        const auto slider = [&](const char* label, float& value, float low, float high, const char* format) {
            if (ImGui::SliderFloat(label,&value,low,high,format,ImGuiSliderFlags_AlwaysClamp)) changed = true;
        };
        slider(t("marker.speed","Speed"),marker.speedPercent,5,200,"%.0f%%");
        slider(t("marker.fov","Field of View"),marker.fieldOfView,1,177.6f,"%.1f deg");
        slider(t("marker.focus_distance","Focus Distance"),marker.focusMeters,.1f,1000,"%.1f m");
        slider(t("marker.dof","Depth of Field"),marker.blurPercent,0,100,"%.0f%%");
        slider(t("marker.shake","Shake"),marker.shakePercent,0,100,"%.0f%%");
        if (changed) api.submit({Action::changeMarker,clip.id,marker.id,0,marker,s.activeProject,s.activeSegment});
        if (!marker.boundary && confirmRemoval(clip.id, marker.id, t("marker.delete","Delete"),
                                              t("ui.delete_marker_confirm","Delete this marker?"), api)) send(Action::removeMarker,marker.id);
    }
    if (ImGui::CollapsingHeader(t("overlay.timeline","Titles and fades"))) {
        const char* kinds[] = {t("overlay.title","Title"),t("overlay.to_black","Fade to black"),
            t("overlay.from_black","Fade from black"),t("overlay.to_white","Fade to white"),t("overlay.from_white","Fade from white"),
            t("overlay.dissolve","Dissolve into next clip")};
        const bool hasNext=s.activeSegment && !s.segments.empty() && s.segments.back().id!=s.activeSegment;
        const int count=hasNext ? IM_ARRAYSIZE(kinds) : IM_ARRAYSIZE(kinds)-1;
        if (cueKind_>=count) cueKind_=0;
        ImGui::Combo(t("overlay.kind","Overlay type"),&cueKind_,kinds,count);
        if (!cueKind_) ImGui::InputText(t("overlay.text","Title text"),titleText_,sizeof(titleText_));
        ImGui::SliderFloat(t("overlay.length","Length (seconds)"),&cueLength_,0.1f,30.f);
        auto begin=uint32_t(std::llround(now*1000));
        auto finish=uint32_t(std::llround(std::min(end,now+cueLength_)*1000));
        ImGui::BeginDisabled(begin>=finish || (!cueKind_ && !titleText_[0]));
        if (ImGui::Button(t("overlay.add","Add at playhead"))) {
            Command cmd{Action::addCue,clip.id,0,0,{},s.activeProject,s.activeSegment};
            cmd.cue={replay::format::CueKind(cueKind_),begin,finish,cueKind_ ? "" : titleText_};
            api.submit(cmd);
        }
        ImGui::EndDisabled();
        for (size_t i=0;i<s.cues.size();++i) {
            const auto& c=s.cues[i];
            ImGui::PushID(int(i));
            ImGui::Text("%.2f - %.2f  %s",c.begin_ms*.001,c.end_ms*.001,c.kind==replay::format::CueKind::title ? c.text.c_str() : kinds[int(c.kind)]);
            ImGui::SameLine();
            if (ImGui::SmallButton(t("keys.remove","Remove"))) {
                Command cmd{Action::removeCue,clip.id,0,double(i),{},s.activeProject,s.activeSegment};
                cmd.cue=c;
                api.submit(cmd);
            }
            ImGui::PopID();
        }
    }
    double trimStart = std::clamp(s.trimStartSeconds, 0., end);
    double trimEnd = s.trimEndSeconds < 0 ? end : std::clamp(s.trimEndSeconds, trimStart, end);
    if (ImGui::SliderScalar(t("ui.trim_in","Trim in"), ImGuiDataType_Double, &trimStart, &start, &trimEnd,
                            "%.3f s", ImGuiSliderFlags_AlwaysClamp) && trimStart < trimEnd)
        send(Action::setTrimStart,0,trimStart);
    if (ImGui::SliderScalar(t("ui.trim_out","Trim out"), ImGuiDataType_Double, &trimEnd, &trimStart, &end,
                            "%.3f s", ImGuiSliderFlags_AlwaysClamp) && trimEnd > trimStart)
        send(Action::setTrimEnd,0,trimEnd);
    if (s.activeProject && s.activeSegment) {
        // Both halves must retain the project editor's 66 ms minimum.
        ImGui::BeginDisabled(std::round(now * 1000) - std::round(trimStart * 1000) < 66 ||
                             std::round(trimEnd * 1000) - std::round(now * 1000) < 66);
        if (ImGui::Button(t("ui.split_segment", "Split at playhead")))
            send(Action::splitSegment, 0, now);
        ImGui::EndDisabled();
    }
    ImGui::Separator();
    if (ImGui::Button(t("help.save_the_clip","Save clip"))) send(Action::saveClip);
    ImGui::SameLine();
    if (ImGui::Button(t("edit.export","Export video"))) send(Action::exportClip);
}
}
