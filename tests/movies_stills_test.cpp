// SPDX-License-Identifier: GPL-3.0-only
#include "replay/movies.hpp"
#include "replay/stills.hpp"
#include "replay/export.hpp"
#include "controller/recording_modules.hpp"
#include "picture/bc1.hpp"

#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using namespace replay;

namespace {

void check(bool ok, const std::string& msg) {
    if (!ok) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

void write_bytes(const fs::path& p, size_t count, char fill = 'x') {
    std::ofstream out(p, std::ios::binary);
    check(bool(out), "Could not create file: " + p.u8string());
    std::string data(count, fill);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    check(bool(out), "Could not write file: " + p.u8string());
}

void set_mtime_seconds_ago(const fs::path& p, int seconds_ago) {
    auto now = fs::file_time_type::clock::now();
    fs::last_write_time(p, now - std::chrono::seconds(seconds_ago));
}

movies::Frame make_solid_frame(unsigned w, unsigned h, uint8_t r, uint8_t g, uint8_t b) {
    movies::Frame f{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
    for (size_t i = 0; i < f.rgba.size(); i += 4) {
        f.rgba[i + 0] = r;
        f.rgba[i + 1] = g;
        f.rgba[i + 2] = b;
        f.rgba[i + 3] = 255;
    }
    return f;
}

movies::Frame make_quadrant_frame(unsigned w, unsigned h, uint8_t shift = 0) {
    movies::Frame f{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const bool right = x >= w / 2;
            const bool bottom = y >= h / 2;
            uint8_t r = 0, g = 0, b = 0;
            if (!right && !bottom) { r = static_cast<uint8_t>(220 - shift); g = 40; b = 30; }
            else if (right && !bottom) { r = 30; g = static_cast<uint8_t>(210 - shift); b = 50; }
            else if (!right && bottom) { r = 40; g = 60; b = static_cast<uint8_t>(230 - shift); }
            else { r = static_cast<uint8_t>(200 - shift); g = 180; b = 40; }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            f.rgba[idx + 0] = r;
            f.rgba[idx + 1] = g;
            f.rgba[idx + 2] = b;
            f.rgba[idx + 3] = 255;
        }
    }
    return f;
}

void write_synthetic_vclip(const fs::path& path, unsigned w, unsigned h,
                           const std::vector<std::pair<uint64_t, movies::Frame>>& frames,
                           uint32_t duration_ms, const std::vector<format::Cue>& cues = {}) {
    format::Track pict{picture::Clip::tag, 1, {}};
    auto put = [&](uint64_t v, unsigned bytes) {
        while (bytes--) { pict.payload.push_back(static_cast<uint8_t>(v)); v >>= 8; }
    };
    put(w, 4);
    put(h, 4);
    put(static_cast<uint64_t>(duration_ms) * 1000, 8);
    put(frames.size(), 4);
    for (const auto& [pts_us, f] : frames) {
        auto blocks = picture::bc1::encode(f.rgba, w, h, false);
        put(pts_us, 8);
        pict.payload.insert(pict.payload.end(), blocks.begin(), blocks.end());
    }
    format::Clip clip{duration_ms, {std::move(pict)}};
    if (!cues.empty()) format::store_cues(clip.tracks, cues);
    std::string err;
    check(format::save(path, clip, err), "format::save failed: " + err);
}

int run_process_wait(const fs::path& exe, const std::wstring& args) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

void run_browser_tests() {
    const auto base = fs::current_path() / ("movies-browser-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { std::error_code e; fs::remove_all(dir, e); }
    } cleanup{base};

    const auto exportDir = base / L"exports";
    std::vector<movies::Entry> entries;
    std::string err;

    // Missing directory is an empty gallery.
    check(movies::list(exportDir, entries, err), "Missing export folder should succeed: " + err);
    check(entries.empty(), "Missing export folder should return 0 entries");

    fs::create_directories(exportDir);
    const auto alpha = exportDir / L"alpha.mkv";
    const auto zebra = exportDir / L"Zebra.mp4";
    const auto middle = exportDir / L"middle.mov";
    const auto seqDir = exportDir / L"Seq-01";
    const auto hiddenDir = exportDir / L".replay-export-999";
    const auto emptyDir = exportDir / L"empty-folder";
    const auto noteFile = exportDir / L"notes.txt";
    const auto outsideFile = base / L"outside.mp4";

    write_bytes(alpha, 1024);
    write_bytes(zebra, 8192);
    write_bytes(middle, 4096);
    write_bytes(noteFile, 128);
    write_bytes(outsideFile, 256);

    fs::create_directories(seqDir);
    fs::create_directories(hiddenDir);
    fs::create_directories(emptyDir);
    auto red = make_solid_frame(32, 18, 240, 20, 10);
    auto blue = make_solid_frame(32, 18, 15, 30, 245);
    check(movies::write_png(seqDir / L"000001.png", red.rgba.data(), red.width, red.height, err),
          "write_png 1 failed: " + err);
    check(movies::write_png(seqDir / L"000002.png", blue.rgba.data(), blue.width, blue.height, err),
          "write_png 2 failed: " + err);
    check(movies::write_png(hiddenDir / L"000001.png", red.rgba.data(), red.width, red.height, err),
          "write_png hidden failed: " + err);

    set_mtime_seconds_ago(alpha, 300);
    set_mtime_seconds_ago(middle, 200);
    set_mtime_seconds_ago(seqDir, 100);
    set_mtime_seconds_ago(zebra, 10);

    check(movies::list(exportDir, entries, err, true, 10), "movies::list failed: " + err);
    check(entries.size() == 4, "Expected 4 finished exports, got " + std::to_string(entries.size()));

    // Default order: newest first (Zebra, Seq-01, middle, alpha).
    check(entries[0].name == "Zebra.mp4", "Expected Zebra.mp4 newest");
    check(entries[1].name == "Seq-01", "Expected Seq-01 second newest");
    check(entries[2].name == "middle.mov", "Expected middle.mov third newest");
    check(entries[3].name == "alpha.mkv", "Expected alpha.mkv oldest");

    // Check PNG sequence metadata and playback.
    const auto& seq = entries[1];
    check(seq.kind == movies::Kind::png_sequence, "Seq-01 kind mismatch");
    check(seq.frame_count == 2, "Seq-01 frame_count mismatch");
    check(seq.width == 32 && seq.height == 18, "Seq-01 dimensions mismatch");
    check(std::abs(seq.duration_seconds - 0.2) < 1e-6, "Seq-01 duration mismatch");
    check(seq.playable, "PNG sequence should be playable");
    check(!seq.date_text.empty(), "Expected formatted date");
    check(seq.bytes > 0, "Expected non-zero PNG sequence byte total");

    movies::Player player;
    check(player.open(seqDir, err, 10), "Player::open PNG sequence failed: " + err);
    check(player.is_open() && player.source_width() == 32 && player.source_height() == 18,
          "Player metadata mismatch");
    movies::Frame decoded;
    bool changed = false;
    check(player.read_at(0.0, decoded, changed, err) && changed, "read_at 0 failed: " + err);
    check(decoded.width == 32 && decoded.height == 18 && decoded.rgba[0] == 240 && decoded.rgba[2] == 10,
          "Frame 0 pixel mismatch");
    check(player.read_at(0.15, decoded, changed, err) && changed, "read_at 0.15 failed: " + err);
    check(decoded.rgba[0] == 15 && decoded.rgba[2] == 245, "Frame 1 pixel mismatch");
    player.close();

    // Test sorting modes.
    movies::sort(entries, movies::SortOrder::name);
    check(entries[0].name == "alpha.mkv" && entries[1].name == "middle.mov" &&
          entries[2].name == "Seq-01" && entries[3].name == "Zebra.mp4",
          "Name sort mismatch");

    movies::sort(entries, movies::SortOrder::largest);
    check(entries[0].name == "Zebra.mp4" && entries[1].name == "middle.mov",
          "Largest sort mismatch");

    entries[0].duration_seconds = 1.5;
    entries[1].duration_seconds = 5.0;
    entries[2].duration_seconds = 3.0;
    entries[3].duration_seconds = 0.5;
    movies::sort(entries, movies::SortOrder::longest);
    check(entries[0].duration_seconds == 5.0 && entries[1].duration_seconds == 3.0 &&
          entries[2].duration_seconds == 1.5 && entries[3].duration_seconds == 0.5,
          "Longest sort mismatch");

    movies::sort(entries, movies::SortOrder::newest);
    check(entries[0].name == "Zebra.mp4" && entries[3].name == "alpha.mkv", "Newest sort mismatch");

    // Deletion safety checks.
    check(!movies::remove(exportDir, outsideFile, err), "Must refuse deleting outside export folder");
    check(!movies::remove(exportDir, exportDir / L".." / L"outside.mp4", err),
          "Must refuse .. traversal deletion");
    check(!movies::remove(exportDir, hiddenDir, err), "Must refuse deleting hidden folder");
    check(!movies::remove(exportDir, noteFile, err), "Must refuse deleting non-movie file");
    check(!movies::remove(exportDir, emptyDir, err), "Must refuse deleting empty non-sequence folder");
    check(fs::exists(outsideFile) && fs::exists(noteFile) && fs::exists(hiddenDir),
          "Refused targets must survive");

    // Legitimate deletions (movie file and PNG sequence folder).
    check(movies::remove(exportDir, alpha, err), "Deleting alpha.mkv failed: " + err);
    check(!fs::exists(alpha), "alpha.mkv should be deleted");
    const auto keepsake = seqDir / L"holiday.txt";
    { std::ofstream f(keepsake); f << "not ours"; }
    check(!movies::remove(exportDir, seqDir, err) && fs::exists(keepsake),
          "Must refuse deleting a folder that holds other files");
    fs::remove(keepsake);
    { std::ofstream f(seqDir / L"audio.wav"); f << "ours"; }
    check(movies::remove(exportDir, seqDir, err), "Deleting Seq-01 failed: " + err);
    check(!fs::exists(seqDir), "Seq-01 directory should be deleted");

    check(movies::list(exportDir, entries, err, false), "Re-list failed: " + err);
    check(entries.size() == 2, "Expected 2 entries after deletions");
    std::cout << "movies_browser passed\n";
}

uint64_t g_epoch = 1;
uint64_t query_epoch() { return g_epoch; }

void run_still_parity_tests(const fs::path& ffmpeg) {
    const auto base = fs::current_path() / ("still-parity-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { std::error_code e; fs::remove_all(dir, e); }
    } cleanup{base};

    const auto clipsDir = base / L"clips";
    const auto stillsDir = base / L"stills";
    const auto exportsDir = base / L"exports";
    fs::create_directories(clipsDir);
    fs::create_directories(exportsDir);

    const unsigned w = 64, h = 48;
    const auto f0 = make_quadrant_frame(w, h, 0);
    const auto f1 = make_quadrant_frame(w, h, 40);
    const auto f2 = make_quadrant_frame(w, h, 80);
    const auto clipA = clipsDir / L"synth-a.vclip";
    write_synthetic_vclip(clipA, w, h, {{0, f0}, {100000, f1}, {200000, f2}}, 300);

    // Second narrower clip for multi-clip project letterbox + dissolve test.
    const auto clipB = clipsDir / L"synth-b.vclip";
    const auto fBlue = make_solid_frame(32, 48, 20, 40, 240);
    write_synthetic_vclip(clipB, 32, 48, {{0, fBlue}}, 200);

    namespace ui = replay_editor::ui;
    auto runExport = [&](const ui::Snapshot& snap, ui::Action action, exporting::Codec codec,
                         const fs::path& outputPath) {
        controller::RecordingModules mods(clipsDir, query_epoch);
        ui::Command cmd{action};
        cmd.clip = snap.activeClip;
        cmd.project = snap.activeProject;
        auto plan = mods.playback_export(cmd, snap, 60);
        check(plan.has_value(), "playback_export returned empty");

        exporting::Settings settings;
        settings.openPictures = std::move(plan->openPictures);
        settings.ffmpeg = ffmpeg;
        settings.output = outputPath;
        settings.fpsNumerator = 60;
        settings.fpsDenominator = 1;
        settings.frames = (plan->duration_us * 60 + 999999) / 1000000;
        settings.codec = codec;
        settings.grade = snap.exportGrade;
        settings.framesGraded = plan->graded;

        exporting::Session session(std::move(settings), std::move(plan->clock));
        const auto deadline = GetTickCount64() + 30000;
        while (GetTickCount64() < deadline) {
            session.poll();
            const auto p = session.progress();
            if (p.phase == exporting::Phase::Complete) return;
            check(p.phase != exporting::Phase::Failed && p.phase != exporting::Phase::Cancelled,
                  "Export failed: " + p.detail);
            Sleep(1);
        }
        check(false, "Export timed out");
    };

    auto maxChannelDiff = [](const movies::Frame& a, const movies::Frame& b) -> int {
        check(a.width == b.width && a.height == b.height && a.rgba.size() == b.rgba.size(),
              "Frame dimension mismatch");
        int maxDiff = 0;
        for (size_t i = 0; i < a.rgba.size(); ++i) {
            if ((i & 3) == 3) continue; // compare RGB
            const int d = std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
            if (d > maxDiff) maxDiff = d;
        }
        return maxDiff;
    };

    // --- Test A: Original look, single clip at t = 0.15s (frame index 9 at 60 fps) -> exact equality ---
    {
        ui::Snapshot snap;
        snap.clips = {{1, "synth-a.vclip", 0.3}};
        snap.activeClip = 1;
        snap.trimStartSeconds = 0.0;
        snap.trimEndSeconds = 0.3;
        snap.playheadSeconds = 0.15;
        snap.exportGrade = {fx::Look::original, 1.0f};

        stills::Result stillRes;
        std::string err;
        check(stills::save_still(clipsDir, stillsDir, snap, stillRes, err),
              "save_still (original) failed: " + err);
        check(stillRes.width == w && stillRes.height == h && fs::is_regular_file(stillRes.path),
              "Still output dimensions or file missing");

        const auto pngSeqOut = exportsDir / L"orig-seq";
        runExport(snap, ui::Action::exportClip, exporting::Codec::Png, pngSeqOut);

        movies::Frame stillImg, exportImg;
        check(movies::read_png(stillRes.path, stillImg, err), "read_png still failed: " + err);
        // Frame index 9 (0-based) => 000010.png (1-based FFmpeg %06d.png), pts = 9/60 = 0.15s.
        check(movies::read_png(pngSeqOut / L"000010.png", exportImg, err),
              "read_png export frame failed: " + err);
        const int diff = maxChannelDiff(stillImg, exportImg);
        check(diff == 0, "Original still vs export expected exact 0 diff, got " + std::to_string(diff));
    }

    // --- Test B: Warm SDR filter (80%) + ToBlack fade + Title cue at t = 0.15s ---
    {
        ui::Snapshot snap;
        snap.clips = {{1, "synth-a.vclip", 0.3}};
        snap.activeClip = 1;
        snap.trimStartSeconds = 0.0;
        snap.trimEndSeconds = 0.3;
        snap.playheadSeconds = 0.15;
        snap.exportGrade = {fx::Look::warm, 0.8f};
        snap.cues = {
            {format::CueKind::toBlack, 0, 300, ""},
            {format::CueKind::title, 0, 300, "STILL"}
        };

        stills::Result stillRes;
        std::string err;
        check(stills::save_still(clipsDir, stillsDir, snap, stillRes, err),
              "save_still (graded+cues) failed: " + err);

        const auto mkvOut = exportsDir / L"graded.mkv";
        runExport(snap, ui::Action::exportClip, exporting::Codec::Ffv1, mkvOut);

        const auto extractedPng = base / L"graded-frame10.png";
        const int rc = run_process_wait(ffmpeg,
            L"-v error -y -i \"" + mkvOut.wstring() + L"\" -vf select=eq(n\\,9) -vframes 1 \"" +
            extractedPng.wstring() + L"\"");
        check(rc == 0 && fs::is_regular_file(extractedPng), "ffmpeg extract frame 9 failed");

        movies::Frame stillImg, exportImg;
        check(movies::read_png(stillRes.path, stillImg, err), "read_png graded still failed: " + err);
        check(movies::read_png(extractedPng, exportImg, err), "read_png graded export failed: " + err);
        // FFmpeg lut3d uses a 33x33x33 trilinear cube vs direct fx::gradeColor; max diff <= 2 LSB.
        const int diff = maxChannelDiff(stillImg, exportImg);
        check(diff <= 2, "Graded+composed still vs export exceeded tolerance 2, got " + std::to_string(diff));

        // Verify probing and playing the real exported MKV when FFmpeg DLLs are available.
        if (movies::decoder_available()) {
            movies::Entry probed;
            probed.path = mkvOut;
            probed.name = mkvOut.filename().u8string();
            probed.kind = movies::Kind::movie;
            movies::Frame thumb;
            check(movies::probe(mkvOut, probed, &thumb),
                  "movies::probe on graded.mkv failed: " + probed.unplayable_reason);
            check(probed.playable && probed.width == w && probed.height == h && probed.duration_seconds > 0.1,
                  "Probed MKV metadata mismatch");
            check(thumb.width == w && thumb.height == h && !thumb.rgba.empty(),
                  "Probed MKV thumbnail missing");

            movies::Player player;
            check(player.open(mkvOut, err), "Player::open on graded.mkv failed: " + err);
            movies::Frame decoded;
            bool changed = false;
            check(player.read_at(0.15, decoded, changed, err) && decoded.width == w && decoded.height == h,
                  "Player::read_at on graded.mkv failed: " + err);
            player.close();
        }
    }

    // --- Test C: Multi-clip project with dissolve into second narrower clip ---
    {
        ui::Snapshot snap;
        snap.clips = {{1, "synth-a.vclip", 0.3}, {2, "synth-b.vclip", 0.2}};
        snap.projects = {{10, "Project 1"}};
        snap.activeProject = 10;
        snap.segments = {
            {100, 1, "synth-a.vclip", 0.0, 0.2},
            {101, 2, "synth-b.vclip", 0.0, 0.2}
        };
        snap.activeSegment = 100;
        snap.activeClip = 1;
        snap.playheadSeconds = 0.15;
        snap.exportGrade = {fx::Look::original, 1.0f};
        snap.cues = {{format::CueKind::dissolve, 100, 200, ""}};

        stills::Result stillRes;
        std::string err;
        check(stills::save_still(clipsDir, stillsDir, snap, stillRes, err),
              "save_still (project dissolve) failed: " + err);

        const auto projSeq = exportsDir / L"proj-seq";
        runExport(snap, ui::Action::exportProject, exporting::Codec::Png, projSeq);

        movies::Frame stillImg, exportImg;
        check(movies::read_png(stillRes.path, stillImg, err), "read_png project still failed: " + err);
        check(movies::read_png(projSeq / L"000010.png", exportImg, err),
              "read_png project export frame failed: " + err);
        const int diff = maxChannelDiff(stillImg, exportImg);
        check(diff == 0, "Project dissolve still vs export expected 0 diff, got " + std::to_string(diff));
    }

    // --- Test D: Saving a still at a disarmed gap must fail loudly instead of writing silent black ---
    {
        const auto clipGap = clipsDir / L"synth-gap.vclip";
        write_synthetic_vclip(clipGap, w, h, {{150000, f0}}, 300);
        ui::Snapshot snap;
        snap.clips = {{3, "synth-gap.vclip", 0.3}};
        snap.activeClip = 3;
        snap.trimStartSeconds = 0.0;
        snap.trimEndSeconds = 0.3;
        snap.playheadSeconds = 0.05; // inside [0, 0.15s) gap
        stills::Result stillRes;
        std::string err;
        check(!stills::save_still(clipsDir, stillsDir, snap, stillRes, err),
              "save_still at disarmed gap must refuse instead of writing silent black");
        check(err.find("No recorded picture") != std::string::npos,
              "Unexpected error for disarmed-gap still: " + err);
        check(stillRes.path.empty(), "Failed still must not produce a file path");
    }

    std::cout << "still_export_parity passed (original diff=0, graded+cues diff<=2, project dissolve diff=0)\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring_view(argv[1]) == L"browser") {
        run_browser_tests();
        return 0;
    }
    if (argc >= 3 && std::wstring_view(argv[1]) == L"parity") {
        run_still_parity_tests(fs::path(argv[2]));
        return 0;
    }
    std::cerr << "Usage: movies_stills_test browser | parity <ffmpeg.exe>\n";
    return 2;
}
