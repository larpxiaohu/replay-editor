// SPDX-License-Identifier: GPL-3.0-only
#include "replay/audio.hpp"
#include "replay/audio_mixer.hpp"
#include "replay/clip_format.hpp"
#include "replay/export.hpp"
#include "export/audio_mix.hpp"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace replay;
using namespace replay::audio;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string("Check failed: ") + #expr); } while (false)

namespace {
std::shared_ptr<Clip> make_constant_clip(uint64_t frames, int16_t left, int16_t right) {
    auto c = std::make_shared<Clip>();
    c->stereo.resize(static_cast<size_t>(frames) * 2);
    for (uint64_t i = 0; i < frames; ++i) {
        c->stereo[i * 2] = left;
        c->stereo[i * 2 + 1] = right;
    }
    return c;
}

std::shared_ptr<Clip> make_sine_clip(uint64_t frames, double freq_l, double freq_r, double amp) {
    auto c = std::make_shared<Clip>();
    c->stereo.resize(static_cast<size_t>(frames) * 2);
    constexpr double two_pi = 6.28318530717958647692;
    for (uint64_t i = 0; i < frames; ++i) {
        const double t = double(i) / double(rate);
        c->stereo[i * 2] = static_cast<int16_t>(std::llround(std::sin(two_pi * freq_l * t) * amp));
        c->stereo[i * 2 + 1] = static_cast<int16_t>(std::llround(std::sin(two_pi * freq_r * t) * amp));
    }
    return c;
}

double rms_window(const std::vector<int16_t>& pcm, uint64_t start_frame, uint64_t count, unsigned channel) {
    double sum = 0.0;
    for (uint64_t i = 0; i < count; ++i) {
        const double v = double(pcm[(start_frame + i) * 2 + channel]) / 32768.0;
        sum += v * v;
    }
    return std::sqrt(sum / double(count));
}

bool run_ffmpeg(const fs::path& ffmpeg, const std::wstring& args) {
    std::wstring cmd = L"\"" + ffmpeg.native() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(ffmpeg.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

void test_seek_equals_play() {
    // 1200 ms timeline = 57600 frames.
    constexpr uint64_t total = 1200 * 48;
    auto game = make_sine_clip(total, 110.0, 165.0, 14000.0);
    auto score = make_sine_clip(total, 220.0, 330.0, 6000.0);
    // Ambience source: 300 ms long, distinct ramp/tone so loop points and crossfade are unmistakable.
    auto amb = make_sine_clip(300 * 48, 440.0, 550.0, 5000.0);
    // One-shot effect: 120 ms long.
    auto fx = make_sine_clip(120 * 48, 880.0, 1100.0, 9000.0);

    format::AudioMix mix;
    mix.game_gain = {{0, 100}, {600, 80}, {1200, 100}};
    mix.duck_music = true;
    mix.score_lane = {90, false, false, 20, 20, 15};
    mix.ambience_lane = {80, false, false, 10, 10, 10};
    mix.effects_lane = {110, false, false, 0, 0, 50};

    mix.music.push_back({"E:/mem/score.wav", 0, 0, 1200, 30, 30, 100});
    // Loop [50ms, 250ms) = 200ms loop with 40ms crossfade => period 160ms!
    // Wraps at 160ms..200ms, 320ms..360ms, 480ms..520ms, ...
    mix.ambience.push_back({"E:/mem/amb.ogg", 0, 1200, 50, 250, 40, 15, 15, 100});
    // One-shot starts at 140ms, runs 120ms => [140ms, 260ms), straddling the 160ms loop boundary AND 180ms seek!
    mix.effects.push_back({"E:/mem/fx.flac", 140, 0, 0, 10, 10, 100});

    Mixer::SourceMap sources{
        {"E:/mem/score.wav", score},
        {"E:/mem/amb.ogg", amb},
        {"E:/mem/fx.flac", fx},
    };
    auto mixer = Mixer::create_from_clips(game, mix, sources, total);
    CHECK(mixer->total_frames() == total && mixer->has_audio());

    // Render continuously from frame 0 in 960-frame preview quanta.
    std::vector<int16_t> continuous(static_cast<size_t>(total) * 2);
    double pos = 0.0;
    for (uint64_t offset = 0; offset < total; offset += 960) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(960, total - offset));
        pos = mixer->render(pos, 1.0, continuous.data() + offset * 2, n);
    }
    CHECK(pos == double(total));

    // Seek directly to tricky boundaries: before loop, exact loop start, mid-crossfade + mid-oneshot,
    // second loop iteration + still in oneshot, third loop iteration + post-oneshot.
    for (uint64_t seek_ms : {0ull, 140ull, 155ull, 160ull, 180ull, 200ull, 220ull, 259ull, 340ull, 600ull}) {
        const uint64_t seek_frame = seek_ms * 48;
        const size_t window = 4800; // 100 ms
        std::vector<int16_t> sought(window * 2);
        const double next = mixer->render(double(seek_frame), 1.0, sought.data(), window);
        CHECK(next == double(seek_frame + window));
        for (size_t i = 0; i < window * 2; ++i) {
            CHECK(sought[i] == continuous[seek_frame * 2 + i]);
        }
    }

    // Variable speed seek-equals-play (0.5x and 1.5x).
    for (double speed : {0.5, 1.5}) {
        std::vector<int16_t> cont_spd(2400 * 2);
        double p = 150.0 * 48.0;
        p = mixer->render(p, speed, cont_spd.data(), 1200);
        const double mid = p;
        p = mixer->render(p, speed, cont_spd.data() + 1200 * 2, 1200);
        std::vector<int16_t> seek_spd(1200 * 2);
        mixer->render(mid, speed, seek_spd.data(), 1200);
        for (size_t i = 0; i < 1200 * 2; ++i) {
            CHECK(seek_spd[i] == cont_spd[(1200 * 2) + i]);
        }
    }

    // Verify ambience loop crossfade actually blends tail and head cleanly:
    // Create a bed whose first 40ms is +4000 and last 40ms is +8000.
    // At loop wrap [160ms..200ms), midpoint (180ms) must be ~+6000!
    auto bed = std::make_shared<Clip>();
    bed->stereo.resize(200 * 48 * 2);
    for (size_t f = 0; f < 200 * 48; ++f) {
        const int16_t v = f < 40 * 48 ? 4000 : (f >= 160 * 48 ? 8000 : 6000);
        bed->stereo[f * 2] = bed->stereo[f * 2 + 1] = v;
    }
    format::AudioMix xfade_mix;
    xfade_mix.ambience.push_back({"E:/mem/bed.wav", 0, 400, 0, 200, 40, 0, 0, 100});
    auto xfade_mixer = Mixer::create_from_clips(nullptr, xfade_mix, {{"E:/mem/bed.wav", bed}}, 400 * 48);
    std::vector<int16_t> xout(400 * 48 * 2);
    xfade_mixer->render_exact(0, xout.data(), 400 * 48);
    CHECK(xout[10 * 48 * 2] == 4000);           // Pass 0 head
    CHECK(xout[160 * 48 * 2] > 7900);           // Start of crossfade: almost all tail (8000)
    CHECK(std::abs(xout[180 * 48 * 2] - 6000) <= 20); // Midpoint of crossfade: 50% tail + 50% head = 6000
    CHECK(xout[(200 * 48 - 1) * 2] < 4100);     // End of crossfade: almost all head (4000)
    CHECK(xout[220 * 48 * 2] == 6000);          // Pass 1 body
}

void test_gain_mute_solo_ducking() {
    constexpr uint64_t total = 200 * 48; // 200 ms
    auto game = make_constant_clip(total, 8000, 8000);
    auto score = make_constant_clip(total, 4000, 4000);
    auto amb = make_constant_clip(100 * 48, 2000, 2000);
    auto fx = make_constant_clip(100 * 48, 1000, 1000);
    Mixer::SourceMap sources{
        {"E:/mem/s.wav", score},
        {"E:/mem/a.wav", amb},
        {"E:/mem/e.wav", fx},
    };

    auto sample_at = [&](const format::AudioMix& mix, uint64_t ms) -> int16_t {
        auto m = Mixer::create_from_clips(game, mix, sources, total);
        int16_t pair[2]{};
        m->render_exact(ms * 48, pair, 1);
        return pair[0];
    };

    format::AudioMix base;
    base.music.push_back({"E:/mem/s.wav", 0, 0, 200, 0, 0, 100});
    base.ambience.push_back({"E:/mem/a.wav", 0, 200, 0, 0, 0, 0, 0, 100});
    base.effects.push_back({"E:/mem/e.wav", 50, 0, 0, 0, 0, 100}); // Active [50ms, 150ms)

    // Before one-shot: game(8000) + score(4000) + amb(2000) = 14000.
    CHECK(sample_at(base, 20) == 14000);
    // During one-shot: + fx(1000) = 15000.
    CHECK(sample_at(base, 80) == 15000);

    // Per-lane gains.
    auto gained = base;
    gained.score_lane.gain_percent = 50;     // 2000
    gained.ambience_lane.gain_percent = 200; // 4000
    gained.effects_lane.gain_percent = 300;  // 3000
    CHECK(sample_at(gained, 80) == 8000 + 2000 + 4000 + 3000);

    // Per-lane mute.
    auto muted = base;
    muted.score_lane.mute = true;
    CHECK(sample_at(muted, 80) == 8000 + 2000 + 1000);
    muted.ambience_lane.mute = true;
    CHECK(sample_at(muted, 80) == 8000 + 1000);
    muted.effects_lane.mute = true;
    CHECK(sample_at(muted, 80) == 8000);

    // Per-lane solo (silences game mix and non-soloed lanes).
    auto solo_score = base;
    solo_score.score_lane.solo = true;
    CHECK(sample_at(solo_score, 80) == 4000);

    auto solo_amb = base;
    solo_amb.ambience_lane.solo = true;
    CHECK(sample_at(solo_amb, 80) == 2000);

    auto solo_fx = base;
    solo_fx.effects_lane.solo = true;
    CHECK(sample_at(solo_fx, 20) == 0);
    CHECK(sample_at(solo_fx, 80) == 1000);

    auto solo_two = base;
    solo_two.score_lane.solo = true;
    solo_two.effects_lane.solo = true;
    CHECK(sample_at(solo_two, 80) == 5000);

    // Mute overrides solo.
    solo_score.score_lane.mute = true;
    CHECK(sample_at(solo_score, 80) == 0);

    // Per-lane ducking of game mix (effects lane ducks game by 50% when active).
    auto ducked = base;
    ducked.score_lane.mute = true;
    ducked.ambience_lane.mute = true;
    ducked.effects_lane.duck_game_percent = 50;
    // Before effect starts (20ms): game is unducked (8000).
    CHECK(sample_at(ducked, 20) == 8000);
    // 20ms into effect (70ms, past 10ms RMS window): game is ducked 50% -> 4000, plus fx 1000 = 5000!
    CHECK(sample_at(ducked, 70) == 5000);
    // 20ms after effect ends (170ms): game returns to 8000!
    CHECK(sample_at(ducked, 170) == 8000);
    // Muting effects lane stops ducking the game mix.
    ducked.effects_lane.mute = true;
    CHECK(sample_at(ducked, 70) == 8000);

    // Lane-level fade-in / fade-out.
    auto lane_fade = base;
    lane_fade.score_lane.solo = true;
    lane_fade.score_lane.fade_in_ms = 40;
    lane_fade.score_lane.fade_out_ms = 40;
    CHECK(sample_at(lane_fade, 0) == 0);
    CHECK(sample_at(lane_fade, 20) == 2000);
    CHECK(sample_at(lane_fade, 100) == 4000);
    CHECK(sample_at(lane_fade, 180) == 2000);
}

void test_old_project_files(const fs::path& dir) {
    // Hand-craft a VPRJ v1 file and a VPRJ v2 file to guarantee backward compatibility.
    auto append_u = [](format::Bytes& b, uint64_t v, unsigned n) {
        while (n--) { b.push_back(uint8_t(v & 0xFF)); v >>= 8; }
    };
    auto append_str = [&](format::Bytes& b, const std::string& s) {
        append_u(b, s.size(), 2);
        b.insert(b.end(), s.begin(), s.end());
    };
    auto finalize = [&](format::Bytes& b) {
        uint64_t h = 14695981039346656037ull;
        for (uint8_t byte : b) h = (h ^ byte) * 1099511628211ull;
        append_u(b, h, 8);
    };

    // VPRJ v1
    format::Bytes v1;
    v1.insert(v1.end(), {'V','P','R','J'});
    append_u(v1, 1, 2);
    append_str(v1, "Legacy V1");
    append_u(v1, 1, 2);
    append_str(v1, "take.vclip");
    append_u(v1, 5000, 8);
    append_u(v1, 0, 8);
    append_u(v1, 5000, 8);
    append_u(v1, 0, 2);
    finalize(v1);

    const auto v1_path = dir / L"legacy_v1.vproj";
    {
        std::ofstream f(v1_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(v1.data()), static_cast<std::streamsize>(v1.size()));
    }
    format::Project loaded_v1;
    std::string err;
    CHECK(format::load(v1_path, loaded_v1, err));
    CHECK(loaded_v1.name == "Legacy V1" && loaded_v1.clips.size() == 1);
    CHECK(!loaded_v1.audio.enabled() && loaded_v1.audio.score_lane.is_default());

    // VPRJ v2
    format::Bytes v2;
    v2.insert(v2.end(), {'V','P','R','J'});
    append_u(v2, 2, 2);
    append_str(v2, "Legacy V2");
    append_u(v2, 1, 2);
    append_str(v2, "take.vclip");
    append_u(v2, 5000, 8);
    append_u(v2, 500, 8);
    append_u(v2, 4500, 8);
    append_u(v2, 0, 2);
    append_u(v2, 1, 1); // duck_music = true
    append_u(v2, 1, 2); // 1 game_gain key
    append_u(v2, 0, 4);
    append_u(v2, 75, 4);
    append_u(v2, 1, 2); // 1 music track
    append_str(v2, "E:/Music/Legacy.wav");
    for (uint32_t v : {100u, 0u, 2000u, 50u, 50u, 80u}) append_u(v2, v, 4);
    finalize(v2);

    const auto v2_path = dir / L"legacy_v2.vproj";
    {
        std::ofstream f(v2_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(v2.data()), static_cast<std::streamsize>(v2.size()));
    }
    format::Project loaded_v2;
    CHECK(format::load(v2_path, loaded_v2, err));
    CHECK(loaded_v2.name == "Legacy V2" && loaded_v2.audio.duck_music);
    CHECK(loaded_v2.audio.game_gain.size() == 1 && loaded_v2.audio.game_gain[0].gain_percent == 75);
    CHECK(loaded_v2.audio.music.size() == 1 && loaded_v2.audio.music[0].file == "E:/Music/Legacy.wav");
    CHECK(loaded_v2.audio.score_lane.is_default() && loaded_v2.audio.ambience.empty() && loaded_v2.audio.effects.empty());

    // Upgrade to VPRJ v3, save and reload.
    loaded_v2.audio.ambience_lane = {70, false, false, 10, 20, 30};
    loaded_v2.audio.ambience.push_back({"E:/Audio/Wind.ogg", 0, 4000, 100, 900, 100, 25, 25, 90});
    loaded_v2.audio.effects.push_back({"E:/Audio/Boom.flac", 1200, 0, 0, 0, 50, 125});
    const auto v3_path = dir / L"upgraded_v3.vproj";
    CHECK(format::save(v3_path, loaded_v2, err));
    format::Project loaded_v3;
    CHECK(format::load(v3_path, loaded_v3, err));
    CHECK(loaded_v3.audio.ambience_lane == loaded_v2.audio.ambience_lane);
    CHECK(loaded_v3.audio.ambience.size() == 1 && loaded_v3.audio.ambience[0].loop_end_ms == 900);
    CHECK(loaded_v3.audio.effects.size() == 1 && loaded_v3.audio.effects[0].gain_percent == 125);
}

void test_decode_and_export(const fs::path& dir, const fs::path& ffmpeg) {
    // Write a 500ms WAV game track (left channel 440 Hz tone, right silent) and
    // a 300ms WAV source to transcode into FLAC, MP3, and OGG via FFmpeg.
    auto write_wav = [](const fs::path& p, const Clip& c) {
        std::ofstream f(p, std::ios::binary);
        CHECK(c.write_wave(f));
    };
    const auto game_wav = dir / L"game.wav";
    const auto score_src = dir / L"score_src.wav";
    const auto amb_src = dir / L"amb_src.wav";
    const auto fx_src = dir / L"fx_src.wav";
    const auto score_mp3 = dir / L"score.mp3";
    const auto amb_ogg = dir / L"amb.ogg";
    const auto fx_flac = dir / L"fx.flac";

    write_wav(game_wav, *make_sine_clip(rate, 220.0, 220.0, 12000.0)); // 1.0 s
    write_wav(score_src, *make_sine_clip(rate, 440.0, 440.0, 8000.0)); // 1.0 s
    write_wav(amb_src, *make_sine_clip(rate / 4, 330.0, 330.0, 6000.0)); // 250 ms loop source
    write_wav(fx_src, *make_sine_clip(rate / 5, 880.0, 880.0, 10000.0)); // 200 ms one-shot

    // Verify direct WAV decode first.
    Clip decoded;
    std::string err;
    CHECK(decode_file(game_wav, decoded, err, ffmpeg, false));
    CHECK(decoded.stereo.size() == rate * 2);
    CHECK(rms_window(decoded.stereo, 0, rate, 0) > 0.2);

    // Reject unsupported extension.
    const auto txt_path = dir / L"bad.txt";
    { std::ofstream f(txt_path); f << "not audio"; }
    CHECK(!decode_file(txt_path, decoded, err, ffmpeg, false));

    if (!ffmpeg.empty() && fs::is_regular_file(ffmpeg)) {
        CHECK(run_ffmpeg(ffmpeg, L"-y -v error -i \"" + score_src.native() + L"\" -c:a libmp3lame -b:a 192k \"" + score_mp3.native() + L"\""));
        CHECK(run_ffmpeg(ffmpeg, L"-y -v error -i \"" + amb_src.native() + L"\" -c:a libvorbis -q:a 5 \"" + amb_ogg.native() + L"\""));
        CHECK(run_ffmpeg(ffmpeg, L"-y -v error -i \"" + fx_src.native() + L"\" -c:a flac \"" + fx_flac.native() + L"\""));

        // Verify decoding FLAC, MP3, and OGG in-process through packaged libavformat/libavcodec/libswresample DLLs
        // (empty ffmpeg_hint proves no ffmpeg.exe subprocess fallback was needed when DLLs are present).
        for (const auto& p : {score_mp3, amb_ogg, fx_flac}) {
            Clip c;
#ifdef REPLAY_PICTURE_AVCODEC
            CHECK(decode_file(p, c, err, {}, false));
#else
            CHECK(decode_file(p, c, err, ffmpeg, false));
#endif
            CHECK(!c.stereo.empty());
            CHECK(rms_window(c.stereo, 0, c.stereo.size() / 2, 0) > 0.05);
        }

        // Two MP3 files joined into one: stereo at 48 kHz, then mono at 44.1 kHz, then stereo again.
        {
            const auto one = dir / L"joined_a.mp3", two = dir / L"joined_b.mp3", joined = dir / L"joined.mp3";
            const std::wstring bare = L" -write_xing 0 -id3v2_version 0 -c:a libmp3lame -b:a 128k \"";
            CHECK(run_ffmpeg(ffmpeg, L"-y -v error -i \"" + score_src.native() + L"\" -ac 2 -ar 48000" + bare + one.native() + L"\""));
            CHECK(run_ffmpeg(ffmpeg, L"-y -v error -i \"" + score_src.native() + L"\" -ac 1 -ar 44100" + bare + two.native() + L"\""));
            {
                std::ofstream out(joined, std::ios::binary);
                for (const auto& part : {one, two, one}) {
                    std::ifstream in(part, std::ios::binary);
                    out << in.rdbuf();
                }
            }
            Clip c;
            CHECK(decode_file(joined, c, err, ffmpeg, false));
            const auto frames = c.stereo.size() / 2;
            // 43 + 40 + 43 MP3 frames of 1152 samples, the middle ones at 44.1 kHz.
            CHECK(frames > rate * 309 / 100 && frames < rate * 313 / 100);
            for (uint64_t at : {rate / 2, rate * 3 / 2, rate * 5 / 2})
                for (unsigned channel : {0u, 1u}) CHECK(rms_window(c.stereo, at, rate / 5, channel) > 0.05);
        }

        // Export 1.0 second (60 frames @ 60 fps = 48000 frames) using all 3 lanes + game track.
        exporting::Settings settings;
        settings.ffmpeg = ffmpeg;
        settings.audioWav = game_wav;
        settings.frames = 60;
        settings.fpsNumerator = 60;
        settings.fpsDenominator = 1;
        settings.audio.score_lane = {100, false, false, 0, 0, 0};
        settings.audio.ambience_lane = {100, false, false, 0, 0, 0};
        settings.audio.effects_lane = {100, false, false, 0, 0, 50}; // ducks game 50% during one-shot
        settings.audio.music.push_back({score_mp3.u8string(), 0, 0, 1000, 0, 0, 100});
        settings.audio.ambience.push_back({amb_ogg.u8string(), 0, 1000, 0, 200, 40, 0, 0, 100});
        settings.audio.effects.push_back({fx_flac.u8string(), 400, 0, 0, 0, 0, 100});

        const auto mixed_out = dir / L"exported_mix.wav";
        exporting::render_mix_wave(settings, mixed_out);

        // Read back exported WAV and verify exact duration (48000 frames) and bit-for-bit match with Mixer preview!
        std::ifstream exported_stream(mixed_out, std::ios::binary);
        Clip exported_clip;
        CHECK(Clip::read_wave(exported_stream, exported_clip));
        CHECK(exported_clip.stereo.size() == rate * 2); // Exact 1.000 s duration!

        auto game_clip = std::make_shared<Clip>();
        CHECK(decode_file(game_wav, *game_clip, err, ffmpeg, true));
        auto preview_mixer = Mixer::create(game_clip, settings.audio, rate, ffmpeg, false);
        std::vector<int16_t> preview_pcm(rate * 2);
        preview_mixer->render(0.0, 1.0, preview_pcm.data(), rate);
        CHECK(preview_pcm == exported_clip.stereo); // Preview and export are bit-for-bit identical!

        // Level check: soloing the effects lane produces silence at 0..350ms and strong signal at 420..550ms.
        settings.audio.effects_lane.solo = true;
        const auto solo_out = dir / L"exported_solo_fx.wav";
        exporting::render_mix_wave(settings, solo_out);
        std::ifstream solo_stream(solo_out, std::ios::binary);
        Clip solo_clip;
        CHECK(Clip::read_wave(solo_stream, solo_clip));
        CHECK(solo_clip.stereo.size() == rate * 2);
        CHECK(rms_window(solo_clip.stereo, 0, 350 * 48, 0) == 0.0);
        CHECK(rms_window(solo_clip.stereo, 420 * 48, 120 * 48, 0) > 0.15);
        CHECK(rms_window(solo_clip.stereo, 700 * 48, 250 * 48, 0) == 0.0);

        // Level check: soloing ambience lane loops continuously past its 250ms source length all the way to 1000ms.
        settings.audio.effects_lane.solo = false;
        settings.audio.ambience_lane.solo = true;
        const auto amb_out = dir / L"exported_solo_amb.wav";
        exporting::render_mix_wave(settings, amb_out);
        std::ifstream amb_stream(amb_out, std::ios::binary);
        Clip amb_clip;
        CHECK(Clip::read_wave(amb_stream, amb_clip));
        CHECK(amb_clip.stereo.size() == rate * 2);
        CHECK(rms_window(amb_clip.stereo, 700 * 48, 250 * 48, 0) > 0.08); // Still looping cleanly at 700..950ms!
    }
}
} // namespace

// The page of finished films plays them with their sound; a silent film is no fault.
void test_film_sound(const fs::path& dir, const fs::path& ffmpeg) {
    if (ffmpeg.empty() || !fs::is_regular_file(ffmpeg)) return;
    const auto film = dir / L"film.mp4", silent = dir / L"silent.mp4";
    const std::wstring picture = L"-y -v error -f lavfi -i testsrc=size=64x64:rate=10:duration=1";
    CHECK(run_ffmpeg(ffmpeg, picture + L" -f lavfi -i sine=frequency=440:duration=1 -c:v mpeg4 -c:a aac -shortest \"" + film.native() + L"\""));
    CHECK(run_ffmpeg(ffmpeg, picture + L" -c:v mpeg4 \"" + silent.native() + L"\""));
    Clip sound;
    std::string error;
    if (!decode_film_sound(film, sound, error)) { CHECK(!error.empty()); return; } // built without the libraries
    CHECK(sound.stereo.size() / 2 > rate * 9 / 10 && sound.stereo.size() / 2 < rate * 11 / 10);
    CHECK(*std::max_element(sound.stereo.begin(), sound.stereo.end()) > 1000);
    CHECK(!decode_film_sound(silent, sound, error) && error.empty());
    CHECK(!decode_film_sound(dir / L"nowhere.mp4", sound, error) && !error.empty());
}

int main(int argc, char** argv) {
    const fs::path ffmpeg = argc > 1 ? fs::path(argv[1]) : fs::path{};
    const auto dir = fs::current_path() / ("audio-lanes-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        CHECK(fs::create_directory(dir));
        test_seek_equals_play();
        test_gain_mute_solo_ducking();
        test_old_project_files(dir);
        test_decode_and_export(dir, ffmpeg);
        test_film_sound(dir, ffmpeg);
        fs::remove_all(dir);
        std::cout << "audio lanes tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << " (test dir " << dir << ")\n";
        std::error_code ec;
        fs::remove_all(dir, ec);
        return 1;
    }
}
