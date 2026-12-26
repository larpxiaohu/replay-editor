// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// One clock for picture and sound of an export: which moment of a clip is shown at which
// moment of the film, with camera marker speeds and time-lapse.
#include "replay/audio.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace replay::controller {
struct ExportTiming {
    double start{}, end{};   // seconds of the clip
    double speed = 1;        // time-lapse, on top of the markers
    std::vector<replay_editor::ui::Marker> markers;

    bool plain() const { return markers.empty() && speed == 1; }
    // Length of the film up to a moment of the clip.
    double film(double source) const {
        source = std::clamp(source, start, std::max(start, end));
        return (markers.empty() ? source - start
            : replay_editor::markers::retimed_duration(markers, start, source)) / speed;
    }
    double duration() const { return film(end); }
    double source(double film) const {
        film = std::max(0., film);
        return markers.empty() ? std::min(end, start + film * speed)
            : replay_editor::markers::source_time_at_output(markers, start, end, film * speed);
    }
};

// Writes the recorded sound of the cuts along the film. Every stretch of ten milliseconds
// starts at the position the picture has there, so nothing drifts, whatever the length.
class TimelineWave {
public:
    explicit TimelineWave(const std::filesystem::path& file) : path_(file) {
        stream_.exceptions(std::ios::badbit | std::ios::failbit);
        stream_.open(file, std::ios::binary);
        audio::Clip{}.write_wave(stream_);
    }
    // Continue until sample `end` of the film. An empty clip is silence.
    // Faster than double speed is silent as well: nothing in it can be understood.
    template<class Check> void add(const audio::Clip& clip, const ExportTiming& timing, uint64_t end, Check&& check) {
        if (end > (UINT32_MAX - 36) / 4) throw std::runtime_error("Audio exceeds RIFF duration limit");
        if (end <= total_) return;
        if (clip.stereo.empty()) {
            stream_.seekp(44 + std::streamoff(end) * 4);
            total_ = end;
            return;
        }
        audible_ = true;
        const uint64_t first = total_;
        const double rate = audio::rate;
        double position = timing.start * rate;
        std::array<int16_t, 960> samples{};
        for (uint64_t block = 0; total_ < end; ++block) {
            if (block % 100 == 0) check();
            const auto count = size_t(std::min<uint64_t>(end - total_, samples.size() / 2));
            double step = 1;
            if (!timing.plain()) {
                position = timing.source((total_ - first) / rate) * rate;
                step = (timing.source((total_ - first + count) / rate) * rate - position) / count;
                if (step > 2 && step < 2.001) step = 2;
            }
            position = clip.render(position, step, samples.data(), count);
            stream_.write(reinterpret_cast<const char*>(samples.data()), std::streamsize(count) * 4);
            total_ += count;
        }
    }
    // False: nothing was recorded, and the film needs no sound track for it.
    bool finish() {
        stream_.close();
        if (!audible_) return false;
        const uint32_t bytes = uint32_t(total_ * 4), riff = bytes + 36;
        std::filesystem::resize_file(path_, uint64_t(bytes) + 44);
        std::fstream header(path_, std::ios::in | std::ios::out | std::ios::binary);
        header.exceptions(std::ios::badbit | std::ios::failbit);
        header.seekp(4); header.write(reinterpret_cast<const char*>(&riff), 4);
        header.seekp(40); header.write(reinterpret_cast<const char*>(&bytes), 4);
        return true;
    }
private:
    std::filesystem::path path_;
    std::ofstream stream_;
    uint64_t total_ = 0;
    bool audible_ = false;
};
}
