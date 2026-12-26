// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"
#include "replay/editor_input.hpp"
#include <algorithm>
#include <cmath>

namespace replay::freecam {

// Live flight parameters derived from ReplayEditor.settings plus per-session speed scale.
struct FlightConfig {
    float lookSensitivity = 1.0f; // multiplier [0.1, 5.0]
    bool invertLookY = false;
    float baseSpeed = 5.0f;       // metres/second [0.5, 50.0]
    float speedScale = 1.0f;      // wheel/pad multiplier [0.05, 4.0]
    float smoothing = 1.0f;       // 0 = raw/crisp, 1 = default, 2 = extra smooth
};

inline constexpr float kMousePixelsPerUnit = 60.0f;
inline constexpr float kStickDeadzone = 0.15f;
inline constexpr float kTriggerDeadzone = 0.05f;
inline constexpr float kSpeedScaleMin = 0.05f;
inline constexpr float kSpeedScaleMax = 4.0f;

// Xiaohu GameInput button bits (matches gamepad_navigation.cpp).
inline constexpr uint32_t kPadStart = 0x0001u;
inline constexpr uint32_t kPadBack = 0x0002u;
inline constexpr uint32_t kPadA = 0x0004u;
inline constexpr uint32_t kPadB = 0x0008u;
inline constexpr uint32_t kPadX = 0x0010u;
inline constexpr uint32_t kPadY = 0x0020u;
inline constexpr uint32_t kPadDpadUp = 0x0040u;
inline constexpr uint32_t kPadDpadDown = 0x0080u;
inline constexpr uint32_t kPadDpadLeft = 0x0100u;
inline constexpr uint32_t kPadDpadRight = 0x0200u;
inline constexpr uint32_t kPadL1 = 0x0400u;
inline constexpr uint32_t kPadR1 = 0x0800u;

inline float apply_stick_deadzone(float value) {
    if (!std::isfinite(value)) return 0.f;
    const float mag = std::fabs(value);
    if (mag <= kStickDeadzone) return 0.f;
    return std::copysign(std::min(1.f, (mag - kStickDeadzone) / (1.f - kStickDeadzone)), value);
}

inline float apply_trigger_deadzone(float value) {
    if (!std::isfinite(value) || value <= kTriggerDeadzone) return 0.f;
    return std::min(1.f, (value - kTriggerDeadzone) / (1.f - kTriggerDeadzone));
}

inline float apply_wheel_speed(float currentScale, float wheelNotches) {
    if (!std::isfinite(currentScale)) currentScale = 1.f;
    if (!std::isfinite(wheelNotches) || wheelNotches == 0.f)
        return std::clamp(currentScale, kSpeedScaleMin, kSpeedScaleMax);
    const float next = currentScale * std::pow(1.15f, std::clamp(wheelNotches, -20.f, 20.f));
    return std::clamp(next, kSpeedScaleMin, kSpeedScaleMax);
}

inline float apply_wheel_fov(float currentFov, float wheelNotches) {
    if (!std::isfinite(currentFov)) currentFov = kMarkerFovDefault;
    if (!std::isfinite(wheelNotches) || wheelNotches == 0.f)
        return std::clamp(currentFov, kMarkerFovMin, kMarkerFovMax);
    return std::clamp(currentFov - std::clamp(wheelNotches, -20.f, 20.f) * 3.0f, kMarkerFovMin, kMarkerFovMax);
}

inline Settings build_flight_settings(const FlightConfig& cfg) {
    Settings s;
    const float sens = std::isfinite(cfg.lookSensitivity) ? std::clamp(cfg.lookSensitivity, 0.1f, 5.0f) : 1.0f;
    const float base = std::isfinite(cfg.baseSpeed) ? std::clamp(cfg.baseSpeed, 0.5f, 50.0f) : 5.0f;
    const float scale = std::isfinite(cfg.speedScale) ? std::clamp(cfg.speedScale, kSpeedScaleMin, kSpeedScaleMax) : 1.0f;
    const float smooth = std::isfinite(cfg.smoothing) ? std::clamp(cfg.smoothing, 0.0f, 2.0f) : 1.0f;

    s.baseSpeed = base;
    s.fastSpeed = base * 3.0f;
    s.slowFactor = 0.25f;
    s.speedScale = scale;
    s.lookSensitivity = 10.0f * sens;
    s.turnRate = 75.0f * sens;
    if (smooth <= 0.01f) {
        s.lookResponse = 1000.0f;
        s.moveResponse = 1000.0f;
    } else {
        s.lookResponse = 18.0f / smooth;
        s.moveResponse = 7.0f / smooth;
    }
    return s;
}

inline Input build_flight_input(const input::FlightState& state, bool invertLookY) {
    const float mx = std::isfinite(state.mouseDeltaX) ? state.mouseDeltaX / kMousePixelsPerUnit : 0.f;
    const float my = std::isfinite(state.mouseDeltaY) ? state.mouseDeltaY / kMousePixelsPerUnit : 0.f;
    Input in = keyboard(state.keys, mx, invertLookY ? -my : my);
    if (invertLookY) in.turnY = -in.turnY;

    if (state.pad.active) {
        const float padRight = apply_stick_deadzone(state.pad.leftX);
        const float padForward = apply_stick_deadzone(state.pad.leftY);
        const float padUp = apply_trigger_deadzone(state.pad.rightTrigger) -
                            apply_trigger_deadzone(state.pad.leftTrigger);
        const float padTurnX = apply_stick_deadzone(state.pad.rightX);
        float padTurnY = apply_stick_deadzone(state.pad.rightY);
        if (invertLookY) padTurnY = -padTurnY;
        const float padZoom = float(((state.pad.buttons & kPadDpadUp) != 0) -
                                    ((state.pad.buttons & kPadDpadDown) != 0));

        const bool keyMove = in.moveForward != 0.f || in.moveRight != 0.f || in.moveUp != 0.f;
        const bool padMove = padForward != 0.f || padRight != 0.f || padUp != 0.f;
        in.moveForward = std::clamp(in.moveForward + padForward, -1.f, 1.f);
        in.moveRight = std::clamp(in.moveRight + padRight, -1.f, 1.f);
        in.moveUp = std::clamp(in.moveUp + padUp, -1.f, 1.f);
        in.turnX = std::clamp(in.turnX + padTurnX, -1.f, 1.f);
        in.turnY = std::clamp(in.turnY + padTurnY, -1.f, 1.f);
        in.zoom = std::clamp(in.zoom + padZoom, -1.f, 1.f);
        in.fast = in.fast || ((state.pad.buttons & kPadR1) != 0);
        in.slow = in.slow || ((state.pad.buttons & kPadL1) != 0);
        in.analog = !keyMove && padMove;
    }
    return in;
}

} // namespace replay::freecam
