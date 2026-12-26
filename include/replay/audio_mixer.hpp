// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/audio.hpp"
#include "replay/clip_format.hpp"
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace replay::audio {

// Decode a local WAV, FLAC, MP3 or OGG file into canonical 48 kHz stereo PCM16.
// Uses packaged FFmpeg shared libraries (libavformat/libavcodec/libswresample) when present,
// with a built-in WAV reader and optional ffmpeg.exe fallback for non-WAV formats.
// Set allow_any_wav=true for internal staging WAV files (skips user-media drive-type checks).
bool decode_file(const std::filesystem::path& path, Clip& out, std::string& error,
                 const std::filesystem::path& ffmpeg_hint = {}, bool allow_any_wav = false);

// The sound of a finished film, whatever its container. False with an empty error: it has none.
bool decode_film_sound(const std::filesystem::path& path, Clip& out, std::string& error);

// Shared deterministic mixer used by both preview playback and export.
// Seeking to any frame produces the exact same samples as playing from frame 0.
class Mixer {
public:
    using SourceMap = std::map<std::string, std::shared_ptr<const Clip>>;

    // Load all referenced local cue files from disk via decode_file().
    // If tolerant is true (preview), unreadable cues are skipped and reported in *warning.
    // If tolerant is false (export), any unreadable cue throws std::invalid_argument / std::runtime_error.
    static std::shared_ptr<Mixer> create(std::shared_ptr<const Clip> game,
                                         const format::AudioMix& mix,
                                         uint64_t total_frames = 0,
                                         const std::filesystem::path& ffmpeg_hint = {},
                                         bool tolerant = false,
                                         std::string* warning = nullptr);

    // Construct from pre-decoded / in-memory PCM clips keyed by cue file path string.
    static std::shared_ptr<Mixer> create_from_clips(std::shared_ptr<const Clip> game,
                                                    const format::AudioMix& mix,
                                                    const SourceMap& sources,
                                                    uint64_t total_frames = 0);

    uint64_t total_frames() const noexcept { return total_frames_; }
    bool has_audio() const noexcept;

    // Render `frames` stereo PCM16 frames starting at fractional timeline frame `position`,
    // advancing by `speed` (0.05..2.0) per output frame. Returns the new position.
    double render(double position, double speed, int16_t* output, size_t frames) const;

    // Render `frames` integer timeline frames starting at `start_frame` (speed = 1.0).
    void render_exact(uint64_t start_frame, int16_t* output, size_t frames) const;

private:
    struct ScoreCue {
        std::shared_ptr<const Clip> clip;
        uint64_t start{}, source{}, duration{}, fade_in{}, fade_out{};
        double gain{1.0};
    };
    struct AmbienceCue {
        std::shared_ptr<const Clip> clip;
        uint64_t start{}, duration{};
        uint64_t loop_start{}, loop_end{}, crossfade{};
        uint64_t fade_in{}, fade_out{};
        double gain{1.0};
    };
    struct EffectCue {
        std::shared_ptr<const Clip> clip;
        uint64_t start{}, source{}, duration{}, fade_in{}, fade_out{};
        double gain{1.0};
    };

    std::shared_ptr<const Clip> game_;
    format::AudioMix mix_;
    uint64_t total_frames_{};
    bool any_solo_{};
    bool score_audible_{}, ambience_audible_{}, effects_audible_{};
    std::vector<ScoreCue> score_cues_;
    std::vector<AmbienceCue> ambience_cues_;
    std::vector<EffectCue> effect_cues_;

    double lane_envelope(const format::AudioLane& lane, uint64_t t) const;
    void evaluate_game(uint64_t t, double& l, double& r) const;
    void evaluate_score(uint64_t t, double& l, double& r) const;
    void evaluate_ambience(uint64_t t, double& l, double& r) const;
    void evaluate_effects(uint64_t t, double& l, double& r) const;
    void render_block(uint64_t start_frame, size_t count, int16_t* output) const;
};

} // namespace replay::audio
