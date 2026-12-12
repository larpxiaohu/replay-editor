// SPDX-License-Identifier: GPL-3.0-only
#include "replay/editor_input.hpp"
#include "xiaohu_mod_api.h"
#include "imgui_internal.h"
#include "replay_editor/editor_ui.hpp"
#include <cassert>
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
    for (unsigned i=0;i<12 && !focusIs("Save for next launch");++i) tap(0x80);
    assert(focusIs("Save for next launch"));
    tap(4);
    assert(log.saves==1);
    tap(8);
    assert(focusIs("Replay Settings"));
    tap(8);
    assert(log.last == Action::closeEditor);
    assert(sample(0x100));
    editorFrame();
    assert(ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft));
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    editorFrame();
    assert(!ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft));
    assert(!(io.BackendFlags & ImGuiBackendFlags_HasGamepad));
    ImGui::DestroyContext();
}
