// SPDX-License-Identifier: GPL-3.0-only
#include "replay/audio_mixer.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace replay::audio {
namespace {
namespace fs = std::filesystem;
constexpr uint64_t frames_per_ms = rate / 1000; // 48 frames/ms at 48 kHz.
constexpr uint64_t duck_window = 480;           // 10 ms exact finite moving-RMS window.
constexpr double energy_scale = double(1ull << 32);

double fade_envelope(uint64_t e, uint64_t dur, uint64_t fi, uint64_t fo) {
    double env = 1.0;
    if (fi > 0 && e < fi) env *= double(e) / double(fi);
    if (fo > 0 && dur > 0 && e >= dur - fo) env *= double(dur - e) / double(fo);
    return env;
}

uint64_t quantize_energy(double l, double r) {
    const double sq = std::clamp(l * l + r * r, 0.0, 64.0);
    return static_cast<uint64_t>(std::llround(sq * energy_scale));
}

double energy_to_rms(uint64_t sum_sq) {
    return std::sqrt(double(sum_sq) / (energy_scale * double(2 * duck_window)));
}

double lane_duck_factor(double rms, uint32_t duck_percent) {
    if (!duck_percent) return 1.0;
    constexpr double low = 0.001;
    constexpr double high = 0.01;
    double detector = 0.0;
    if (rms >= high) detector = 1.0;
    else if (rms > low) detector = (rms - low) / (high - low);
    return 1.0 - detector * (double(duck_percent) / 100.0);
}

double music_sidechain_factor(double game_rms) {
    constexpr double threshold = 0.08;
    constexpr double ratio = 8.0;
    if (game_rms <= threshold) return 1.0;
    return (threshold + (game_rms - threshold) / ratio) / game_rms;
}

int16_t to_s16(double sample) {
    return static_cast<int16_t>(std::clamp(std::llround(sample * 32768.0), -32768ll, 32767ll));
}

struct SlidingRms {
    std::vector<uint64_t> ring;
    uint64_t sum{};
    size_t cursor{};

    void init_zero() {
        ring.assign(duck_window, 0);
        sum = 0;
        cursor = 0;
    }

    double push(double l, double r) {
        const uint64_t e = quantize_energy(l, r);
        sum = sum - ring[cursor] + e;
        ring[cursor] = e;
        cursor = (cursor + 1) % duck_window;
        return energy_to_rms(sum);
    }
};
} // namespace

std::shared_ptr<Mixer> Mixer::create(std::shared_ptr<const Clip> game,
                                     const format::AudioMix& mix,
                                     uint64_t total_frames,
                                     const fs::path& ffmpeg_hint,
                                     bool tolerant,
                                     std::string* warning) {
    format::validate_audio_mix(mix);
    SourceMap sources;
    auto load = [&](const std::string& utf8_path) {
        if (sources.count(utf8_path)) return;
        Clip clip;
        std::string err;
        if (!decode_file(fs::u8path(utf8_path), clip, err, ffmpeg_hint, false)) {
            if (tolerant) {
                if (warning && warning->empty()) *warning = err;
                return;
            }
            throw std::invalid_argument(err);
        }
        sources.emplace(utf8_path, std::make_shared<Clip>(std::move(clip)));
    };
    for (const auto& c : mix.music) load(c.file);
    for (const auto& a : mix.ambience) load(a.file);
    for (const auto& e : mix.effects) load(e.file);
    return create_from_clips(std::move(game), mix, sources, total_frames);
}

std::shared_ptr<Mixer> Mixer::create_from_clips(std::shared_ptr<const Clip> game,
                                                const format::AudioMix& mix,
                                                const SourceMap& sources,
                                                uint64_t total_frames) {
    format::validate_audio_mix(mix);
    auto m = std::make_shared<Mixer>();
    m->game_ = std::move(game);
    m->mix_ = mix;
    m->any_solo_ = mix.score_lane.solo || mix.ambience_lane.solo || mix.effects_lane.solo;
    m->score_audible_ = !mix.score_lane.mute && (!m->any_solo_ || mix.score_lane.solo);
    m->ambience_audible_ = !mix.ambience_lane.mute && (!m->any_solo_ || mix.ambience_lane.solo);
    m->effects_audible_ = !mix.effects_lane.mute && (!m->any_solo_ || mix.effects_lane.solo);

    uint64_t inferred_end = m->game_ ? uint64_t(m->game_->stereo.size() / 2) : 0;

    for (const auto& t : mix.music) {
        auto it = sources.find(t.file);
        if (it == sources.end() || !it->second || it->second->stereo.empty()) continue;
        ScoreCue cue;
        cue.clip = it->second;
        cue.start = uint64_t(t.start_ms) * frames_per_ms;
        cue.source = uint64_t(t.source_ms) * frames_per_ms;
        cue.duration = uint64_t(t.duration_ms) * frames_per_ms;
        cue.fade_in = uint64_t(t.fade_in_ms) * frames_per_ms;
        cue.fade_out = uint64_t(t.fade_out_ms) * frames_per_ms;
        cue.gain = double(t.gain_percent) / 100.0;
        inferred_end = std::max(inferred_end, cue.start + cue.duration);
        m->score_cues_.push_back(std::move(cue));
    }

    for (const auto& a : mix.ambience) {
        auto it = sources.find(a.file);
        if (it == sources.end() || !it->second || it->second->stereo.empty()) continue;
        const uint64_t clip_frames = it->second->stereo.size() / 2;
        const uint64_t l0 = uint64_t(a.loop_start_ms) * frames_per_ms;
        const uint64_t l1 = a.loop_end_ms
            ? std::min<uint64_t>(uint64_t(a.loop_end_ms) * frames_per_ms, clip_frames)
            : clip_frames;
        if (l0 >= l1) continue;
        const uint64_t loop_len = l1 - l0;
        const uint64_t xfade = std::min<uint64_t>(uint64_t(a.crossfade_ms) * frames_per_ms, loop_len / 2);
        AmbienceCue cue;
        cue.clip = it->second;
        cue.start = uint64_t(a.start_ms) * frames_per_ms;
        cue.duration = uint64_t(a.duration_ms) * frames_per_ms;
        cue.loop_start = l0;
        cue.loop_end = l1;
        cue.crossfade = xfade;
        cue.fade_in = uint64_t(a.fade_in_ms) * frames_per_ms;
        cue.fade_out = uint64_t(a.fade_out_ms) * frames_per_ms;
        cue.gain = double(a.gain_percent) / 100.0;
        inferred_end = std::max(inferred_end, cue.start + cue.duration);
        m->ambience_cues_.push_back(std::move(cue));
    }

    for (const auto& e : mix.effects) {
        auto it = sources.find(e.file);
        if (it == sources.end() || !it->second || it->second->stereo.empty()) continue;
        const uint64_t clip_frames = it->second->stereo.size() / 2;
        const uint64_t src_off = uint64_t(e.source_ms) * frames_per_ms;
        if (src_off >= clip_frames) continue;
        const uint64_t avail = clip_frames - src_off;
        const uint64_t dur = e.duration_ms ? uint64_t(e.duration_ms) * frames_per_ms : avail;
        if (!dur) continue;
        const uint64_t fi = std::min<uint64_t>(uint64_t(e.fade_in_ms) * frames_per_ms, dur);
        const uint64_t fo = std::min<uint64_t>(uint64_t(e.fade_out_ms) * frames_per_ms, dur - fi);
        EffectCue cue;
        cue.clip = it->second;
        cue.start = uint64_t(e.start_ms) * frames_per_ms;
        cue.source = src_off;
        cue.duration = dur;
        cue.fade_in = fi;
        cue.fade_out = fo;
        cue.gain = double(e.gain_percent) / 100.0;
        inferred_end = std::max(inferred_end, cue.start + cue.duration);
        m->effect_cues_.push_back(std::move(cue));
    }

    m->total_frames_ = total_frames ? total_frames : inferred_end;
    return m;
}

bool Mixer::has_audio() const noexcept {
    if (!total_frames_) return false;
    const bool has_game = !any_solo_ && game_ && !game_->stereo.empty();
    const bool has_score = score_audible_ && !score_cues_.empty();
    const bool has_amb = ambience_audible_ && !ambience_cues_.empty();
    const bool has_fx = effects_audible_ && !effect_cues_.empty();
    return has_game || has_score || has_amb || has_fx;
}

double Mixer::lane_envelope(const format::AudioLane& lane, uint64_t t) const {
    const double base = double(lane.gain_percent) / 100.0;
    if (!lane.fade_in_ms && !lane.fade_out_ms) return base;
    if (!total_frames_ || t >= total_frames_) return 0.0;
    const uint64_t fi = std::min<uint64_t>(uint64_t(lane.fade_in_ms) * frames_per_ms, total_frames_);
    const uint64_t fo = std::min<uint64_t>(uint64_t(lane.fade_out_ms) * frames_per_ms, total_frames_);
    return base * fade_envelope(t, total_frames_, fi, fo);
}

void Mixer::evaluate_game(uint64_t t, double& l, double& r) const {
    if (any_solo_ || !game_ || t >= game_->stereo.size() / 2) {
        l = r = 0.0;
        return;
    }
    double gain = 1.0;
    const auto& keys = mix_.game_gain;
    if (!keys.empty()) {
        const double t_ms = double(t) / double(frames_per_ms);
        if (t_ms <= double(keys.front().time_ms)) {
            gain = double(keys.front().gain_percent) / 100.0;
        } else if (t_ms >= double(keys.back().time_ms)) {
            gain = double(keys.back().gain_percent) / 100.0;
        } else {
            auto it = std::upper_bound(keys.begin(), keys.end(), t_ms,
                [](double ms, const format::GainPoint& pt) { return ms < double(pt.time_ms); });
            const auto& b = *it;
            const auto& a = *std::prev(it);
            const double u = (t_ms - double(a.time_ms)) / double(b.time_ms - a.time_ms);
            gain = (double(a.gain_percent) + (double(b.gain_percent) - double(a.gain_percent)) * u) / 100.0;
        }
    }
    l = (double(game_->stereo[t * 2]) / 32768.0) * gain;
    r = (double(game_->stereo[t * 2 + 1]) / 32768.0) * gain;
}

void Mixer::evaluate_score(uint64_t t, double& l, double& r) const {
    l = r = 0.0;
    if (!score_audible_ || score_cues_.empty()) return;
    for (const auto& cue : score_cues_) {
        if (t < cue.start || t >= cue.start + cue.duration) continue;
        const uint64_t e = t - cue.start;
        const uint64_t idx = cue.source + e;
        if (idx >= cue.clip->stereo.size() / 2) continue;
        const double env = fade_envelope(e, cue.duration, cue.fade_in, cue.fade_out) * cue.gain;
        l += (double(cue.clip->stereo[idx * 2]) / 32768.0) * env;
        r += (double(cue.clip->stereo[idx * 2 + 1]) / 32768.0) * env;
    }
    const double lenv = lane_envelope(mix_.score_lane, t);
    l *= lenv;
    r *= lenv;
}

void Mixer::evaluate_ambience(uint64_t t, double& l, double& r) const {
    l = r = 0.0;
    if (!ambience_audible_ || ambience_cues_.empty()) return;
    for (const auto& cue : ambience_cues_) {
        if (t < cue.start || t >= cue.start + cue.duration) continue;
        const uint64_t e = t - cue.start;
        const uint64_t loop_len = cue.loop_end - cue.loop_start;
        double sl = 0.0, sr = 0.0;
        if (cue.crossfade == 0) {
            const uint64_t idx = cue.loop_start + (e % loop_len);
            sl = double(cue.clip->stereo[idx * 2]) / 32768.0;
            sr = double(cue.clip->stereo[idx * 2 + 1]) / 32768.0;
        } else {
            const uint64_t period = loop_len - cue.crossfade;
            const uint64_t iter = e / period;
            const uint64_t pos = e % period;
            if (iter > 0 && pos < cue.crossfade) {
                const uint64_t tail_idx = cue.loop_end - cue.crossfade + pos;
                const uint64_t head_idx = cue.loop_start + pos;
                const double alpha = (double(pos) + 0.5) / double(cue.crossfade);
                const double inv = 1.0 - alpha;
                sl = inv * (double(cue.clip->stereo[tail_idx * 2]) / 32768.0) +
                     alpha * (double(cue.clip->stereo[head_idx * 2]) / 32768.0);
                sr = inv * (double(cue.clip->stereo[tail_idx * 2 + 1]) / 32768.0) +
                     alpha * (double(cue.clip->stereo[head_idx * 2 + 1]) / 32768.0);
            } else {
                const uint64_t idx = cue.loop_start + pos;
                sl = double(cue.clip->stereo[idx * 2]) / 32768.0;
                sr = double(cue.clip->stereo[idx * 2 + 1]) / 32768.0;
            }
        }
        const double env = fade_envelope(e, cue.duration, cue.fade_in, cue.fade_out) * cue.gain;
        l += sl * env;
        r += sr * env;
    }
    const double lenv = lane_envelope(mix_.ambience_lane, t);
    l *= lenv;
    r *= lenv;
}

void Mixer::evaluate_effects(uint64_t t, double& l, double& r) const {
    l = r = 0.0;
    if (!effects_audible_ || effect_cues_.empty()) return;
    for (const auto& cue : effect_cues_) {
        if (t < cue.start || t >= cue.start + cue.duration) continue;
        const uint64_t e = t - cue.start;
        const uint64_t idx = cue.source + e;
        if (idx >= cue.clip->stereo.size() / 2) continue;
        const double env = fade_envelope(e, cue.duration, cue.fade_in, cue.fade_out) * cue.gain;
        l += (double(cue.clip->stereo[idx * 2]) / 32768.0) * env;
        r += (double(cue.clip->stereo[idx * 2 + 1]) / 32768.0) * env;
    }
    const double lenv = lane_envelope(mix_.effects_lane, t);
    l *= lenv;
    r *= lenv;
}

void Mixer::render_block(uint64_t start_frame, size_t count, int16_t* output) const {
    if (!count || !output) return;
    const bool has_game = !any_solo_ && game_ && !game_->stereo.empty();
    const bool duck_score_to_game = has_game && score_audible_ && mix_.score_lane.duck_game_percent > 0 && !score_cues_.empty();
    const bool duck_amb_to_game = has_game && ambience_audible_ && mix_.ambience_lane.duck_game_percent > 0 && !ambience_cues_.empty();
    const bool duck_fx_to_game = has_game && effects_audible_ && mix_.effects_lane.duck_game_percent > 0 && !effect_cues_.empty();
    const bool duck_game_to_music = has_game && mix_.duck_music && score_audible_ && !score_cues_.empty();
    const bool need_rms = duck_score_to_game || duck_amb_to_game || duck_fx_to_game || duck_game_to_music;

    SlidingRms score_rms, amb_rms, fx_rms, game_rms;
    if (need_rms) {
        if (duck_score_to_game) score_rms.init_zero();
        if (duck_amb_to_game) amb_rms.init_zero();
        if (duck_fx_to_game) fx_rms.init_zero();
        if (duck_game_to_music) game_rms.init_zero();

        // Exact deterministic pre-fill of the finite [start_frame - duck_window + 1, start_frame) window.
        // Because integer fixed-point addition/subtraction is associative, this matches playing from 0 bit-for-bit.
        const uint64_t pre_begin = start_frame >= (duck_window - 1) ? start_frame - (duck_window - 1) : 0;
        for (uint64_t t = pre_begin; t < start_frame; ++t) {
            double l = 0.0, r = 0.0;
            if (duck_score_to_game) { evaluate_score(t, l, r); score_rms.push(l, r); }
            if (duck_amb_to_game) { evaluate_ambience(t, l, r); amb_rms.push(l, r); }
            if (duck_fx_to_game) { evaluate_effects(t, l, r); fx_rms.push(l, r); }
            if (duck_game_to_music) { evaluate_game(t, l, r); game_rms.push(l, r); }
        }
    }

    for (size_t i = 0; i < count; ++i) {
        const uint64_t t = start_frame + i;
        if (t >= total_frames_) {
            output[i * 2] = 0;
            output[i * 2 + 1] = 0;
            continue;
        }
        double gL = 0.0, gR = 0.0;
        double sL = 0.0, sR = 0.0;
        double aL = 0.0, aR = 0.0;
        double eL = 0.0, eR = 0.0;
        evaluate_game(t, gL, gR);
        evaluate_score(t, sL, sR);
        evaluate_ambience(t, aL, aR);
        evaluate_effects(t, eL, eR);

        if (need_rms) {
            double g_duck = 1.0;
            if (duck_score_to_game) g_duck *= lane_duck_factor(score_rms.push(sL, sR), mix_.score_lane.duck_game_percent);
            if (duck_amb_to_game) g_duck *= lane_duck_factor(amb_rms.push(aL, aR), mix_.ambience_lane.duck_game_percent);
            if (duck_fx_to_game) g_duck *= lane_duck_factor(fx_rms.push(eL, eR), mix_.effects_lane.duck_game_percent);
            if (duck_game_to_music) {
                const double m_duck = music_sidechain_factor(game_rms.push(gL, gR));
                sL *= m_duck;
                sR *= m_duck;
            }
            gL *= g_duck;
            gR *= g_duck;
        }

        output[i * 2] = to_s16(gL + sL + aL + eL);
        output[i * 2 + 1] = to_s16(gR + sR + aR + eR);
    }
}

void Mixer::render_exact(uint64_t start_frame, int16_t* output, size_t frames) const {
    constexpr size_t chunk = 4096;
    size_t done = 0;
    while (done < frames) {
        const size_t n = std::min(chunk, frames - done);
        render_block(start_frame + done, n, output + done * 2);
        done += n;
    }
}

double Mixer::render(double pos, double speed, int16_t* out, size_t frames) const {
    if (!out || !frames) return pos;
    if (!(speed >= 0.05 && speed <= 2.0) || !total_frames_) {
        std::fill_n(out, frames * 2, int16_t{0});
        return pos + speed * double(frames);
    }
    // Fast exact path for speed == 1.0 at integer frame position (used by export and normal-speed preview).
    if (speed == 1.0 && pos >= 0.0 && std::floor(pos) == pos) {
        const uint64_t start = static_cast<uint64_t>(pos);
        render_exact(start, out, frames);
        return pos + double(frames);
    }
    // Resampled path: evaluate the spanned integer frames once and linearly interpolate.
    const double last_pos = pos + speed * double(frames - 1);
    if (last_pos < 0.0 || pos >= double(total_frames_)) {
        std::fill_n(out, frames * 2, int16_t{0});
        return pos + speed * double(frames);
    }
    const uint64_t first_int = pos > 0.0 ? static_cast<uint64_t>(std::floor(pos)) : 0;
    const uint64_t last_int = std::min<uint64_t>(
        total_frames_ - 1,
        static_cast<uint64_t>(std::floor(std::max(0.0, last_pos))) + 1);
    const size_t span = static_cast<size_t>(last_int - first_int + 1);
    std::vector<int16_t> temp(span * 2);
    render_exact(first_int, temp.data(), span);

    for (size_t i = 0; i < frames; ++i) {
        if (pos >= 0.0 && pos < double(total_frames_)) {
            const uint64_t a = static_cast<uint64_t>(pos);
            const uint64_t b = std::min<uint64_t>(a + 1, total_frames_ - 1);
            const double frac = pos - double(a);
            const size_t ia = static_cast<size_t>(a - first_int);
            const size_t ib = static_cast<size_t>(b - first_int);
            for (unsigned c = 0; c < 2; ++c) {
                const int16_t v = temp[ia * 2 + c];
                out[i * 2 + c] = static_cast<int16_t>(v + (temp[ib * 2 + c] - v) * frac);
            }
        } else {
            out[i * 2] = out[i * 2 + 1] = 0;
        }
        pos += speed;
    }
    return pos;
}

} // namespace replay::audio
