// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"
#include "xiaohu_widgets.hpp"
#include <imgui.h>
#include <algorithm>
#include <stdexcept>

namespace replay_editor::ui {
void EditorUi::audioPanel(const Snapshot& s, Services& api) {
    auto label = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    ImGui::PushID(std::to_string(s.activeProject).c_str());
    auto title = label("audio.project_mix","Project audio");
    if (xh::button(title)) {
        audioDraft_ = s.projectAudio;
        audioError_.clear();
        musicFile_[0] = 0;
        ambienceFile_[0] = 0;
        effectFile_[0] = 0;
        ImGui::OpenPopup(title);
    }
    if (ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::BeginChild("mix",ImVec2(std::min(ImGui::GetFontSize()*32, ImGui::GetMainViewport()->WorkSize.x*.85f), std::min(ImGui::GetFontSize()*30, ImGui::GetMainViewport()->WorkSize.y*.7f)),ImGuiChildFlags_NavFlattened);
        auto field = [](const char* name, std::uint32_t& n, std::uint32_t step = 5, std::uint32_t fast = 50) {
            xh::InputScalar(name,ImGuiDataType_U32,&n,&step,&fast);
        };
        auto laneControls = [&](const char* id, replay::format::AudioLane& lane) {
            ImGui::PushID(id);
            field(label("audio.gain","Volume (%)"),lane.gain_percent);
            xh::Toggle(label("audio.mute","Mute"),&lane.mute);
            ImGui::SameLine();
            xh::Toggle(label("audio.solo","Solo"),&lane.solo);
            field(label("audio.fade_in","Fade in (ms)"),lane.fade_in_ms);
            field(label("audio.fade_out","Fade out (ms)"),lane.fade_out_ms);
            field(label("audio.duck_game","Duck game mix (%)"),lane.duck_game_percent);
            ImGui::PopID();
        };

        ImGui::TextUnformatted(label("audio.game_curve","Game volume curve"));
        auto& keys = audioDraft_.game_gain;
        ImGui::PushID("curve");
        for (size_t i = 0; i < keys.size(); ++i) {
            ImGui::PushID(int(i));
            field(label("audio.time","Timeline position (ms)"),keys[i].time_ms);
            field(label("audio.gain","Volume (%)"),keys[i].gain_percent);
            bool remove = xh::button(label("keys.remove","Remove"));
            ImGui::PopID();
            if (remove) { keys.erase(keys.begin()+i); break; }
        }
        ImGui::PopID();
        if (keys.size() < 64 && xh::button(label("audio.add_key","Add volume key")))
            keys.push_back({keys.empty() ? 0u : std::min(keys.back().time_ms,1799000u)+1000u,100});
        ImGui::Separator();
        xh::Checkbox(label("audio.duck","Duck music during loud game audio"),&audioDraft_.duck_music);

        if (xh::CollapsingHeader(label("audio.score_lane","Score lane"), ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::PushID("score_lane");
            laneControls("controls", audioDraft_.score_lane);
            auto& tracks = audioDraft_.music;
            for (size_t i = 0; i < tracks.size(); ++i) {
                ImGui::PushID(int(i));
                auto& t = tracks[i];
                ImGui::TextWrapped("%s",t.file.c_str());
                field(label("audio.time","Timeline position (ms)"),t.start_ms);
                field(label("audio.source_in","Source offset (ms)"),t.source_ms);
                field(label("audio.duration","Duration (ms)"),t.duration_ms);
                field(label("audio.fade_in","Fade in (ms)"),t.fade_in_ms);
                field(label("audio.fade_out","Fade out (ms)"),t.fade_out_ms);
                field(label("audio.gain","Volume (%)"),t.gain_percent);
                bool remove = xh::button(label("keys.remove","Remove"));
                ImGui::PopID();
                if (remove) { tracks.erase(tracks.begin()+i); break; }
            }
            if (tracks.size() < 16) {
                xh::InputText(label("audio.file","Local music file"),musicFile_,sizeof musicFile_);
                if (musicFile_[0] && xh::button(label("audio.add_music","Add music"))) {
                    tracks.push_back({musicFile_,0,0,10000,0,0,100});
                    musicFile_[0] = 0;
                }
            }
            ImGui::PopID();
        }

        if (xh::CollapsingHeader(label("audio.ambience_lane","Ambience lane"))) {
            ImGui::PushID("ambience_lane");
            laneControls("controls", audioDraft_.ambience_lane);
            auto& beds = audioDraft_.ambience;
            for (size_t i = 0; i < beds.size(); ++i) {
                ImGui::PushID(int(i));
                auto& a = beds[i];
                ImGui::TextWrapped("%s",a.file.c_str());
                field(label("audio.time","Timeline position (ms)"),a.start_ms);
                field(label("audio.duration","Duration (ms)"),a.duration_ms);
                field(label("audio.loop_start","Loop start (ms)"),a.loop_start_ms);
                field(label("audio.loop_end","Loop end (ms, 0=file end)"),a.loop_end_ms);
                field(label("audio.crossfade","Loop crossfade (ms)"),a.crossfade_ms);
                field(label("audio.fade_in","Fade in (ms)"),a.fade_in_ms);
                field(label("audio.fade_out","Fade out (ms)"),a.fade_out_ms);
                field(label("audio.gain","Volume (%)"),a.gain_percent);
                bool remove = xh::button(label("keys.remove","Remove"));
                ImGui::PopID();
                if (remove) { beds.erase(beds.begin()+i); break; }
            }
            if (beds.size() < 16) {
                xh::InputText(label("audio.ambience_file","Local ambience file"),ambienceFile_,sizeof ambienceFile_);
                if (ambienceFile_[0] && xh::button(label("audio.add_ambience","Add ambience"))) {
                    beds.push_back({ambienceFile_,0,10000,0,0,100,0,0,100});
                    ambienceFile_[0] = 0;
                }
            }
            ImGui::PopID();
        }

        if (xh::CollapsingHeader(label("audio.effects_lane","Effects lane"))) {
            ImGui::PushID("effects_lane");
            laneControls("controls", audioDraft_.effects_lane);
            auto& effects = audioDraft_.effects;
            for (size_t i = 0; i < effects.size(); ++i) {
                ImGui::PushID(int(i));
                auto& e = effects[i];
                ImGui::TextWrapped("%s",e.file.c_str());
                field(label("audio.time","Timeline position (ms)"),e.start_ms);
                field(label("audio.source_in","Source offset (ms)"),e.source_ms);
                field(label("audio.duration","Duration (ms)"),e.duration_ms);
                field(label("audio.fade_in","Fade in (ms)"),e.fade_in_ms);
                field(label("audio.fade_out","Fade out (ms)"),e.fade_out_ms);
                field(label("audio.gain","Volume (%)"),e.gain_percent);
                bool remove = xh::button(label("keys.remove","Remove"));
                ImGui::PopID();
                if (remove) { effects.erase(effects.begin()+i); break; }
            }
            if (effects.size() < 64) {
                xh::InputText(label("audio.effect_file","Local effect file"),effectFile_,sizeof effectFile_);
                if (effectFile_[0] && xh::button(label("audio.add_effect","Add effect"))) {
                    effects.push_back({effectFile_,0,0,0,0,0,100});
                    effectFile_[0] = 0;
                }
            }
            ImGui::PopID();
        }

        ImGui::EndChild();
        if (!audioError_.empty()) ImGui::TextWrapped("%s",audioError_.c_str());
        if (xh::primary(label("audio.apply","Apply mix"))) {
            try {
                replay::format::validate_audio_mix(audioDraft_);
                Command cmd{Action::setProjectAudio};
                cmd.project = s.activeProject;
                cmd.projectAudio = audioDraft_;
                api.submit(cmd);
                ImGui::CloseCurrentPopup();
            } catch (const std::invalid_argument& e) { audioError_ = e.what(); }
        }
        ImGui::SameLine();
        const bool cancel = xh::button(label("audio.cancel","Cancel"));
        const bool padBack = !ImGui::IsAnyItemActive() &&
            (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
             ImGui::IsKeyPressed(ImGuiKey_Escape, false));
        if (cancel || padBack) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}
}
