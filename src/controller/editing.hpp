// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controller.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/stills.hpp"
#include <filesystem>
#include <memory>
#include <vector>

namespace replay::controller {
// Data root contains the clips, projects, exports and stills directories.
class EditingService {
public:
    struct StillEvent {
        bool ok{};
        std::filesystem::path path;
        unsigned width{}, height{};
        std::string error;
    };
    explicit EditingService(std::filesystem::path root);
    ~EditingService();
    // True after the consumer has received every queued edit.
    bool snapshot(ui::Snapshot&);
    void edit(const ui::Command&, ui::Snapshot&);
    void request_scan();
    bool refresh_sync(ui::Snapshot&, unsigned timeoutMs = 10000);
    bool flush_sync(ui::Snapshot&, unsigned timeoutMs = 10000);
    const std::filesystem::path& root() const noexcept { return root_; }
    std::vector<StillEvent> take_still_events();
    bool save_still_sync(ui::Snapshot&, fx::Grade grade, stills::Result& out, std::string& error,
                         unsigned timeoutMs = 5000);
    std::optional<freecam::camera::Pose> view_pose();
    std::shared_ptr<const tracks::SceneTrack> active_scene_track();
    // Have this part of the open clip's 3D recording decoded, on the editing thread.
    void read_scene(double seconds, double reach);
    // Nobody looks at the open clip: what was decoded of it is let go, on the editing thread.
    void forget_scene();
private:
    std::filesystem::path root_;
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
}
