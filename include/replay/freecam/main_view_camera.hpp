// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"

namespace replay::freecam {

// One instance per title session, used only on the camera thread. The host
// lends its main view once per update, before deriving culling and projection.
class MainViewCamera {
public:
    void release() { controller_.stop(); }

    // togglePressed is the queued toggle_freecam edge from the input router.
    // A true return commits the frame copy for this main view only.
    bool prepare(camera::Viewport& mainView, std::string_view titleDigest,
                 bool localSinglePlayer, bool togglePressed, const Input& input,
                 const Settings& settings, float elapsedSeconds, const World* world = nullptr) {
        if (!togglePressed && !controller_.active()) return false;
        if (!localSinglePlayer || titleDigest != camera::title_hash) {
            release();
            return false;
        }
        if (togglePressed)
            controller_.toggle(mainView);
        return controller_.update(mainView, input, settings, elapsedSeconds, world);
    }

private:
    Controller controller_;
};

} // namespace replay::freecam
