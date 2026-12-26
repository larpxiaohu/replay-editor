// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <functional>
#include <filesystem>
#include <string>
#include <vector>

namespace replay::format {
inline constexpr std::size_t clip_limit = 512u << 20;
inline constexpr char clip_extension[] = ".vclip";
inline constexpr char project_extension[] = ".vproj";

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
    return std::uint32_t(std::uint8_t(a)) | (std::uint32_t(std::uint8_t(b)) << 8) |
           (std::uint32_t(std::uint8_t(c)) << 16) | (std::uint32_t(std::uint8_t(d)) << 24);
}

using Bytes = std::vector<std::uint8_t>;
// Track producers own payload layouts. Readers/editors preserve unfamiliar tracks.
struct Track {
    std::uint32_t tag = 0;
    std::uint16_t version = 1;
    Bytes payload;
};
struct AssetEntry {
    std::uint64_t stable_id = 0;
    std::uint64_t model_hash = 0;
    std::uint32_t kind = 0;            // 1=ped, 2=vehicle, 3=prop
    std::uint32_t outfit_or_flags = 0; // PedClothes ID / vehicle lights / flags
    std::uint32_t entity_flags = 0;    // XiaohuEntityFlags bitmask
};
struct Clip {
    std::uint64_t duration_ms = 0;
    std::vector<Track> tracks;
    std::vector<AssetEntry> assets; // Populated in VCLP v2 clips with 3D scene data
};
struct ProjectClip {
    std::string file; // UTF-8 clip leaf name, relative to the gallery
    std::uint64_t raw_duration_ms = 0;
    std::uint64_t in_ms = 0;
    std::uint64_t out_ms = 0;
    std::vector<Track> edits; // a missing override inherits the clip track
};
struct GainPoint {
    std::uint32_t time_ms = 0, gain_percent = 100;
};
struct AudioLane {
    std::uint32_t gain_percent = 100;
    bool mute = false;
    bool solo = false;
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0;
    std::uint32_t duck_game_percent = 0; // Attenuate game mix (0..100%) while lane is active.
    bool is_default() const {
        return gain_percent == 100 && !mute && !solo &&
               fade_in_ms == 0 && fade_out_ms == 0 && duck_game_percent == 0;
    }
    bool operator==(const AudioLane& other) const {
        return gain_percent == other.gain_percent && mute == other.mute && solo == other.solo &&
               fade_in_ms == other.fade_in_ms && fade_out_ms == other.fade_out_ms &&
               duck_game_percent == other.duck_game_percent;
    }
    bool operator!=(const AudioLane& other) const { return !(*this == other); }
};
struct MusicTrack {
    std::string file; // UTF-8 absolute local path selected by the user.
    std::uint32_t start_ms = 0, source_ms = 0, duration_ms = 0;
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0, gain_percent = 100;
};
struct AmbienceTrack {
    std::string file; // UTF-8 absolute local path selected by the user.
    std::uint32_t start_ms = 0, duration_ms = 0;
    std::uint32_t loop_start_ms = 0, loop_end_ms = 0, crossfade_ms = 0; // loop_end_ms 0 = end of file.
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0, gain_percent = 100;
};
struct EffectTrack {
    std::string file; // UTF-8 absolute local path selected by the user.
    std::uint32_t start_ms = 0, source_ms = 0, duration_ms = 0; // duration_ms 0 = full remaining file.
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0, gain_percent = 100;
};
struct AudioMix {
    std::vector<GainPoint> game_gain;
    std::vector<MusicTrack> music; // Score lane cues (persisted in v2 and v3).
    bool duck_music = false; // Attenuate score/music during loud game audio.
    AudioLane score_lane;
    AudioLane ambience_lane;
    AudioLane effects_lane;
    std::vector<AmbienceTrack> ambience;
    std::vector<EffectTrack> effects;
    bool has_v3_features() const {
        return !ambience.empty() || !effects.empty() ||
               !score_lane.is_default() || !ambience_lane.is_default() || !effects_lane.is_default();
    }
    bool enabled() const { return !music.empty() || !game_gain.empty() || duck_music || has_v3_features(); }
};
void validate_audio_mix(const AudioMix&); // Throws invalid_argument on malformed settings.
struct Project {
    std::string name;
    std::vector<ProjectClip> clips;
    AudioMix audio;
    std::vector<Track> tracks; // of the film as a whole (project version 4)
};

// All operations return false and set error on failure. Failed reads and
// encodes preserve the destination. Saves replace the file after a full write.
// Check v1 encoded size before copying a new entry into a valid project.
bool fits_additional_entry(const Project&, const ProjectClip&, std::string& error);
bool encode(const Clip&, Bytes&, std::string& error);
bool encode(const Project&, Bytes&, std::string& error);
bool decode(const Bytes&, Clip&, std::string& error);
bool decode(const Bytes&, Project&, std::string& error);
bool save(const std::filesystem::path&, const Clip&, std::string& error);
bool save(const std::filesystem::path&, const Project&, std::string& error);
// Atomically publish a new project only if its filename is still free.
bool create_project(const std::filesystem::path&, const Project&, std::string& error);
// A track whose bytes are produced while the file is written, so that saving a clip
// needs no second and third copy of it in memory. produce must deliver exactly bytes.
struct StreamTrack {
    std::uint32_t tag = 0;
    std::uint16_t version = 1;
    std::uint64_t bytes = 0;
    using Sink = std::function<bool(const std::uint8_t*, std::size_t)>;
    std::function<bool(const Sink&)> produce;
};
// Same file as save(Clip). An existing destination is never replaced.
bool save_stream(const std::filesystem::path&, std::uint64_t duration_ms, const std::vector<StreamTrack>&,
                 const std::vector<AssetEntry>&, std::string& error);
bool load(const std::filesystem::path&, Clip&, std::string& error);
bool load(const std::filesystem::path&, Project&, std::string& error);
}
