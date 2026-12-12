// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"
#include <imgui.h>
#include <algorithm>
#include <stdexcept>

namespace replay_editor::ui {
void EditorUi::audioPanel(const Snapshot& s, Services& api) {
    auto label = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    ImGui::PushID(std::to_string(s.activeProject).c_str());
    auto title = label("audio.project_mix","Project audio");
    if (ImGui::Button(title)) {
        audioDraft_ = s.projectAudio;
        audioError_.clear();
        musicFile_[0] = 0;
        ImGui::OpenPopup(title);
    }
    if (ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::BeginChild("mix",ImVec2(470,320));
        ImGui::TextUnformatted(label("audio.game_curve","Game volume curve"));
        auto field = [](const char* name, std::uint32_t& n) {
            ImGui::InputScalar(name,ImGuiDataType_U32,&n);
        };
        auto& keys = audioDraft_.game_gain;
        ImGui::PushID("curve");
        for (size_t i = 0; i < keys.size(); ++i) {
            ImGui::PushID(int(i));
            field(label("audio.time","Timeline position (ms)"),keys[i].time_ms);
            field(label("audio.gain","Volume (%)"),keys[i].gain_percent);
            bool remove = ImGui::Button(label("keys.remove","Remove"));
            ImGui::PopID();
            if (remove) { keys.erase(keys.begin()+i); break; }
        }
        ImGui::PopID();
        if (keys.size() < 64 && ImGui::Button(label("audio.add_key","Add volume key")))
            keys.push_back({keys.empty() ? 0u : std::min(keys.back().time_ms,1799000u)+1000u,100});
        ImGui::Separator();
        ImGui::Checkbox(label("audio.duck","Duck music during loud game audio"),&audioDraft_.duck_music);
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
            bool remove = ImGui::Button(label("keys.remove","Remove"));
            ImGui::PopID();
            if (remove) { tracks.erase(tracks.begin()+i); break; }
        }
        if (tracks.size() < 16) {
            ImGui::InputText(label("audio.file","Local music file"),musicFile_,sizeof musicFile_);
            if (musicFile_[0] && ImGui::Button(label("audio.add_music","Add music"))) {
                tracks.push_back({musicFile_,0,0,10000,0,0,100});
                musicFile_[0] = 0;
            }
        }
        ImGui::EndChild();
        if (!audioError_.empty()) ImGui::TextWrapped("%s",audioError_.c_str());
        if (ImGui::Button(label("audio.apply","Apply mix"))) {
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
        if (ImGui::Button(label("audio.cancel","Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}
}
