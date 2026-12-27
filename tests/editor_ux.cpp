// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"
#include "overlay/overlay.h"
#include "ui/xiaohu_widgets.hpp"
#include <imgui_internal.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

using namespace replay_editor::ui;

namespace {
std::map<std::string, ImGuiID> widgets;
std::vector<ImGuiID> rows, movieRows, segmentRows;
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
    if (std::string_view(label) == "##movie") movieRows.push_back(id);
    if (std::string_view(label) == "##segment") segmentRows.push_back(id);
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
    bool recording = false, saved = false, stillSaved = false;
    auto frame = [&] {
        widgets.clear();
        rows.clear();
        movieRows.clear();
        segmentRows.clear();
        sink.labels.clear();
        ImGui::NewFrame();
        editor.draw(snapshot, sink);
        editor.drawCaptureHud(recording, saved, sink, stillSaved);
        ImGui::Render();
        assert(ImGui::GetDrawData()->Valid);
    };
    auto activate = [&](const char* label) {
        auto it = widgets.find(label);
        // What is scrolled out reports no label. Look for it down the page, as a player would.
        auto* page = ImGui::FindWindowByName("Replay Editor###victory_replay_editor");
        for (float y = 0; it == widgets.end() && page && y <= page->ScrollMax.y + 200; y += 200) {
            ImGui::SetScrollY(page, y);
            frame(); frame();
            it = widgets.find(label);
        }
        if (it == widgets.end()) {
            std::fprintf(stderr, "Missing widget: %s\n", label);
            assert(false);
        }
        ImGui::ActivateItemByID(it->second);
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
    // The film played or dragged into this part: its page stays. Edit clip leads to the clip's own.
    snapshot.markers = {{73, 1.0}};
    snapshot.activeClip = 11;
    snapshot.activeSegment = 15;
    frame(); frame();
    assert(widgets.count("Edit clip") && !sink.labels.count("edit.markers"));
    snapshot.activeClip = snapshot.activeSegment = 0;
    frame(); frame();
    activate("Edit clip");
    assert(sink.commands.back().action == Action::openSegment && sink.commands.back().segment == 15);
    snapshot.activeClip = 11;
    snapshot.activeSegment = 15;
    frame(); frame();
    ImGui::ActivateItemByID(win->GetID("Camera keys"));
    frame(); frame(); activate("00:01.000");
    assert(sink.commands.back().action == Action::seek);
    activate("Delete"); // no question: Undo brings it back
    assert(!widgets.count("Cancel"));
    assert(sink.commands.back().action == Action::removeMarker && sink.commands.back().marker == 73 &&
           sink.commands.back().clip == 11);
    snapshot.markers.front().boundary = true;
    frame();
    assert(!widgets.count("Delete"));

    // Verify Save still button and stillSaved toast HUD.
    activate("Save still");
    assert(sink.commands.back().action == Action::saveStill && sink.commands.back().clip == 11);
    stillSaved = true;
    frame();
    assert(sink.labels.count("notice.still_saved"));
    stillSaved = false;

    // Verify Finished Movies browser page: listing, sorting, open folder, unplayable notice, delete confirmation.
    FinishedMovie m1, m2;
    m1.id = 201; m1.name = "Zebra.mkv"; m1.date = "2026-12-15 10:00"; m1.durationSeconds = 2.0; m1.bytes = 5000; m1.playable = false; m1.unplayableReason = "No decoder";
    m2.id = 202; m2.name = "AlphaSeq"; m2.date = "2026-12-15 09:00"; m2.durationSeconds = 6.0; m2.bytes = 12000; m2.isPngSequence = true; m2.frameCount = 360; m2.playable = true;
    snapshot.movies = {m1, m2};
    activate("Home");
    activate("Finished Movies");
    assert(sink.commands.back().action == Action::refreshMovies);
    assert(movieRows.size() == 2);
    assert(sink.labels.count("movies.preview_unavailable"));
    const auto origMovies = movieRows;
    ImGui::ActivateItemByID(win->GetID("Sort by"));
    frame(); frame();
    activate("Name (A-Z)");
    assert((movieRows == std::vector<ImGuiID>{origMovies[1], origMovies[0]}));
    ImGui::ActivateItemByID(win->GetID("Sort by"));
    frame(); frame();
    activate("Largest first");
    assert((movieRows == std::vector<ImGuiID>{origMovies[1], origMovies[0]}));
    activate("Open export folder");
    assert(sink.commands.back().action == Action::openExportsFolder);
    const size_t beforeDelete = sink.commands.size();
    activate("Delete");
    assert(sink.commands.size() == beforeDelete && widgets.count("Cancel"));
    activate("Cancel");
    assert(sink.commands.size() == beforeDelete);
    activate("Delete");
    activate("Delete");
    assert(sink.commands.size() == beforeDelete + 1 && sink.commands.back().action == Action::deleteMovie);

    // Verify 3D Replay editing UI: actor list select/focus/pick target, puppet failure state, DoF auto-focus,
    // and mixed-project segment mode toggle.
    snapshot.activeProject = 77;
    snapshot.activeClip = snapshot.activeSegment = 0;
    snapshot.hostHasSceneReplay = true;
    snapshot.clips = {{11, "SceneClip.vclip", 4.0, 0, false, {}, true, 100.f, true},
                      {22, "PicOnly.vclip", 2.0, 0, false, {}, true, 100.f, false}};
    snapshot.segments = {{15, 11, "SceneClip.vclip", 0.0, 4.0, false, true},
                         {16, 22, "PicOnly.vclip", 0.0, 2.0, false, false}};
    frame(); frame();
    assert(sink.labels.count("segment.badge_picture"));
    assert(segmentRows.size() == 2);
    ImGui::ActivateItemByID(segmentRows[0]);
    frame(); frame();
    activate("Use 3D Replay");
    assert(sink.commands.back().action == Action::setSegmentMode &&
           sink.commands.back().segment == 15 && sink.commands.back().value == 1.0);

    // Open 3D clip, enter active 3D Replay with actors + partial puppet failure notice + selected marker.
    activate("Edit clip");
    assert(sink.commands.back().action == Action::openSegment && sink.commands.back().segment == 15);
    snapshot.activeClip = 11;
    snapshot.activeSegment = 15;
    snapshot.clipHasSceneTrack = true;
    snapshot.sceneReplayActive = true;
    snapshot.scenePuppetsTotal = 3;
    snapshot.scenePuppetsReady = 2;
    snapshot.scenePuppetsFailed = 1;
    snapshot.sceneActors = {
        {101, 0x101010, 1, true, 0.0, 4.0, 40, true, std::array<double,3>{0,0,0}, {}, "Player (0x101010)"},
        {202, 0x202020, 2, false, 0.5, 3.5, 30, true, std::array<double,3>{5,0,0}, {}, "Vehicle #202 (0x202020)"}
    };
    snapshot.selectedActor = 202;
    snapshot.markers = {{88, 1.0}};
    frame(); frame();
    assert(sink.labels.count("scene.puppets_failed_partial"));
    assert(sink.labels.count("actor.panel_title"));
    activate("Focus Actor");
    assert(sink.commands.back().action == Action::focusActor && sink.commands.back().actor == 202);
    activate("Target Look At");
    assert(sink.commands.back().action == Action::addMarker &&
           sink.commands.back().settings.camera == Camera::lookAt &&
           sink.commands.back().settings.lookAt.entity == 202 &&
           sink.commands.back().settings.focusMeters == 0.0f);

    // A camera move is one click once somebody is picked. It arrives as one edit, then the playhead goes there.
    activate("Drone fly-by");
    assert(sink.commands.back().action == Action::seek);
    auto placed = sink.commands[sink.commands.size()-2];
    assert(placed.action == Action::setMarkers && placed.clip == 11 && placed.segment == 15);
    assert(placed.markers.size() == 3 && placed.markers.front().seconds == 0. && placed.markers.back().seconds == 4.);
    for (const auto& m : placed.markers)
        assert(m.film && m.attach.entity == 202 && m.lookAt.entity == 202 && m.focusMeters == 0.f);
    // Its keys show their film settings. Options of the whole move reach every key.
    snapshot.markers = placed.markers;
    for (std::size_t i = 0; i < snapshot.markers.size(); ++i) snapshot.markers[i].id = 301+i;
    // A list below the window's edge closes again at once, so bring it into view as a player would.
    frame(); frame();
    for (int i = 0; i < 40 && !widgets.count("00:00.000"); ++i) {
        ImGui::SetScrollY(win, i*100.f);
        frame(); frame();
        ImGui::ActivateItemByID(win->GetID("Camera keys"));
        frame(); frame();
    }
    assert(widgets.count("00:00.000"));
    snapshot.playheadSeconds = 0;
    activate("00:00.000");
    activate("Even speed");
    assert(sink.commands.back().action == Action::setMarkers && sink.commands.back().markers.size() == 3);
    for (const auto& m : sink.commands.back().markers) assert(m.id && m.film->constantSpeed);
    activate("Automatic pace");
    assert(sink.commands.back().action == Action::changeMarker && sink.commands.back().marker == 301 &&
           sink.commands.back().settings.film->slow == 1.f);
    activate("Draw the camera's path");
    assert(sink.commands.back().action == Action::toggleCameraPath && sink.commands.back().value < 0);
    snapshot.markers = {{88, 1.0}};
    // A clip shorter than the move, with a length that a float cannot hold.
    snapshot.clips.front().durationSeconds = snapshot.trimEndSeconds = 3200*.001;
    frame(); frame();
    activate("Push in");
    placed = sink.commands[sink.commands.size()-2];
    assert(placed.action == Action::setMarkers && placed.markers.back().seconds == 3200*.001);
    snapshot.clips.front().durationSeconds = 4;
    snapshot.trimEndSeconds = -1;
    frame(); frame();

    // Verify Director staging UI: open Director Mode, cast actor, place at camera, capture pose,
    // save/load scene, rehearse, action, cut, and teardown.
    activate("Home");
    snapshot.canRecord = true;
    snapshot.director.hostSupportsStaging = true;
    snapshot.director.hostSupportsPose = true;
    snapshot.director.hostSupportsAppearance = true;
    snapshot.director.hostSupportsTheatre = true;
    snapshot.director.sceneName = "Stage1";
    snapshot.director.savedScenes = {"Stage1"};
    snapshot.director.castCatalog = {
        {1, 0, true, 0, "Player (Clone)", "player", 2},
        {1, 0xAA0001ULL, false, 12, "Recorded Ped 0xAA0001", "recorded", 0}
    };
    snapshot.director.actors = {
        {1, "Player (Clone)", 1, 0, true, true, {0, 0, 0}, 0.f, 0.f, 0.f, 0, 0, 0, 0.f, false, 0, -3, {}, {}, false, "", 0, 1, 501, ""}
    };
    snapshot.director.selectedActor = 1;
    // The page is longer than the window; what is scrolled out reports no label.
    io.DisplaySize = {1200, 6000};
    frame();
    ImGui::SetWindowSize("Replay Editor###victory_replay_editor", {900, 5800});
    frame(); frame();
    activate("Director Mode");
    assert(sink.labels.count("director.title"));
    assert(sink.commands.back().action == Action::directorRefreshScenes);

    activate("Cast Actor");
    assert(sink.commands.back().action == Action::directorAddActor && sink.commands.back().director.clonePlayer);
    activate("Place at Free Camera");
    assert(sink.commands.back().action == Action::directorPlaceActorAtCamera && sink.commands.back().actor == 1);
    activate("Pose from Clip Frame");
    assert(sink.commands.back().action == Action::directorCaptureActorPose && sink.commands.back().actor == 1);
    activate("Save Scene");
    assert(sink.commands.back().action == Action::directorSaveScene && sink.commands.back().director.name == "Stage1");
    activate("Load Scene");
    assert(sink.commands.back().action == Action::directorLoadScene && sink.commands.back().director.name == "Stage1");
    activate("Rehearse");
    assert(sink.commands.back().action == Action::directorRehearse);

    snapshot.director.rehearsing = true;
    snapshot.director.leaseId = 55;
    frame(); frame();
    activate("Action! (Record)");
    assert(sink.commands.back().action == Action::directorAction);

    snapshot.director.actionRecording = true;
    frame(); frame();
    activate("Cut (Stop Recording)");
    assert(sink.commands.back().action == Action::directorCut);

    snapshot.director.actionRecording = false;
    frame(); frame();
    activate("Teardown");
    assert(sink.commands.back().action == Action::directorTeardown);
    io.DisplaySize = {1200, 1000};
    frame();

    // First use. The guide offers the next step, whatever page it is on.
    editor = EditorUi{};
    snapshot = Snapshot{};
    snapshot.guideVisible = snapshot.canRecord = true;
    frame(); frame();
    assert(sink.labels.count("guide.title") && sink.labels.count("guide.row.export"));
    activate("Start Recording");
    assert(sink.commands.back().action == Action::toggleRecording);
    snapshot.clips = {{11, "Clip-17000000000000000-1-0.vclip", 4.0, 0, false, {}, true, 100.f, true}, {10, "Old", 2}};
    frame(); frame();
    activate("Open the newest clip");
    assert(sink.commands.back().action == Action::openClip && sink.commands.back().clip == 11);
    snapshot.activeClip = 11;
    snapshot.clipHasSceneTrack = snapshot.hostHasSceneReplay = true;
    frame(); frame();
    auto* window = ImGui::FindWindowByName("Replay Editor###victory_replay_editor");
    ImGui::ActivateItemByID(ImHashStr("Fly the camera", 0, window->GetID("guide")));
    frame(); frame();
    assert(sink.commands.back().action == Action::flyCamera && sink.commands.back().clip == 11);
    Marker flown{};
    flown.camera = Camera::free;
    flown.id = 1;
    snapshot.markers = {flown};
    assert(guideStep(snapshot) == replay_editor::first_run::Step::enter && cameraKeyCount(snapshot) == 1);
    flown.id = 2; flown.seconds = 2;
    snapshot.markers.push_back(flown);
    frame(); frame();
    activate("Play my shot");
    assert(sink.commands.back().action == Action::scenePlayShot);
    activate("Play"); // the timeline's Play shows the shot, too, once there are keys
    assert(sink.commands.back().action == Action::scenePlayShot);
    snapshot.shotPlayed = true;
    frame(); frame();
    ImGui::ActivateItemByID(ImHashStr("Export video", 0, window->GetID("guide")));
    frame(); frame();
    assert(sink.commands.back().action == Action::exportClip && sink.commands.back().clip == 11);
    activate("Close the guide");
    assert(sink.commands.back().action == Action::toggleGuide);
    snapshot.guideVisible = false;
    frame(); frame();
    assert(!sink.labels.count("guide.title"));

    // The clip that is open as a part of a project is opened as itself from the list.
    snapshot.activeProject = 5;
    snapshot.activeSegment = 6;
    snapshot.segments = {{6, 11, "Clip", 0, 2}};
    frame(); frame();
    activate("Home"); activate("Recorded Clips");
    ImGui::ActivateItemByID(rows.front());
    frame(); frame();
    assert(sink.commands.back().action == Action::openClip && sink.commands.back().clip == 11);
    snapshot.activeProject = snapshot.activeSegment = 0;
    snapshot.segments.clear();
    frame(); frame();

    // In a clip without window and without flying, one line says how to get back.
    snapshot.sceneReplayActive = true;
    sink.labels.clear();
    ImGui::NewFrame();
    editor.drawNowLine(snapshot, sink, false);
    ImGui::Render();
    assert(sink.labels.count("help.fly.editor"));

    // From 720 lines to ultrawide everything stays on the picture, and the line
    // at the bottom does not cover the editor.
    // On a wide picture that line stands over the time line, and no panel covers another.
    for (const bool filmPage : {false, true})
    for (const auto size : {ImVec2{1024, 768}, ImVec2{1280, 720}, ImVec2{1920, 1080}, ImVec2{3440, 1440}, ImVec2{5120, 1440}, ImVec2{3840, 2160}}) {
        if (filmPage) {
            snapshot.activeProject = 5;
            snapshot.segments = {{6, 11, "Clip", 0, 2}, {7, 11, "Clip", 1, 3}};
            snapshot.film.length = 4;
        }
        assert(editor.show(filmPage ? "projects" : "edit"));
        io.DisplaySize = size;
        ImGui::GetStyle().FontSizeBase = replay::overlay::text_size(static_cast<unsigned>(size.y));
        for (const bool open : {true, false}) {
            snapshot.sceneReplayActive = snapshot.sceneFreecamActive = !open;
            const auto lines = [&] {
                ImGui::NewFrame();
                if (open) editor.draw(snapshot, sink);
                editor.drawNowLine(snapshot, sink, open);
                editor.drawToast("Camera key 2 set at 0:01.0");
                ImGui::Render();
            };
            for (int i = 0; i < 6; ++i) lines();
            const auto inside = [&](const char* name) {
                auto* w = ImGui::FindWindowByName(name);
                assert(w && w->Pos.x >= 0 && w->Pos.y >= 0 && w->Pos.x + w->Size.x <= size.x && w->Pos.y + w->Size.y <= size.y);
                return w;
            };
            auto* now = inside("##replay_now");
            inside("##replay_toast");
            const bool wide = open && size.x >= 1280;
            const float middle = now->Pos.x + now->Size.x * .5f;
            if (!wide) assert(middle > size.x * .49f && middle < size.x * .51f);
            if (open) {
                auto* main = inside("Replay Editor###victory_replay_editor");
                if (!wide) assert(main->Pos.y + main->Size.y <= now->Pos.y);
                else {
                    std::vector<ImGuiWindow*> parts{now};
                    for (auto* child : ImGui::GetCurrentContext()->Windows)
                        if (child->ParentWindow == main && child->Active && (child->Flags & ImGuiWindowFlags_ChildWindow) && !(child->Flags & ImGuiWindowFlags_Popup))
                            parts.push_back(child);
                    assert(parts.size() == 4); // the line of words, the bar, the settings, the time line
                    for (auto* a : parts) {
                        assert(a->Pos.x >= 0 && a->Pos.y >= 0 && a->Pos.x + a->Size.x <= size.x && a->Pos.y + a->Size.y <= size.y);
                        for (auto* b : parts) if (a != b) assert(!a->Rect().Overlaps(b->Rect()));
                    }
                }
            }
        }
    }

    // A title that is too long loses one whole letter after the other: here the digits only.
    ImGui::NewFrame();
    {
        namespace xh = replay_editor::ui::xh;
        const std::string kept = "\xd0\xa3\xd0\xbb\xd0\xb8", shown = kept + "...";
        assert(xh::fitted(kept + "222222222", 18, xh::width_at(18, shown.c_str()) + 2) == shown);
        assert(xh::fitted("Clip", 18, 1000) == "Clip" && xh::fitted("Clip", 18, 0).empty());
    }
    ImGui::Render();
    // On the wide film page the keys work whichever panel was used last.
    snapshot.film.canUndo = true;
    io.DisplaySize = {1920, 1080};
    ImGui::GetStyle().FontSizeBase = replay::overlay::text_size(1080);
    assert(editor.show("projects"));
    const auto page = [&] { ImGui::NewFrame(); editor.draw(snapshot, sink); ImGui::Render(); };
    page(); page(); page();
    for (const char* panel : {"##bar", "##chosen", "##line"}) {
        ImGuiWindow* used = nullptr;
        for (auto* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && std::strstr(w->Name, panel) && w->ParentWindow && w->ParentWindow->ParentWindow == nullptr) used = w;
        assert(used);
        ImGui::FocusWindow(used);
        page();
        const auto before = sink.commands.size();
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_Z, true);
        page(); page();
        io.AddKeyEvent(ImGuiKey_Z, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        page(); page();
        std::size_t undone = 0;
        for (auto i = before; i < sink.commands.size(); ++i) undone += sink.commands[i].action == Action::undoFilm;
        assert(undone == 1);
    }

    // Ctrl+S saves the film: it used to cut the clip in two. Delete takes what was picked last,
    // a song as well as a clip.
    const auto key = [&](ImGuiKey k, bool ctrl) {
        if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(k, true);
        page(); page();
        io.AddKeyEvent(k, false);
        if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
        page(); page();
    };
    const auto find = [&](const char* panel) {
        ImGuiWindow* found = nullptr;
        for (auto* w : ImGui::GetCurrentContext()->Windows) if (w->Active && std::strstr(w->Name, panel)) found = w;
        assert(found);
        return found;
    };
    snapshot.film.music = {FilmMusic{}};
    snapshot.film.music[0].file = "C:/song.mp3";
    snapshot.film.music[0].length = 4;
    page(); page(); page();
    ImGui::FocusWindow(find("##line"));
    page();
    sink.commands.clear();
    key(ImGuiKey_S, true);
    assert(sink.commands.size() == 1 && sink.commands.back().action == Action::saveProject);
    key(ImGuiKey_S, false);
    assert(sink.commands.back().action == Action::splitFilm);
    const auto click = [&](ImVec2 at) {
        io.AddMousePosEvent(at.x, at.y); page(); page();
        io.AddMouseButtonEvent(0, true); page(); page();
        io.AddMouseButtonEvent(0, false); page(); page();
    };
    const auto* line = find("##film_line");
    const float em = ImGui::GetFontSize();
    click({line->Pos.x + 60, line->Pos.y + em * (2.25f + 4.4f + .45f + 1.2f)}); // on the song
    sink.commands.clear();
    key(ImGuiKey_Delete, false);
    assert(sink.commands.size() == 1 && sink.commands.back().action == Action::removeMusic && sink.commands.back().choice == 0);
    click({line->Pos.x + 60, line->Pos.y + em * (2.25f + 2.2f)}); // on the first clip
    sink.commands.clear();
    key(ImGuiKey_Delete, false);
    assert(sink.commands.size() == 1 && sink.commands.back().action == Action::removeSegment);

    // While a film is written the bar offers to stop it, and asks first.
    snapshot.exporting = true;
    page(); page();
    widgets.clear(); page();
    assert(widgets.count("Cancel export") && !widgets.count("Export film"));
    sink.commands.clear();
    ImGui::ActivateItemByID(widgets.at("Cancel export"));
    page(); page();
    assert(sink.commands.empty() && widgets.count("Go on writing"));
    ImGui::ActivateItemByID(widgets.at("Go on writing"));
    page(); page(); page();
    assert(sink.commands.empty());
    snapshot.exporting = false;

    // The window of the Frozen Shot: Esc closes it and the flight goes on.
    snapshot.frozen.active = snapshot.frozen.bannerVisible = true;
    bool open = false;
    const auto frozen = [&] { ImGui::NewFrame(); editor.drawFrozenShotHud(snapshot, sink, open); ImGui::Render(); };
    frozen(); frozen();
    open = true;
    frozen(); frozen(); frozen();
    assert(std::strstr(ImGui::GetCurrentContext()->NavWindow->Name, "frozen_shot"));
    sink.commands.clear();
    io.AddKeyEvent(ImGuiKey_Escape, true); frozen(); frozen();
    io.AddKeyEvent(ImGuiKey_Escape, false); frozen();
    assert(sink.commands.size() == 1 && sink.commands.back().action == Action::closeEditor);

    ImGui::DestroyContext();
}
