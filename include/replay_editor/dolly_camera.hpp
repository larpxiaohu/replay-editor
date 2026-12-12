// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay_editor/dolly.hpp"
#include "replay_editor/camera.hpp"
#include "replay/freecam/free_cam.h"

namespace replay_editor::dolly {
// Call on the frame-owned viewport, after resolving this sample's look-at binding.
inline bool apply(camera::Viewport& frame, const Sample& s) {
    namespace fc = replay::freecam;
    const auto orientation = fc::FromRotation({float(s.rotationDegrees[0]),
        float(s.rotationDegrees[1]),float(s.rotationDegrees[2])});
    const auto r=fc::Right(orientation), u=fc::Up(orientation), f=fc::Forward(orientation);
    return camera::apply_override(frame, {{r.x,r.y,r.z},{u.x,u.y,u.z},{-f.x,-f.y,-f.z},
        {float(s.position[0]),float(s.position[1]),float(s.position[2])},float(s.fieldOfView)});
}
}
