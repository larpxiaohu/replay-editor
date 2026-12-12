// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"
#include <filesystem>

namespace replay::controller {
// Data root contains the clips and projects directories.
class EditingService {
public:
    explicit EditingService(std::filesystem::path root);
    ~EditingService();
    // True after the consumer has received every queued edit.
    bool snapshot(ui::Snapshot&);
    void edit(const ui::Command&, ui::Snapshot&);
    std::optional<freecam::camera::Pose> view_pose();
private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
}
