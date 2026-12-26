// SPDX-License-Identifier: GPL-3.0-only
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include "imgui_internal.h"
#include "replay_editor/editor_ui.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>

using namespace replay::input;

namespace replay::input {
namespace { std::atomic<unsigned> checkpoint{}; }
void gamepad_drain_checkpoint() {
    unsigned armed = 1;
    if (!checkpoint.compare_exchange_strong(armed,2)) return;
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while (checkpoint.load() != 3) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
}

int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {640, 480};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    EditorInput input;
    XiaohuPad pad{};
    XiaohuInput event{2, 0, 0, 0, 0, &pad};
    auto sample = [&](unsigned buttons, float y = 0.f) {
        pad.buttons = buttons;
        pad.left_y = y;
        return input.handle_host(event).consume;
    };
    int activated = 0, focused = 0;
    auto frame = [&] {
        EditorInput::drain(&input, io);
        ImGui::NewFrame();
        ImGui::Begin("Editor");
        if (ImGui::Button("Gallery")) activated = 1;
        if (ImGui::IsItemFocused()) focused = 1;
        if (ImGui::Button("Projects")) activated = 2;
        if (ImGui::IsItemFocused()) focused = 2;
        ImGui::End();
        ImGui::Render();
    };
    assert(!sample(4));
    input.set_context({true, false});
    assert(sample(4)); // A held when the menu opened
    frame(); frame();
    assert(activated == 0 && focused == 1);
    assert(io.BackendFlags & ImGuiBackendFlags_HasGamepad);
    assert(sample(0, -0.2f)); // inside stick dead zone
    frame(); frame();
    assert(focused == 1);
    assert(sample(0, -1.f));
    frame(); frame();
    assert(focused == 2);
    assert(sample(0));
    checkpoint = 1;
    std::thread polling([&] {
        while (checkpoint.load() != 2) std::this_thread::yield();
        assert(sample(4) && sample(0));
        checkpoint = 3;
    });
    frame(); // The producer publishes both edges inside this drain snapshot.
    polling.join();
    frame(); frame(); frame();
    assert(activated == 2);
    activated = 0;
    assert(sample(0x40)); // d-pad up
    frame(); frame();
    assert(focused == 1);

    input.handle({Kind::focus, 0, false});
    assert(sample(4));
    frame();
    assert(!(io.BackendFlags & ImGuiBackendFlags_HasGamepad));
    input.handle({Kind::focus, 0, true});
    assert(sample(4));
    frame(); frame();
    assert(activated == 0);
    assert(sample(0));
    assert(sample(4));
    input.set_context({false, false});
    input.set_context({true, false}); // stale press cannot cross menu sessions
    assert(sample(0));
    frame(); frame();
    assert(activated == 0);

    for (int n = 0; n < 100; ++n) assert(sample(n % 2 ? 4 : 0));
    assert(sample(0));
    frame(); frame();
    assert(activated == 0);
    assert(!ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown));
    event.pad = nullptr;
    assert(input.handle_host(event).consume);
    frame();
    assert(!(io.BackendFlags & ImGuiBackendFlags_HasGamepad));
    // Drive the shipped editor pages, including disabled first-row actions.
    using namespace replay_editor::ui;
    struct Log : Services {
        Action last{};
        replay::settings::Values draft;
        unsigned saves = 0;
        replay::settings::Values* settingsDraft() override { return &draft; }
        void saveSettings() override { ++saves; }
        void submit(const replay_editor::ui::Command& cmd) override { last = cmd.action; }
    } log;
    EditorUi editor;
    Snapshot snapshot;
    auto editorFrame = [&] {
        EditorInput::drain(&input, io);
        ImGui::NewFrame();
        editor.draw(snapshot, log);
        ImGui::Render();
    };
    auto tap = [&](unsigned button) {
        assert(sample(button));
        editorFrame();
        assert(sample(0));
        editorFrame(); editorFrame();
    };
    auto focusIs = [](const char* label) {
        auto* ctx = ImGui::GetCurrentContext();
        return ctx->NavWindow && ctx->NavWindow->GetID(label) == ctx->NavId;
    };
    event.pad = &pad;
    assert(sample(0));
    editorFrame(); editorFrame();
    assert(focusIs("Recorded Clips"));
    tap(0x80);
    assert(focusIs("Projects"));
    tap(4);
    assert(focusIs("Home"));
    tap(0x80);
    assert(focusIs("New Project"));
    tap(4);
    assert(log.last == Action::newProject);
    tap(8);
    assert(focusIs("Projects"));
    tap(0x80);
    assert(focusIs("Replay Settings"));
    tap(4);
    assert(focusIs("Home"));
    for (unsigned i=0;i<24 && !focusIs("Save and apply");++i) tap(0x80);
    assert(focusIs("Save and apply"));
    tap(4);
    assert(log.saves==1);
    tap(8);
    assert(focusIs("Replay Settings"));
    // Finished Movies page via gamepad D-pad.
    snapshot.movies.push_back({10, "Showreel.mp4", "2026-12-15", {}, 12.5, 4200000, 1920, 1080, 750, false, true, nullptr});
    tap(0x80);
    for (unsigned i = 0; i < 6 && !focusIs("Finished Movies"); ++i) tap(0x80);
    if (!focusIs("Finished Movies")) {
        for (unsigned i = 0; i < 10 && !focusIs("Finished Movies"); ++i) tap(0x40);
    }
    assert(focusIs("Finished Movies"));
    tap(4); // Enter Finished Movies
    assert(focusIs("Home"));
    tap(8); // Pad B back to Home
    assert(focusIs("Finished Movies"));

    // Director Mode page via gamepad D-pad: Rehearse, Cast Actor, Help overlay, Pad B back to Home.
    snapshot.director.hostSupportsStaging = true;
    snapshot.director.castCatalog.push_back({1, 0, true, 0, "Player (Clone)", "default", 2});
    snapshot.director.actors.push_back({1, "Player Clone", 1, 0, true, true, {0, 0, 0}});
    snapshot.director.selectedActor = 1;
    tap(0x80);
    assert(focusIs("Director Mode"));
    tap(4); // Enter Director Mode
    assert(focusIs("Home"));
    // Walk down to Rehearse and trigger via Pad A.
    bool sawRehearse = false;
    for (unsigned i = 0; i < 6; ++i) {
        tap(0x80);
        if (focusIs("Rehearse")) { sawRehearse = true; break; }
    }
    assert(sawRehearse);
    tap(4);
    assert(log.last == Action::directorRehearse);
    // Walk down to Cast Actor and trigger via Pad A.
    bool sawCast = false;
    for (unsigned i = 0; i < 20; ++i) {
        tap(0x80);
        if (focusIs("Cast Actor")) { sawCast = true; break; }
    }
    assert(sawCast);
    tap(4);
    assert(log.last == Action::directorAddActor);
    // Open Help overlay while on Director Mode (documents Director Mode context) and close via Pad B.
    bool dirHelpOpen = true;
    auto dirHelpFrame = [&] {
        EditorInput::drain(&input, io);
        ImGui::NewFrame();
        editor.draw(snapshot, log);
        editor.drawHelpOverlay(snapshot, log, dirHelpOpen);
        ImGui::Render();
    };
    assert(sample(0));
    dirHelpFrame(); dirHelpFrame();
    assert(dirHelpOpen);
    assert(sample(8));
    dirHelpFrame();
    assert(sample(0));
    dirHelpFrame();
    assert(!dirHelpOpen);
    editorFrame(); editorFrame();
    tap(8); // Pad B back to Home from Director Mode
    assert(focusIs("Director Mode"));

    // Help / Controls overlay opens and closes with Pad B.
    bool helpOpen = true;
    auto helpFrame = [&] {
        EditorInput::drain(&input, io);
        ImGui::NewFrame();
        editor.draw(snapshot, log);
        editor.drawHelpOverlay(snapshot, log, helpOpen);
        ImGui::Render();
    };
    assert(sample(0));
    helpFrame(); helpFrame();
    assert(helpOpen);
    assert(sample(8)); // Pad B closes Help overlay
    helpFrame();
    assert(sample(0));
    helpFrame();
    assert(!helpOpen);
    editorFrame(); editorFrame();

    // Projects -> Audio Lanes modal opens and closes with Pad B.
    snapshot.projects.push_back({1, "Feature Cut"});
    snapshot.clips.push_back({1, "ActionClip.vclip", 5.0, 0, false, nullptr, true, 100.f, true});
    snapshot.segments.push_back({1, 1, "ActionClip.vclip", 0.0, 5.0, true});
    for (unsigned i = 0; i < 10 && !focusIs("Projects"); ++i) tap(0x40);
    if (!focusIs("Projects")) {
        for (unsigned i = 0; i < 10 && !focusIs("Projects"); ++i) tap(0x80);
    }
    assert(focusIs("Projects"));
    auto focusIsScoped = [](const char* scope, const char* label) {
        auto* ctx = ImGui::GetCurrentContext();
        if (!ctx->NavWindow) return false;
        const ImGuiID sid = ctx->NavWindow->GetID(scope);
        return ImHashStr(label, 0, sid) == ctx->NavId;
    };
    snapshot.activeProject = 1;
    tap(4); // Enter Projects
    for (unsigned i = 0; i < 40 && !focusIsScoped("1", "Project audio"); ++i) tap(0x80);
    assert(focusIsScoped("1", "Project audio"));
    tap(4); // Open Project audio (Audio Lanes) modal
    editorFrame(); editorFrame();
    assert(ImGui::IsPopupOpen("Project audio", ImGuiPopupFlags_AnyPopupId));
    tap(8); // Pad B closes Audio Lanes modal
    editorFrame();
    assert(!ImGui::IsPopupOpen("Project audio", ImGuiPopupFlags_AnyPopupId));
    snapshot.activeProject = 0;
    tap(8); // Back to Home

    // 3D Replay & Scene Actors panel navigation (NavFlattened child + Save 3D Still).
    for (unsigned i = 0; i < 10 && !focusIs("Recorded Clips"); ++i) tap(0x40);
    if (!focusIs("Recorded Clips")) {
        for (unsigned i = 0; i < 10 && !focusIs("Recorded Clips"); ++i) tap(0x80);
    }
    assert(focusIs("Recorded Clips"));
    // The clip's row, its star at the right, and back.
    tap(4);
    for (unsigned i = 0; i < 4 && !focusIsScoped("1", "##clip"); ++i) tap(0x80);
    assert(focusIsScoped("1", "##clip"));
    tap(0x200);
    assert(focusIsScoped("1", "Favourite"));
    tap(4);
    assert(log.last == Action::setFavourite);
    tap(0x200);
    assert(focusIsScoped("1", "Archive clip"));
    tap(0x100); tap(0x100);
    assert(focusIsScoped("1", "##clip"));
    tap(8);
    assert(focusIs("Recorded Clips"));
    snapshot.activeClip = 1;
    snapshot.hostHasSceneReplay = true;
    snapshot.clipHasSceneTrack = true;
    snapshot.sceneReplayActive = true;
    SceneActor actorPlayer{};
    actorPlayer.id = 101; actorPlayer.kind = 1; actorPlayer.isPlayer = true;
    actorPlayer.aliveAtPlayhead = true; actorPlayer.name = "Player (101)";
    SceneActor actorPed{};
    actorPed.id = 102; actorPed.kind = 1; actorPed.isPlayer = false;
    actorPed.aliveAtPlayhead = true; actorPed.name = "Ped (102)";
    snapshot.sceneActors.push_back(actorPlayer);
    snapshot.sceneActors.push_back(actorPed);
    tap(4); // Enter Clips -> opens Edit page when activeClip != 0
    // Walk down to the 3D Replay row, which begins with "Fly the camera", then D-pad Right to "Save 3D Still".
    bool reached3dRow = false;
    for (unsigned i = 0; i < 30; ++i) {
        if (focusIs("Fly the camera")) { reached3dRow = true; break; }
        tap(0x80);
    }
    assert(reached3dRow);
    bool sawStill = false;
    for (unsigned i = 0; i < 6; ++i) {
        tap(0x200); // D-pad Right along the 3D Replay action row
        if (focusIs("Save 3D Still")) { sawStill = true; break; }
    }
    assert(sawStill);
    tap(4); // Trigger Save 3D Still via gamepad A!
    assert(log.last == Action::saveStill);
    // Navigate further down into NavFlattened Scene Actors list and select an actor via gamepad A.
    io.DisplaySize = {1280, 720};
    editorFrame();
    bool sawActorsHeader = false;
    for (unsigned i = 0; i < 80; ++i) {
        tap(0x80);
        if (focusIs("Scene Actors")) { sawActorsHeader = true; break; }
    }
    assert(sawActorsHeader);
    bool selectedActor = false;
    for (unsigned i = 0; i < 4 && !selectedActor; ++i) {
        tap(0x80); // Actor row inside NavFlattened ##scene_actors_list
        tap(4);    // Select actor via gamepad A!
        if (log.last == Action::selectActor) selectedActor = true;
    }
    assert(selectedActor);
    // On a wide picture the page has tabs: L1 and R1 change them, the D-pad walks from panel to
    // panel, B goes home. Everything that is on the film page can be reached.
    {
        const auto onTab = [&](const char* label) { return focusIs(label); };
        io.DisplaySize = {1920, 1080};
        snapshot.activeProject = 1;
        snapshot.film.length = 5;
        editorFrame(); editorFrame(); editorFrame();
        assert(editor.show("home"));
        editorFrame(); editorFrame();
        tap(0x800); // R1: from Home to the clips, then the film
        assert(onTab("Clips"));
        tap(0x800);
        assert(onTab("Film"));
        tap(0x400);
        assert(onTab("Clips"));
        tap(0x800);
        const auto walk = [&](const char* label, unsigned way, unsigned most) {
            for (unsigned i = 0; i < most && !focusIs(label); ++i) tap(way);
            if (!focusIs(label)) std::fprintf(stderr, "Not reached with the D-pad: %s\n", label);
            return focusIs(label);
        };
        tap(0x80); tap(0x80); // which clip, then the row of what can be done with it
        for (unsigned i = 0; i < 5 && !focusIsScoped("sequence", "Edit clip"); ++i) tap(0x100);
        assert(focusIsScoped("sequence", "Edit clip")); // down into the settings of the clip
        assert(walk("Projects", 0x80, 40)); // through them
        const auto in = [](const char* panel) {
            const auto* w = ImGui::GetCurrentContext()->NavWindow;
            return w && std::strstr(w->Name, panel);
        };
        for (unsigned i = 0; i < 20 && !in("##line"); ++i) tap(0x80); // and on into the time line's panel
        assert(in("##line"));
        for (unsigned i = 0; i < 3 && !focusIs("Play the whole film") && !focusIs("Zoom") && !focusIs("Cut here"); ++i) tap(0x40);
        assert(walk("Cut here", 0x100, 10)); // along its tools, both ways
        tap(4);
        assert(log.last == Action::splitFilm);
        assert(walk("Add music...", 0x200, 12));
        for (unsigned i = 0; i < 60 && !in("##bar"); ++i) tap(0x40); // up, past the settings, to the bar
        assert(in("##bar"));
        if (!focusIs("Export film")) assert(walk("Export film", 0x200, 10) || walk("Export film", 0x100, 10));
        tap(4);
        assert(log.last == Action::exportProject);
        for (unsigned i = 0; i < 60 && !focusIs("Save project"); ++i) { tap(0x80); if (focusIs("Save still")) tap(0x100); }
        assert(focusIs("Save project"));
        tap(4);
        assert(log.last == Action::saveProject);
        tap(8); // B: home, whichever panel one was in
        assert(!focusIs("Save project"));
        tap(0x400); // L1 from Home: round to the last tab
        assert(onTab("Settings"));
        tap(8);
        snapshot.activeProject = 0;
        io.DisplaySize = {1280, 1000};
        editorFrame(); editorFrame();
        assert(editor.show("edit"));
        editorFrame(); editorFrame();
    }
    // Return to Home via Pad B (Edit -> Gallery -> Home -> Close).
    snapshot.activeClip = 0;
    snapshot.sceneReplayActive = false;
    tap(8);
    tap(8);
    tap(8);
    assert(log.last == Action::closeEditor);

    // Frozen Shot HUD renders cleanly with gamepad controls hint.
    snapshot.frozen.active = true;
    snapshot.frozen.markerCount = 2;
    snapshot.frozen.durationSeconds = 4.0;
    snapshot.frozen.fov = 55.0f;
    snapshot.frozen.bannerVisible = true;
    EditorInput::drain(&input, io);
    ImGui::NewFrame();
    editor.drawFrozenShotHud(snapshot, log);
    ImGui::Render();

    assert(sample(0x100));
    editorFrame();
    assert(ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft));
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    editorFrame();
    assert(!ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft));
    assert(!(io.BackendFlags & ImGuiBackendFlags_HasGamepad));
    ImGui::DestroyContext();
}
