// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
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
struct Clip {
    std::uint64_t duration_ms = 0;
    std::vector<Track> tracks;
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
struct MusicTrack {
    std::string file; // UTF-8 absolute local path selected by the user.
    std::uint32_t start_ms = 0, source_ms = 0, duration_ms = 0;
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0, gain_percent = 100;
};
struct AudioMix {
    std::vector<GainPoint> game_gain;
    std::vector<MusicTrack> music;
    bool duck_music = false; // Attenuate music during loud game audio.
    bool enabled() const { return !music.empty() || !game_gain.empty() || duck_music; }
};
void validate_audio_mix(const AudioMix&); // Throws invalid_argument on malformed settings.
struct Project {
    std::string name;
    std::vector<ProjectClip> clips;
    AudioMix audio;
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
bool load(const std::filesystem::path&, Clip&, std::string& error);
bool load(const std::filesystem::path&, Project&, std::string& error);
}
