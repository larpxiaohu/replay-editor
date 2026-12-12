// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"
#include <imgui_internal.h>
#include <cassert>
#include <map>
#include <set>
#include <string_view>

using namespace replay_editor::ui;

namespace {
std::map<std::string, ImGuiID> widgets;
std::vector<ImGuiID> rows;
struct Sink : Services {
    std::vector<Command> commands;
    mutable std::set<std::string> labels;
    void submit(const Command& c) override { commands.push_back(c); }
    const char* label(const char* key, const char* fallback) const override {
        labels.insert(key);
        return fallback;
    }
};
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    if (!label) return;
    widgets[label] = id;
    if (std::string_view(label) == "##clip") rows.push_back(id);
}
void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID, const ImRect&, const ImGuiLastItemData*) {}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return ""; }

int main() {
    auto* ctx = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1200, 1000};
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    ctx->TestEngineHookItems = true;
    Snapshot snapshot;
    snapshot.clips = {{11, "Zebra", 3}, {22, "apple##raw", 1}, {33, "Bear", 9}};
    EditorUi editor;
    Sink sink;
    bool recording = false, saved = false;
    auto frame = [&] {
        widgets.clear();
        rows.clear();
        sink.labels.clear();
        ImGui::NewFrame();
        editor.draw(snapshot, sink);
        editor.drawCaptureHud(recording, saved, sink);
        ImGui::Render();
        assert(ImGui::GetDrawData()->Valid);
    };
    auto activate = [&](const char* label) {
        ImGui::ActivateItemByID(widgets.at(label));
        frame();
        frame();
    };
    frame(); frame();
    assert(sink.labels.count("ui.hotkey_hint") && !sink.labels.count("notice.rec"));
    recording = saved = true;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    frame(); frame();
    assert(sink.labels.count("notice.rec") && sink.labels.count("notice.clip_saved"));
    assert(sink.labels.count("keys.select") && sink.labels.count("ui.back"));
    auto* hud = ImGui::FindWindowByName("##capture_status");
    assert(hud && (hud->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs);
    recording = saved = false;
    activate("Recorded Clips");
    const auto original = rows;
    assert(original.size() == 3);
    auto* win = ImGui::FindWindowByName("Replay Editor###victory_replay_editor");
    auto openSort = [&] {
        ImGui::ActivateItemByID(win->GetID("Sort by"));
        frame(); frame();
    };
    openSort(); activate("Name (A-Z)");
    assert((rows == std::vector<ImGuiID>{original[1], original[2], original[0]}));
    openSort(); activate("Longest first");
    assert((rows == std::vector<ImGuiID>{original[2], original[0], original[1]}));
    ImGui::ActivateItemByID(win->GetID("Filter by name"));
    frame(); frame();
    io.AddInputCharactersUTF8("APPLE"); frame();
    assert(rows.size() == 1 && rows.front() == original[1]);
    io.AddKeyEvent(ImGuiKey_Enter, true); frame();
    io.AddKeyEvent(ImGuiKey_Enter, false); frame();
    activate("Archive clip");
    assert(sink.commands.empty() && widgets.count("Cancel"));
    activate("Cancel");
    assert(sink.commands.empty());
    activate("Archive clip"); activate("Archive clip");
    assert(sink.commands.size() == 1 && sink.commands.back().action == Action::archiveClip &&
           sink.commands.back().clip == 22);
    snapshot.activeProject = 42;
    snapshot.segments = {{15,11,"Zebra",0,3}};
    frame(); frame();
    activate("##segment"); activate("Remove");
    assert(sink.commands.size() == 1);
    activate("Cancel"); activate("Remove"); activate("Remove");
    assert(sink.commands.size() == 2 && sink.commands.back().action == Action::removeSegment &&
           sink.commands.back().project == 42 && sink.commands.back().segment == 15);
    snapshot.activeClip = 11;
    snapshot.markers = {{73, 1.0}};
    frame(); frame();
    ImGui::ActivateItemByID(win->GetID("Markers"));
    frame(); frame(); activate("00:01.000");
    assert(sink.commands.back().action == Action::seek);
    activate("Delete");
    assert(sink.commands.back().action == Action::seek);
    activate("Cancel");
    activate("Delete"); activate("Delete");
    assert(sink.commands.back().action == Action::removeMarker && sink.commands.back().marker == 73 &&
           sink.commands.back().clip == 11);
    snapshot.markers.front().boundary = true;
    frame();
    assert(!widgets.count("Delete"));
    ImGui::DestroyContext();
}
