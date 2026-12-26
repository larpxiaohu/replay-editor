// SPDX-License-Identifier: GPL-3.0-only
// The prop part of the Director page: the shelf to take props from, and what can be done with
// the one that is selected.
#include "replay/props.hpp"
#include "replay_editor/editor_ui.hpp"
#include "xiaohu_widgets.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>
#include <imgui.h>

namespace replay_editor::ui {
namespace props = replay::props;

namespace {
bool contains_ignoring_case(const std::string& text, const char* part) {
    if (!part || !*part) return true;
    const std::string needle(part);
    const auto same = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    };
    return std::search(text.begin(), text.end(), needle.begin(), needle.end(), same) != text.end();
}
} // namespace

void EditorUi::directorPropShelf(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto& d = s.director;
    if (!xh::CollapsingHeader(t("props.title", "Props"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    if (d.hostSupportsStaging && !d.hostSupportsProps) {
        ImGui::TextWrapped("%s", t("props.host_too_old",
            "This version of the game layer cannot place props yet. Update it to use them."));
    }

    // Names first (known by sight), then what stands around you or was recorded.
    struct Row { std::size_t index; std::string label; bool known; };
    std::vector<Row> rows;
    for (std::size_t i = 0; i < d.castCatalog.size(); ++i) {
        const auto& item = d.castCatalog[i];
        if (item.kind != props::kind_prop || item.validation == 3) continue; // 3 = not in this game
        const auto* known = props::find_known(item.modelHash);
        std::string label = known ? t(known->key, known->english) : item.label;
        if (contains_ignoring_case(label, directorPropFilter_))
            rows.push_back({i, std::move(label), known != nullptr});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.known > b.known; });

    xh::InputText(t("props.filter", "Search"), directorPropFilter_, sizeof(directorPropFilter_));
    if (rows.empty()) {
        xh::note(t("props.none", "No prop with this name. Look at one in the street and take it."));
    } else {
        directorSelectedProp_ = std::clamp(directorSelectedProp_, 0, static_cast<int>(rows.size()) - 1);
        const auto& chosen = rows[static_cast<std::size_t>(directorSelectedProp_)];
        if (xh::BeginCombo(t("props.list", "Prop"), chosen.label.c_str())) {
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const std::string text = rows[i].label + "##prop_" + std::to_string(rows[i].index);
                if (ImGui::Selectable(text.c_str(), static_cast<int>(i) == directorSelectedProp_))
                    directorSelectedProp_ = static_cast<int>(i);
            }
            ImGui::EndCombo();
        }
        if (xh::button(t("props.place", "Place in front of the camera"))) {
            Command cmd{Action::directorAddActor};
            cmd.director.kind = props::kind_prop;
            cmd.director.modelHash = d.castCatalog[chosen.index].modelHash;
            cmd.director.name = chosen.label;
            cmd.director.onGround = directorPropOnGround_;
            api.submit(cmd);
        }
        xh::beside(t("props.take_seen", "Take the one I look at"));
    }
    if (xh::button(t("props.take_seen", "Take the one I look at"))) {
        Command cmd{Action::directorPickProp};
        cmd.director.onGround = directorPropOnGround_;
        api.submit(cmd);
    }
    xh::Checkbox(t("props.on_ground", "Set it down on the ground"), &directorPropOnGround_);
}

bool EditorUi::directorPropInspector(const Snapshot& s, Services& api, DirectorActorView& edit) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto& d = s.director;
    bool changed = false;
    const bool held = edit.parentActorId != 0;

    ImGui::BeginDisabled(held);
    changed |= xh::SliderFloat(t("props.pitch", "Tilt forward / back"), &edit.pitchDegrees, -89.f, 89.f,
                                  "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
    changed |= xh::SliderFloat(t("props.roll", "Tilt left / right"), &edit.rollDegrees, -180.f, 180.f,
                                  "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
    for (const float step : {-0.25f, -0.05f, 0.05f, 0.25f}) {
        char text[48];
        std::snprintf(text, sizeof(text), "%s %+.2f m", step < 0 ? t("props.lower", "Lower") : t("props.raise", "Raise"),
                      static_cast<double>(step));
        if (xh::button(text)) {
            edit.position[2] += step;
            changed = true;
        }
        if (step < 0.2f) xh::beside(text);
    }
    ImGui::EndDisabled();

    ImGui::BeginDisabled(held || !d.rehearsing || edit.puppetStatus != 1 || d.snapping);
    if (xh::button(t("props.snap", "Set on the ground"))) {
        Command cmd{Action::directorSnapProp};
        cmd.actor = edit.id;
        api.submit(cmd);
    }
    ImGui::EndDisabled();
    if (!d.rehearsing) {
        xh::beside(t("props.snap_needs_rehearsal", "only while rehearsing"));
        ImGui::TextDisabled("%s", t("props.snap_needs_rehearsal", "only while rehearsing"));
    }

    // Who holds it
    std::string holder = t("props.held_by_nobody", "Nobody");
    for (const auto& a : d.actors)
        if (held && a.id == edit.parentActorId) holder = a.name;
    if (xh::BeginCombo(t("props.held_by", "Held by"), holder.c_str())) {
        if (ImGui::Selectable(t("props.held_by_nobody", "Nobody"), !held) && held) {
            edit.parentActorId = 0;
            edit.seatOrSlot = -3;
            changed = true;
        }
        for (const auto& a : d.actors) {
            if (a.kind != 1) continue;
            const std::string text = a.name + "##holder_" + std::to_string(a.id);
            if (ImGui::Selectable(text.c_str(), a.id == edit.parentActorId) && a.id != edit.parentActorId) {
                edit.parentActorId = a.id;
                if (!props::valid_attach_slot(edit.seatOrSlot))
                    edit.seatOrSlot = static_cast<std::int32_t>(props::AttachSlot::right_hand);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    if (edit.parentActorId != 0) {
        const auto now = props::attach_slot_label(static_cast<props::AttachSlot>(edit.seatOrSlot));
        if (xh::BeginCombo(t("props.slot", "Where"), t(now.key, now.english))) {
            for (const auto slot : props::attach_slots) {
                const auto label = props::attach_slot_label(slot);
                const bool same = static_cast<std::int32_t>(slot) == edit.seatOrSlot;
                if (ImGui::Selectable(t(label.key, label.english), same) && !same) {
                    edit.seatOrSlot = static_cast<std::int32_t>(slot);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        changed |= xh::DragFloat3(t("props.grip", "Shift in the hand (m)"), edit.attachOffset.data(),
                                     0.005f, -5.f, 5.f, "%.3f");
        changed |= xh::DragFloat3(t("props.grip_turn", "Turn in the hand (deg)"), edit.attachDegrees.data(),
                                     1.f, -180.f, 180.f, "%.0f");
    }
    if (edit.puppetStatus < 0 && !edit.statusDetail.empty())
        ImGui::TextWrapped("%s: %s", t("props.not_placed", "The game did not place it"), edit.statusDetail.c_str());
    return changed;
}

} // namespace replay_editor::ui
