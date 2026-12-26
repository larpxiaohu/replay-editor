// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Time of day and weather of the open clip. Included by editor_ui.cpp only.
#include "xiaohu_widgets.hpp"
#include "replay/clip_world.hpp"
#include "replay_editor/editor_ui.hpp"
#include <algorithm>
#include <cstdio>
#include <string>

namespace replay_editor::ui {
inline std::string weatherLabel(std::uint32_t hash, const Services& api) {
    if (!hash) return api.label("env.recorded", "Recorded");
    if (const auto* known = replay::tracks::weather_name(hash)) return api.label(known->key, known->label);
    char number[16];
    std::snprintf(number, sizeof(number), "0x%08X", hash);
    return number;
}
inline void clipWorldPanel(const Snapshot& s, Services& api) {
    if (!s.clipHasSceneTrack) return;
    ImGui::PushID("clip_world");
    if (xh::CollapsingHeader(api.label("director.world", "Weather & Time of Day"))) {
        auto world = s.clipWorld;
        // One undo step for a whole drag. The value under the mouse is ours until it is let go.
        auto* memory = ImGui::GetStateStorage();
        const auto dragged = ImGui::GetID("##dragged");
        bool changed = false, going = false;
        bool own = world.setTime;
        if (xh::Checkbox(api.label("env.time", "Time of day"), &own)) {
            world.setTime = own;
            changed = true;
        }
        ImGui::BeginDisabled(!own);
        const int before = memory->GetInt(dragged, -1);
        int minute = before >= 0 ? before : world.minute;
        char clock[16];
        std::snprintf(clock, sizeof(clock), "%02d:%02d", minute / 60, minute % 60);
        const bool moved = xh::SliderInt("##minute", &minute, 0, replay::format::day_minutes - 1, clock,
                                            ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
        if (moved) {
            world.minute = minute;
            going = before >= 0;
            changed = true;
        }
        memory->SetInt(dragged, ImGui::IsItemActive() && (moved || before >= 0) ? minute : -1);
        const struct { const char* key; const char* text; int minute; } times[] = {
            {"director.time_dawn", "Dawn (06:00)", 6 * 60}, {"director.time_noon", "Noon (12:00)", 12 * 60},
            {"director.time_sunset", "Sunset (18:30)", 18 * 60 + 30}, {"director.time_night", "Night (23:00)", 23 * 60}};
        for (const auto& time : times) {
            if (&time != times) xh::beside(api.label(time.key, time.text));
            if (xh::small_button(api.label(time.key, time.text))) {
                world.minute = time.minute;
                changed = true;
            }
        }
        ImGui::EndDisabled();
        if (xh::BeginCombo(api.label("gallery.detail.weather", "Weather"), weatherLabel(world.weather, api).c_str())) {
            const auto entry = [&](std::uint32_t hash) {
                ImGui::PushID(static_cast<int>(hash));
                if (ImGui::Selectable(weatherLabel(hash, api).c_str(), hash == world.weather)) {
                    world.weather = hash;
                    changed = true;
                }
                ImGui::PopID();
            };
            entry(0);
            for (const auto hash : s.hostWeathers) if (hash) entry(hash);
            if (world.weather && std::find(s.hostWeathers.begin(), s.hostWeathers.end(), world.weather) == s.hostWeathers.end())
                entry(world.weather);
            ImGui::EndCombo();
        }
        ImGui::TextWrapped("%s", api.label("world.note",
            "Seen in 3D Replay and in its films. The game gets its own time and weather back afterwards."));
        if (changed && world != s.clipWorld) {
            Command cmd{Action::setClipWorld, s.activeClip};
            cmd.world = world;
            cmd.value = going ? 1 : 0;
            cmd.project = s.activeProject;
            cmd.segment = s.activeSegment;
            api.submit(cmd);
        }
    }
    ImGui::PopID();
}
}
