// SPDX-License-Identifier: GPL-3.0-only
// "Animation" part of the actor inspector on the Director page.
#include "replay_editor/editor_ui.hpp"
#include "xiaohu_widgets.hpp"
#include "replay/anim_refusal.hpp"
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <string>

namespace replay_editor::ui {

namespace {
enum : int { notKnown = 0, lookedFor = 1, inGame = 2, notInGame = 3 };

std::string clipName(const DirectorAnimClip& c) {
    if (!c.name.empty()) return c.name;
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", c.clip);
    return text;
}
} // namespace

void EditorUi::directorAnimPanel(const DirectorActorView& actor, const DirectorState& d, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto refusal = [&](std::uint32_t why) {
        const auto text = replay::director::anim_refusal_text(why);
        ImGui::PushStyleColor(ImGuiCol_Text, xh::bad);
        ImGui::TextWrapped("%s", t(text.key, text.text));
        ImGui::PopStyleColor();
    };
    const auto play = [&](std::uint32_t dict, std::uint32_t clip, const std::string& label, float length, bool loop) {
        Command cmd{Action::directorPlayAnim};
        cmd.actor = actor.id;
        cmd.director.name = label;
        cmd.director.animDict = dict;
        cmd.director.animClip = clip;
        cmd.director.animLoop = loop;
        cmd.director.animHold = directorAnimHold_;
        cmd.director.animRate = directorAnimRate_;
        api.submit(cmd);
        directorAnimLoop_ = loop;
        directorAnimLastDict_ = dict;
        directorAnimLastClip_ = clip;
        directorAnimLastLength_ = length;
        std::snprintf(directorAnimLabel_, sizeof(directorAnimLabel_), "%s", label.c_str());
    };

    xh::separator_text(t("director.anim_title", "Animation"));
    if (!d.hostSupportsAnims) {
        const auto text = replay::director::anim_refusal_text(XIAOHU_ANIM_UNSUPPORTED);
        xh::note(t(text.key, text.text));
        if (!actor.hasAnim) return;
    }
    if (d.hostListsAnims && !directorAnimAsked_) {
        directorAnimAsked_ = true;
        api.submit(Command{Action::directorBrowseAnims});
    }

    // The settings shown are those of the actor shown.
    if (directorAnimActor_ != actor.id) {
        directorAnimActor_ = actor.id;
        if (actor.hasAnim) {
            directorAnimLoop_ = actor.animLoop;
            directorAnimHold_ = actor.animHold;
            directorAnimRate_ = actor.animRate;
        }
    }

    // What runs now
    if (actor.hasAnim) {
        ImGui::TextUnformatted(actor.animLabel.empty() ? t("director.anim_title", "Animation") : actor.animLabel.c_str());
        ImGui::SameLine();
        if (!d.rehearsing) {
            ImGui::TextDisabled("%s", t("director.anim_waits", "plays once you rehearse"));
        } else if (actor.animState == XIAOHU_ANIM_REFUSED) {
            ImGui::NewLine();
            refusal(actor.animRefusal);
        } else if (actor.animState == XIAOHU_ANIM_PLAYING) {
            char text[32];
            std::snprintf(text, sizeof(text), "%.1f / %.1f s", actor.animPhase * actor.animLengthSeconds,
                          actor.animLengthSeconds);
            ImGui::ProgressBar(std::clamp(actor.animPhase, 0.f, 1.f), ImVec2(-1.f, 0.f), text);
        } else if (actor.animState == XIAOHU_ANIM_FINISHED) {
            ImGui::TextDisabled("%s", t("director.anim_done", "played to its end"));
        } else {
            ImGui::TextDisabled("%s", t("director.anim_loading", "loading..."));
        }
        if (xh::button(t("director.anim_again", "Play again")))
            play(actor.animDict, actor.animClip, actor.animLabel, actor.animLengthSeconds, directorAnimLoop_);
        xh::beside(t("director.anim_stop", "Stop animation"));
        if (xh::button(t("director.anim_stop", "Stop animation"))) {
            Command cmd{Action::directorStopAnim};
            cmd.actor = actor.id;
            api.submit(cmd);
        }
    }

    bool changed = xh::Toggle(t("director.anim_loop", "Repeat"), &directorAnimLoop_);
    xh::beside(xh::text_size(t("director.anim_hold", "Stay in the last picture")).x + ImGui::GetFontSize() * 2.6f);
    ImGui::BeginDisabled(directorAnimLoop_);
    changed |= xh::Toggle(t("director.anim_hold", "Stay in the last picture"), &directorAnimHold_);
    ImGui::EndDisabled();
    xh::SliderFloat(t("director.anim_speed", "Animation speed"), &directorAnimRate_, 0.05f, 4.f, "%.2fx",
                       ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    if (changed && actor.hasAnim)
        play(actor.animDict, actor.animClip, actor.animLabel, actor.animLengthSeconds, directorAnimLoop_);

    // Ready-made ones and the player's own: only what this game has can be pressed.
    std::size_t missing = 0, waiting = 0;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    bool first = true;
    for (std::size_t i = 0; i < d.animOptions.size(); ++i) {
        const auto& o = d.animOptions[i];
        if (o.availability == notInGame && !o.own) { ++missing; continue; }
        if (o.availability == lookedFor || o.availability == notKnown) ++waiting;
        const std::string label = o.textKey.empty() ? o.label : t(o.textKey.c_str(), o.label.c_str());
        const float width = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.f;
        if (!first && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width < right) ImGui::SameLine();
        first = false;
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(o.availability != inGame);
        if (xh::button(label.c_str())) play(o.dict, o.clip, label, o.lengthSeconds, o.loop);
        ImGui::EndDisabled();
        if (o.own && ImGui::BeginPopupContextItem("own")) {
            if (ImGui::MenuItem(t("director.anim_forget", "Take out of my list"))) {
                Command cmd{Action::directorForgetAnim};
                cmd.director.animDict = o.dict;
                cmd.director.animClip = o.clip;
                api.submit(cmd);
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (waiting && d.hostListsAnims)
        xh::note(t("director.anim_looking", "Looking which animations this game has..."));
    else if (missing)
        ImGui::TextDisabled("%s (%zu)", t("director.anim_missing", "Not in this game"), missing);

    // Everything the game has
    if (!d.hostListsAnims || !xh::TreeNode(t("director.anim_all", "All animations of the game"))) return;
    const auto open = [&](std::uint32_t group) {
        Command cmd{Action::directorBrowseAnims};
        cmd.director.animDict = group;
        api.submit(cmd);
    };
    const int groups = d.animGroups ? static_cast<int>(d.animGroups->size()) : 0;
    if (!groups) {
        xh::note(t("director.anim_looking", "Looking which animations this game has..."));
        ImGui::TreePop();
        return;
    }
    directorAnimGroup_ = std::clamp(directorAnimGroup_, 1, groups);
    if (xh::InputInt(t("director.anim_group", "Group"), &directorAnimGroup_)) {
        directorAnimGroup_ = std::clamp(directorAnimGroup_, 1, groups);
        open((*d.animGroups)[static_cast<std::size_t>(directorAnimGroup_ - 1)]);
    }
    ImGui::TextDisabled("/ %d", groups);
    const bool entered = xh::InputText(t("director.anim_name", "Name or number"), directorAnimSearch_,
                                          sizeof(directorAnimSearch_), ImGuiInputTextFlags_EnterReturnsTrue);
    if ((xh::button(t("director.anim_open", "Open")) || entered) && directorAnimSearch_[0]) {
        Command cmd{Action::directorBrowseAnims};
        cmd.text = directorAnimSearch_;
        api.submit(cmd);
    }

    if (d.animBrowseGroup) {
        if (d.animBrowseLoading) {
            ImGui::TextDisabled("%s", t("director.anim_loading", "loading..."));
        } else if (d.animBrowseRefusal) {
            refusal(d.animBrowseRefusal);
        } else if (d.animBrowseClips) {
            const auto& clips = *d.animBrowseClips;
            ImGui::BeginChild("anim_clips", ImVec2(0.f, ImGui::GetTextLineHeightWithSpacing() * 8.f), ImGuiChildFlags_Borders);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(clips.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const auto& c = clips[static_cast<std::size_t>(i)];
                    const std::string name = clipName(c);
                    char row[128];
                    std::snprintf(row, sizeof(row), "%s   %.1f s##%d", name.c_str(), c.lengthSeconds, i);
                    const bool on = actor.hasAnim && actor.animDict == d.animBrowseGroup && actor.animClip == c.clip;
                    if (ImGui::Selectable(row, on))
                        play(d.animBrowseGroup, c.clip, name, c.lengthSeconds, directorAnimLoop_);
                }
            }
            ImGui::EndChild();
        }
    }
    if (directorAnimLastClip_) {
        xh::InputText(t("director.anim_my_name", "My name for it"), directorAnimLabel_, sizeof(directorAnimLabel_));
        if (xh::button(t("director.anim_keep", "Keep in my list"))) {
            Command cmd{Action::directorKeepAnim};
            cmd.director.name = directorAnimLabel_;
            cmd.director.animDict = directorAnimLastDict_;
            cmd.director.animClip = directorAnimLastClip_;
            cmd.director.animLengthSeconds = directorAnimLastLength_;
            cmd.director.animLoop = directorAnimLoop_;
            api.submit(cmd);
        }
    }
    ImGui::TreePop();
}

} // namespace replay_editor::ui
