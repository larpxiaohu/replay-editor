// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/export.hpp"
#include <filesystem>
#include <vector>

namespace replay::exporting {
// Render the project audio mix through the shared replay::audio::Mixer to a canonical
// 48 kHz stereo PCM16 WAV file at `dest`.
void render_mix_wave(const Settings&, const std::filesystem::path& dest);
// Render the project audio mix into `work/mixed.wav` and append the FFmpeg audio input args.
void append_mix_inputs(std::vector<std::wstring>& args, const Settings&,
                       const std::filesystem::path& work);
}
