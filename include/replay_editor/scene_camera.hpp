// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay_editor/camera.hpp"

namespace replay_editor::scene_camera {

// Allocate a new epoch on session changes, seeks, projection reconfiguration
// and authored cuts. Render serials count main views, including paused redraws.
struct FrameTag {
    std::uint64_t epoch, serial;
};
inline bool matches(FrameTag a, FrameTag b) {
    return a.epoch == b.epoch && a.serial == b.serial;
}

struct RenderView {
    FrameTag tag;
    camera::Viewport current, previous;
    bool resetHistory;
};

// All three tokens must identify the same immutable scene sample. The host
// supplies only the previous main view that actually contributed render history.
template<class EvaluateCamera>
std::optional<RenderView> prepare(FrameTag render, FrameTag posed, FrameTag requested,
                                  std::string_view digest, bool localSinglePlayer,
                                  const camera::Viewport& native, const RenderView* last,
                                  EvaluateCamera evaluate) {
    if (!localSinglePlayer || digest != camera::title_hash || !matches(render, posed) ||
        !matches(render, requested) || !camera::decode(native))
        return std::nullopt;

    camera::Viewport sample = native;
    if (!evaluate(sample)) return std::nullopt;
    const auto pose = camera::decode(sample);
    auto current = native;
    if (!pose || !camera::apply_override(current, *pose)) return std::nullopt;

    const bool continuous = last && last->tag.epoch == render.epoch &&
        render.serial > 0 && last->tag.serial == render.serial - 1;
    return RenderView{render, current, continuous ? last->current : current, !continuous};
}

} // namespace replay_editor::scene_camera
