// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "free_cam.h"
#include "replay_editor/camera.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace replay::freecam {
namespace camera = replay_editor::camera;

// Sample held virtual keys and accumulated relative mouse motion once per frame.
// Mouse units are normalized by the input adapter before sampling.
inline Input keyboard(const std::array<bool, 256>& keys, float mouseX, float mouseY) {
    Input in;
    in.mouseX = mouseX;
    in.mouseY = mouseY;
    in.moveForward = float(keys['W'] - keys['S']);
    in.moveRight = float(keys['D'] - keys['A']);
    in.moveUp = float(keys['E'] - keys['Q']);
    in.turnX = float(keys[0x27] - keys[0x25]);
    in.turnY = float(keys[0x26] - keys[0x28]);
    in.roll = float(keys['C'] - keys['Z']);
    in.zoom = float(keys[0x21] - keys[0x22]);
    in.fast = keys[0x10] || keys[0xa0] || keys[0xa1];
    in.slow = keys[0x11] || keys[0xa2] || keys[0xa3];
    return in;
}

// Single camera-thread owner. The host starts with a fresh scene viewport
// each frame. Releasing the override simply leaves that frame alone.
class Controller {
public:
    bool active() const { return active_; }
    void stop() { active_ = false; }

    // Dispatch re-input's toggle_freecam command once per key press.
    bool toggle(const camera::Viewport& live) {
        if (active_) {
            stop();
            return false;
        }
        auto pose = camera::decode(live);
        if (!pose) return false;
        return start(*pose);
    }

    bool start(const camera::Pose& pose) {
        if (!camera::valid(pose)) return false;
        const auto rotation = angles(pose);
        const auto& p = pose.position;
        state_.SetView({p[0],p[1],p[2]}, rotation, pose.vertical_fov_degrees);
        active_ = true;
        return true;
    }

    bool update(camera::Viewport& frame, const Input& input, const Settings& settings,
                float elapsedSeconds, const World* world = nullptr) {
        if (!active_) return false;
        if (!std::isfinite(elapsedSeconds) || !camera::decode(frame)) {
            stop();
            return false;
        }
        const auto pose = advance(input, settings, elapsedSeconds, world);
        active_ = pose && camera::apply_override(frame, *pose);
        return active_;
    }

    void offset(const std::array<float,4>& delta) {
        const auto p = state_.position;
        auto rotation = state_.rotation;
        rotation.z = std::remainder(rotation.z + delta[3], 360.f);
        state_.SetView({p.x+delta[0], p.y+delta[1], p.z+delta[2]}, rotation, state_.fov);
    }

    void look(float deltaYawDegrees, float deltaPitchDegrees) {
        auto rotation = state_.rotation;
        rotation.z = std::remainder(rotation.z + deltaYawDegrees, 360.f);
        rotation.x = std::clamp(rotation.x + deltaPitchDegrees, -89.f, 89.f);
        state_.SetView(state_.position, rotation, state_.fov);
    }

    void set_fov(float fovDegrees) {
        if (!std::isfinite(fovDegrees)) return;
        state_.fov = std::clamp(fovDegrees, kMarkerFovMin, kMarkerFovMax);
        state_.fovRate = 0.f;
    }

    float fov() const { return state_.fov; }
    const State& state() const { return state_; }

    static Vec3 angles(const camera::Pose& pose) {
        constexpr float degrees = 57.295779513f;
        const auto& b = pose.back;
        const auto& r = pose.right;
        const float horizontal = std::hypot(b[0], b[1]);
        Vec3 rotation{std::atan2(-b[2], horizontal) * degrees, 0, 0};
        if (horizontal > 0.00001f) {
            rotation.z = std::atan2(b[0], -b[1]) * degrees;
            rotation.y = std::atan2(-r[2], pose.up[2]) * degrees;
        } else {
            rotation.z = std::atan2(r[1], r[0]) * degrees;
        }
        return rotation;
    }

    std::optional<camera::Pose> advance(const Input& input, const Settings& settings,
                                         float elapsedSeconds, const World* world = nullptr) {
        if (!active_ || !std::isfinite(elapsedSeconds)) return {};
        Step(state_, input, settings, std::clamp(elapsedSeconds, 0.f, 0.1f), world);
        const auto kept = camera::inside_world({state_.position.x, state_.position.y, state_.position.z});
        state_.position = {kept[0], kept[1], kept[2]};
        const auto q = FromRotation(state_.rotation);
        const auto r = Right(q), u = Up(q), f = Forward(q);
        const auto& p = state_.position;
        camera::Pose result{{r.x,r.y,r.z}, {u.x,u.y,u.z},
            {-f.x,-f.y,-f.z}, {p.x,p.y,p.z}, state_.fov};
        if (!camera::valid(result)) return {};
        return result;
    }

private:
    State state_{};
    bool active_{};
};
}
