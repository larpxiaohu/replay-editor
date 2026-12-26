// SPDX-License-Identifier: GPL-3.0-only
#include "audio_mix.hpp"
#include "replay/audio_mixer.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace replay::exporting {
namespace fs = std::filesystem;

void render_mix_wave(const Settings& s, const fs::path& dest) {
    format::validate_audio_mix(s.audio);
    std::shared_ptr<audio::Clip> game;
    if (!s.audioWav.empty()) {
        auto decoded = std::make_shared<audio::Clip>();
        std::string error;
        if (!audio::decode_file(s.audioWav, *decoded, error, s.ffmpeg, true))
            throw std::invalid_argument(error);
        game = std::move(decoded);
    }
    const double seconds = static_cast<double>(s.frames) * s.fpsDenominator / s.fpsNumerator;
    const uint64_t total_frames = static_cast<uint64_t>(std::llround(seconds * audio::rate));
    if (total_frames > (UINT32_MAX - 36) / 4)
        throw std::runtime_error("Mixed audio exceeds RIFF duration limit");

    auto mixer = audio::Mixer::create(game, s.audio, total_frames, s.ffmpeg, false);

    std::ofstream out(dest, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    const uint32_t data_bytes = static_cast<uint32_t>(total_frames * 4);
    auto put = [&](uint32_t v, unsigned n) {
        while (n--) {
            out.put(static_cast<char>(v & 255));
            v >>= 8;
        }
    };
    out.write("RIFF", 4);
    put(data_bytes + 36, 4);
    out.write("WAVEfmt ", 8);
    put(16, 4);
    put(1, 2);
    put(2, 2);
    put(audio::rate, 4);
    put(audio::rate * 4, 4);
    put(4, 2);
    put(16, 2);
    out.write("data", 4);
    put(data_bytes, 4);

    std::vector<int16_t> chunk(4096 * 2);
    uint64_t written = 0;
    while (written < total_frames) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(4096, total_frames - written));
        mixer->render_exact(written, chunk.data(), n);
        out.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(n * 4));
        written += n;
    }
    out.close();
}

void append_mix_inputs(std::vector<std::wstring>& args, const Settings& s, const fs::path& work) {
    const auto mixed = work / L"mixed.wav";
    render_mix_wave(s, mixed);
    args.insert(args.end(), {L"-protocol_whitelist", L"file", L"-f", L"wav", L"-i", mixed.native(),
                             L"-map", L"0:v:0"});
}
}
