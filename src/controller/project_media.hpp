// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// What an export of a project has to know about its clips. Reading them takes seconds for
// long recordings, so it happens away from the game's Present thread.
#include "picture/track.hpp"
#include "replay/clip_format.hpp"
#include "replay/clip_world.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/marker_format.hpp"
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace replay::controller {
struct ProjectClipMedia {
    std::string error; // The clip could not be read; nothing else is set then.
    double seconds{};
    std::optional<format::MarkerPath> markers;
    std::vector<format::Cue> cues;
    format::ClipWorld world;
    std::shared_ptr<const tracks::SceneTrack> scene;
    bool pictures{};
};
using ProjectMedia = std::map<std::filesystem::path, ProjectClipMedia>;

inline std::shared_ptr<const ProjectMedia> load_project_media(const std::vector<std::filesystem::path>& files) {
    auto media = std::make_shared<ProjectMedia>();
    for (const auto& file : files) {
        if (media->count(file)) continue;
        auto& entry = (*media)[file];
        try {
            format::Clip clip;
            if (!format::load(file, clip, entry.error)) {
                if (entry.error.empty()) entry.error = "unreadable";
                continue;
            }
            entry.error.clear();
            entry.seconds = clip.duration_ms * 0.001;
            format::ProjectClip base;
            for (const auto& track : clip.tracks) {
                if (track.tag == format::marker_tag) base.edits.push_back(track);
                if (track.tag == picture::Clip::tag && !entry.pictures)
                    entry.pictures = picture::Clip::parse(track).has_value();
            }
            std::string ignored;
            format::read_marker_path(base, entry.markers, ignored);
            format::read_cues(clip.tracks, entry.cues);
            try { format::read_world(clip.tracks, entry.world); } catch (const std::exception&) {}
            auto scene = std::make_shared<tracks::SceneTrack>();
            if (tracks::SceneTrack::parse(clip, *scene) && !scene->empty()) {
                (void)scene->prop_motion(); // Reads the whole track once and keeps the answer.
                entry.scene = std::move(scene);
            }
        } catch (const std::exception& e) { entry.error = e.what(); }
    }
    return media;
}
}
