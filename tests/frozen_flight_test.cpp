// SPDX-License-Identifier: GPL-3.0-only
#include "controller/camera_test_script.hpp"
#include "replay/editor_input.hpp"
#include "replay/freecam/flight_input.hpp"
#include "replay/settings.hpp"
#include "replay_editor/editor_ui.hpp"
#include "xiaohu_mod_api.h"
#include <imgui_internal.h>
#include <windows.h>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace replay;
namespace ui = replay_editor::ui;

namespace {
std::map<std::string, ImGuiID> widgets;
struct TestServices : ui::Services {
    std::vector<ui::Command> commands;
    mutable std::set<std::string> labels;
    void submit(const ui::Command& c) override { commands.push_back(c); }
    const char* label(const char* key, const char* fallback) const override {
        labels.insert(key);
        return fallback;
    }
};

freecam::camera::Pose initialPose() {
    return {{1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {0, 0, 0}, 60.f};
}

void testSettingsPersistence() {
    auto path = std::filesystem::current_path() /
        ("frozen-settings-" + std::to_string(GetCurrentProcessId()));
    settings::Values v, out;
    v.lookSensitivity = 2.25f;
    v.invertLookY = true;
    v.flightSpeed = 12.5f;
    v.flightSmoothing = 0.4f;
    assert(settings::save(path, v) == settings::Result::ok);
    assert(settings::load(path, out) == settings::Result::ok);
    assert(std::fabs(out.lookSensitivity - 2.25f) < 1e-4f);
    assert(out.invertLookY);
    assert(std::fabs(out.flightSpeed - 12.5f) < 1e-4f);
    assert(std::fabs(out.flightSmoothing - 0.4f) < 1e-4f);

    // Out-of-range settings rejected.
    v.lookSensitivity = 9.0f;
    assert(!settings::valid(v));
    v.lookSensitivity = 1.0f;
    v.flightSpeed = 0.1f;
    assert(!settings::valid(v));
    v.flightSpeed = 5.0f;
    v.flightSmoothing = -0.1f;
    assert(!settings::valid(v));

    // Legacy settings file without new fields still loads with defaults.
    std::ofstream(path) << "ReplayEditor 1\nlanguage en\nfps 30\n";
    out = settings::Values{};
    assert(settings::load(path, out) == settings::Result::ok);
    assert(out.fps == 30 && std::fabs(out.lookSensitivity - 1.0f) < 1e-4f &&
           !out.invertLookY && std::fabs(out.flightSpeed - 5.0f) < 1e-4f &&
           std::fabs(out.flightSmoothing - 1.0f) < 1e-4f);
    std::filesystem::remove(path);
}

void testMouseAndKeyboardFlight() {
    constexpr float dt = 1.0f / 60.0f;
    input::EditorInput input;
    input.capture_flight(1);

    // First WM_MOUSEMOVE establishes baseline with zero jump.
    XiaohuInput m0{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(400, 300), nullptr};
    assert(input.handle_host(m0).consume);
    auto sample = input.take_flight_input(1);
    assert(sample.mouseDeltaX == 0.f && sample.mouseDeltaY == 0.f);

    // Move mouse right (+60 px) and up (-30 px): yaw turns right (-10 deg), pitch turns up (+5 deg).
    XiaohuInput m1{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(460, 270), nullptr};
    assert(input.handle_host(m1).consume);
    sample = input.take_flight_input(1);
    assert(std::fabs(sample.mouseDeltaX - 60.f) < 0.01f);
    assert(std::fabs(sample.mouseDeltaY + 30.f) < 0.01f);

    // Unsmoothed (smoothing = 0) turns immediately on one step.
    freecam::Controller camRaw;
    assert(camRaw.start(initialPose()));
    freecam::FlightConfig rawCfg;
    rawCfg.smoothing = 0.0f;
    rawCfg.lookSensitivity = 1.0f;
    auto poseRaw = camRaw.advance(freecam::build_flight_input(sample, false),
                                  freecam::build_flight_settings(rawCfg), dt);
    assert(poseRaw.has_value());
    const auto rotRaw = freecam::Controller::angles(*poseRaw);
    assert(std::fabs(rotRaw.z + 10.f) < 0.1f);
    assert(std::fabs(rotRaw.x - 5.f) < 0.1f);

    // Invert Y flips pitch sign (-5 deg instead of +5 deg).
    freecam::Controller camInv;
    assert(camInv.start(initialPose()));
    auto poseInv = camInv.advance(freecam::build_flight_input(sample, true),
                                  freecam::build_flight_settings(rawCfg), dt);
    assert(poseInv.has_value());
    const auto rotInv = freecam::Controller::angles(*poseInv);
    assert(std::fabs(rotInv.z + 10.f) < 0.1f);
    assert(std::fabs(rotInv.x + 5.f) < 0.1f);

    // Sensitivity 2.0 doubles the turn (-20 deg yaw, +10 deg pitch).
    freecam::Controller camSens;
    assert(camSens.start(initialPose()));
    freecam::FlightConfig sensCfg = rawCfg;
    sensCfg.lookSensitivity = 2.0f;
    auto poseSens = camSens.advance(freecam::build_flight_input(sample, false),
                                    freecam::build_flight_settings(sensCfg), dt);
    assert(poseSens.has_value());
    const auto rotSens = freecam::Controller::angles(*poseSens);
    assert(std::fabs(rotSens.z + 20.f) < 0.1f);
    assert(std::fabs(rotSens.x - 10.f) < 0.1f);

    // Smoothing = 1.0 spreads the impulse across frames and converges to the same -10 deg yaw.
    freecam::Controller camSmooth;
    assert(camSmooth.start(initialPose()));
    freecam::FlightConfig smoothCfg;
    smoothCfg.smoothing = 1.0f;
    const auto smoothSettings = freecam::build_flight_settings(smoothCfg);
    auto firstSmooth = camSmooth.advance(freecam::build_flight_input(sample, false), smoothSettings, dt);
    assert(firstSmooth.has_value());
    const float yaw1 = freecam::Controller::angles(*firstSmooth).z;
    assert(yaw1 < -1.0f && yaw1 > -9.0f);
    input::FlightState zeroState{};
    for (int i = 0; i < 60; ++i)
        firstSmooth = camSmooth.advance(freecam::build_flight_input(zeroState, false), smoothSettings, dt);
    assert(std::fabs(freecam::Controller::angles(*firstSmooth).z + 10.f) < 0.15f);

    // WASD + QE + Shift (fast) + Ctrl (slow) movement.
    auto sendKey = [&](unsigned vk, bool down) {
        XiaohuInput e{1, UINT(down ? WM_KEYDOWN : WM_KEYUP), 0, vk, 0, nullptr};
        assert(input.handle_host(e).consume);
    };
    freecam::Controller camMove;
    assert(camMove.start(initialPose()));
    freecam::FlightConfig moveCfg;
    moveCfg.baseSpeed = 6.0f;
    moveCfg.smoothing = 0.0f;
    sendKey('W', true);
    sendKey('E', true);
    for (int i = 0; i < 60; ++i) {
        auto st = input.take_flight_input(1);
        auto p = camMove.advance(freecam::build_flight_input(st, false),
                                 freecam::build_flight_settings(moveCfg), dt);
        assert(p.has_value());
    }
    // 1 second at 6 m/s diagonally along (+Y, +Z): y ~= z ~= 6 / sqrt(2) ~= 4.24 m.
    const float diag = 6.0f / std::sqrt(2.0f);
    assert(std::fabs(camMove.state().position.y - diag) < 0.15f);
    assert(std::fabs(camMove.state().position.z - diag) < 0.15f);

    // Shift triples speed (18 m/s along +Y); Ctrl quarters it (1.5 m/s along +X).
    sendKey('E', false);
    sendKey(VK_LSHIFT, true);
    const float yBeforeFast = camMove.state().position.y;
    for (int i = 0; i < 30; ++i) {
        auto st = input.take_flight_input(1);
        assert(camMove.advance(freecam::build_flight_input(st, false),
                               freecam::build_flight_settings(moveCfg), dt).has_value());
    }
    assert(std::fabs((camMove.state().position.y - yBeforeFast) - 9.0f) < 0.25f);
    sendKey(VK_LSHIFT, false);
    sendKey('W', false);

    sendKey('D', true);
    sendKey(VK_LCONTROL, true);
    const float xBeforeSlow = camMove.state().position.x;
    for (int i = 0; i < 60; ++i) {
        auto st = input.take_flight_input(1);
        assert(camMove.advance(freecam::build_flight_input(st, false),
                               freecam::build_flight_settings(moveCfg), dt).has_value());
    }
    assert(std::fabs((camMove.state().position.x - xBeforeSlow) - 1.5f) < 0.1f);
    sendKey(VK_LCONTROL, false);
    sendKey('D', false);

    // Mouse wheel adjusts speed scale and Alt+wheel / PgUp+PgDn adjusts FOV.
    XiaohuInput wheel{1, WM_MOUSEWHEEL, 0, MAKEWPARAM(0, WHEEL_DELTA * 2), 0, nullptr};
    assert(input.handle_host(wheel).consume);
    sample = input.take_flight_input(1);
    assert(std::fabs(sample.wheelDelta - 2.0f) < 0.01f);
    assert(freecam::apply_wheel_speed(1.0f, sample.wheelDelta) > 1.3f);
    assert(freecam::apply_wheel_fov(60.0f, sample.wheelDelta) < 55.0f);

    // UI hover suppresses mouse look deltas cleanly.
    input.set_flight_ui_capture(true, true);
    XiaohuInput mHover{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(520, 270), nullptr};
    assert(input.handle_host(mHover).forward_to_ui);
    sample = input.take_flight_input(1);
    assert(sample.mouseDeltaX == 0.f && sample.mouseDeltaY == 0.f);
    input.set_flight_ui_capture(true, false);
    XiaohuInput mFly{1, WM_MOUSEMOVE, 0, 0, MAKELPARAM(550, 270), nullptr};
    assert(input.handle_host(mFly).forward_to_ui);
    sample = input.take_flight_input(1);
    assert(std::fabs(sample.mouseDeltaX - 30.f) < 0.01f);
}

void testGamepadFlight() {
    constexpr float dt = 1.0f / 60.0f;
    input::EditorInput input;
    input.capture_flight(2);

    // Inside deadzone -> zero motion and zero turn.
    XiaohuPad pad{};
    pad.left_x = 0.10f;
    pad.left_y = -0.12f;
    pad.right_x = 0.14f;
    pad.right_y = 0.10f;
    pad.left_trigger = 0.03f;
    pad.right_trigger = 0.04f;
    XiaohuInput ev{2, 0, 0, 0, 0, &pad};
    assert(input.handle_host(ev).consume);

    freecam::Controller cam;
    assert(cam.start(initialPose()));
    freecam::FlightConfig cfg;
    cfg.baseSpeed = 4.0f;
    cfg.smoothing = 0.0f;
    const auto settings = freecam::build_flight_settings(cfg);
    auto st = input.take_flight_input(2);
    auto pose = cam.advance(freecam::build_flight_input(st, false), settings, dt);
    assert(pose.has_value());
    assert(pose->position[0] == 0.f && pose->position[1] == 0.f && pose->position[2] == 0.f);
    assert(std::fabs(freecam::Controller::angles(*pose).z) < 1e-4f);

    // Half-tilted left stick moves proportionally (analog=true) + right trigger climbs +Z.
    pad = {};
    pad.left_y = 0.575f; // exactly 0.5 after 0.15 deadzone
    pad.right_trigger = 1.0f;
    assert(input.handle_host(ev).consume);
    for (int i = 0; i < 60; ++i) {
        st = input.take_flight_input(2);
        const auto in = freecam::build_flight_input(st, false);
        assert(in.analog);
        pose = cam.advance(in, settings, dt);
        assert(pose.has_value());
    }
    assert(pose->position[1] > 1.5f && pose->position[2] > 3.0f);

    // Left trigger descends -Z; right stick looks right & up; D-pad Up zooms in (lower FOV).
    const float zPeak = pose->position[2];
    const float fovBefore = pose->vertical_fov_degrees;
    pad = {};
    pad.left_trigger = 1.0f;
    pad.right_x = 1.0f;
    pad.right_y = 1.0f;
    pad.buttons = freecam::kPadDpadUp;
    assert(input.handle_host(ev).consume);
    for (int i = 0; i < 30; ++i) {
        st = input.take_flight_input(2);
        pose = cam.advance(freecam::build_flight_input(st, false), settings, dt);
        assert(pose.has_value());
    }
    assert(pose->position[2] < zPeak - 1.5f);
    const auto rot = freecam::Controller::angles(*pose);
    assert(rot.z < -30.f && rot.x > 30.f);
    assert(pose->vertical_fov_degrees < fovBefore - 10.f);

    // Invert Y flips right stick pitch direction.
    assert(cam.start(initialPose()));
    pad = {};
    pad.right_y = 1.0f;
    assert(input.handle_host(ev).consume);
    for (int i = 0; i < 30; ++i) {
        st = input.take_flight_input(2);
        pose = cam.advance(freecam::build_flight_input(st, true), settings, dt);
        assert(pose.has_value());
    }
    assert(freecam::Controller::angles(*pose).x < -30.f);
}

void testFrozenShotUiAndWarnings() {
    auto* ctx = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280, 720};
    unsigned char* pixels = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    ctx->TestEngineHookItems = true;

    ui::EditorUi editor;
    TestServices services;
    ui::Snapshot snap;
    snap.frozen.active = true;
    snap.frozen.hasTitlePublisher = false;
    snap.frozen.hudHidden = true;
    snap.frozen.canSaveStill = false;
    snap.frozen.markerCount = 0;

    auto drawFrame = [&] {
        widgets.clear();
        services.labels.clear();
        ImGui::NewFrame();
        editor.drawFrozenShotHud(snap, services);
        ImGui::Render();
        assert(ImGui::GetDrawData()->Valid);
    };
    auto activate = [&](const char* label) {
        assert(widgets.count(label));
        ImGui::ActivateItemByID(widgets.at(label));
        drawFrame();
        drawFrame();
    };

    // Without title publisher -> warning label is emitted.
    drawFrame();
    drawFrame();
    assert(services.labels.count("frozen.title"));
    assert(services.labels.count("frozen.no_title_publisher"));
    assert(services.labels.count("frozen.controls_kb"));
    assert(!services.labels.count("frozen.controls_pad"));
    snap.padInUse = true; // the keys shown are those of the device in use
    drawFrame();
    assert(services.labels.count("frozen.controls_pad") && !services.labels.count("frozen.controls_kb"));
    snap.padInUse = false;
    drawFrame();

    // Click "Set a camera point".
    activate("Set a camera point");
    assert(!services.commands.empty() && services.commands.back().action == ui::Action::frozenAddMarker);

    // With title publisher -> warning label is NOT emitted.
    snap.frozen.hasTitlePublisher = true;
    snap.frozen.markerCount = 2;
    snap.frozen.canSaveStill = true;
    drawFrame();
    drawFrame();
    assert(!services.labels.count("frozen.no_title_publisher"));

    // Preview Dolly, Export Dolly, and Save Still buttons submit expected commands.
    activate("Play");
    assert(services.commands.back().action == ui::Action::frozenTogglePreview);

    activate("Export video");
    assert(services.commands.back().action == ui::Action::frozenExportDolly);

    activate("Save Still");
    assert(services.commands.back().action == ui::Action::captureStill);

    ImGui::DestroyContext(ctx);
}

void testScriptVerbsParse() {
    auto ok = controller::parse_camera_script(
        "f10 freecam on; f12 dolly add; f15 move 0 18 4 180; f16 look -20 5; f18 dolly add; f20 dolly export; f30 freecam off");
    assert(ok && ok->size() == 7 && controller::camera_script_needs_v3(*ok));
    assert((*ok)[1].kind == controller::CameraTestCommand::dolly_add);
    assert((*ok)[3].kind == controller::CameraTestCommand::look &&
           (*ok)[3].delta[0] == -20.f && (*ok)[3].delta[1] == 5.f);
    assert((*ok)[5].kind == controller::CameraTestCommand::dolly_export);

    for (auto bad : {"f1 look 10 5", "f1 dolly add", "f1 dolly export",
                     "f1 freecam on; f2 look 10", "f1 freecam on; f2 look nan 0",
                     "f1 freecam on; f2 dolly bogus", "f1 freecam on; f2 dolly add extra"}) {
        assert(!controller::parse_camera_script(bad));
    }
}
} // namespace

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    if (label) widgets[label] = id;
}
void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID, const ImRect&, const ImGuiLastItemData*) {}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return ""; }

int main() {
    testSettingsPersistence();
    testMouseAndKeyboardFlight();
    testGamepadFlight();
    testFrozenShotUiAndWarnings();
    testScriptVerbsParse();
    return 0;
}
