// SPDX-License-Identifier: GPL-3.0-only
// Exports of made-up pictures under bad conditions. Pass an absolute ffmpeg.exe with ffprobe.exe
// beside it, and a mode. No graphics card is asked for anything.
#include "replay/export.hpp"
#include "color/sdr_row.h"
#include "controller/export_timing.hpp"
#include "controller/export_worker.hpp"
#include "export/encoder_process.hpp"
#include "export/shutter.hpp"
#include <chrono>
#include <cstdio>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>
using namespace replay::exporting;
namespace fs = std::filesystem;
namespace {
fs::path ffmpeg, root;
void check(bool ok, const std::string& what) { if (!ok) throw std::runtime_error(what); }
#define CHECK(x) check((x), std::string(#x) + " (line " + std::to_string(__LINE__) + ")")

std::string run(const std::wstring& tool, const std::wstring& args) {
    const std::wstring line = L"\"\"" + (ffmpeg.parent_path() / tool).wstring() + L"\" -v error " + args + L"\"";
    FILE* pipe = _wpopen(line.c_str(), L"rb");
    check(pipe != nullptr, "Cannot start a tool");
    std::string out;
    char block[65536];
    for (size_t n; (n = fread(block, 1, sizeof(block), pipe)) > 0;) out.append(block, n);
    check(_pclose(pipe) == 0, "A tool refused the file");
    return out;
}
std::map<std::string, std::string> probe(const fs::path& file, const wchar_t* stream = L"v:0") {
    std::map<std::string, std::string> out;
    std::istringstream text(run(L"ffprobe.exe", L"-count_frames -select_streams " + std::wstring(stream) +
        L" -show_entries stream=codec_name,codec_tag_string,width,height,nb_read_frames,duration,start_time,r_frame_rate,pix_fmt"
        L" -of default=nw=1 " + quote(file.native())));
    for (std::string row; std::getline(text, row);) {
        while (!row.empty() && row.back() == '\r') row.pop_back();
        const auto at = row.find('=');
        if (at != std::string::npos) out[row.substr(0, at)] = row.substr(at + 1);
    }
    return out;
}
std::string gray(const fs::path& file, const std::wstring& filter, const std::wstring& input = {}) {
    return run(L"ffmpeg.exe", input + L" -i " + quote(file.native()) + L" -an -fps_mode passthrough -vf " + quote(filter) +
        L" -f rawvideo -pix_fmt gray pipe:1");
}
std::vector<int16_t> sound(const fs::path& file) {
    const auto bytes = run(L"ffmpeg.exe", L"-i " + quote(file.native()) + L" -vn -f s16le -ac 1 -ar 48000 pipe:1");
    std::vector<int16_t> out(bytes.size() / 2);
    std::memcpy(out.data(), bytes.data(), out.size() * 2);
    return out;
}
void wave(const fs::path& file, double seconds, const std::function<bool(double)>& on) {
    replay::audio::Clip clip;
    clip.stereo.resize(size_t(seconds * 48000) * 2);
    for (size_t i = 0; i < clip.stereo.size() / 2; ++i) {
        const double t = i / 48000.;
        const auto v = on(t) ? int16_t(20000 * std::sin(t * 6283.185307)) : int16_t(0);
        clip.stereo[i * 2] = clip.stereo[i * 2 + 1] = v;
    }
    std::ofstream out(file, std::ios::binary);
    check(clip.write_wave(out), "wave");
}
// The first moment of each stretch of sound.
std::vector<double> beeps(const std::vector<int16_t>& pcm) {
    std::vector<double> out;
    size_t quiet = 48000;
    for (size_t i = 0; i < pcm.size(); ++i) {
        if (std::abs(pcm[i]) > 3000) { if (quiet > 4800) out.push_back(i / 48000.); quiet = 0; }
        else ++quiet;
    }
    return out;
}
Settings base(const fs::path& output, unsigned w, unsigned h, uint64_t frames,
              std::function<void(uint64_t, std::vector<uint8_t>&)> draw = {}) {
    Settings s;
    s.ffmpeg = ffmpeg;
    s.output = output;
    s.frames = frames;
    s.codec = Codec::H264Cpu;
    s.quality = Quality::low;
    if (!draw) draw = [w, h](uint64_t us, std::vector<uint8_t>& p) {
        p.resize(size_t(w) * h * 4);
        for (size_t i = 0; i < p.size(); i += 4) {
            p[i] = uint8_t(i / 64 + us / 20000);
            p[i + 1] = uint8_t(i / 4 / w);
            p[i + 2] = uint8_t(us / 5000);
            p[i + 3] = 255;
        }
    };
    s.openPictures = [w, h, draw](const fs::path&, fs::path&) { return PictureInput{w, h, draw}; };
    return s;
}
Clock freeClock(unsigned* releases = nullptr) {
    return {[] { return true; }, [](unsigned, unsigned) { return true; }, [releases] { if (releases) ++*releases; }};
}
Progress finish(Session& session, const std::function<void(Session&, const Progress&)>& each = {}) {
    for (;;) {
        session.poll();
        const auto p = session.progress();
        if (p.phase != Phase::Capturing && p.phase != Phase::Encoding) return p;
        if (each) each(session, p);
        if (p.phase == Phase::Encoding) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}
Progress make(Settings s, const std::function<void(Session&, const Progress&)>& each = {}) {
    unsigned releases = 0;
    Session session(std::move(s), freeClock(&releases));
    const auto p = finish(session, each);
    check(releases == 1, "The clock was not given back exactly once: " + p.detail);
    return p;
}
void nothingLeft(const fs::path& directory) {
    for (const auto& e : fs::directory_iterator(longPath(directory)))
        check(e.path().filename().native().find(L".replay-export-") != 0, "A working folder was left behind");
}
bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void encoders() {
    const auto first = [](Codec c, unsigned w, unsigned h) { return encoderCandidates(c, w, h).front(); };
    using List = std::vector<Codec>;
    CHECK((encoderCandidates(Codec::H264Nvenc, 1920, 1080) ==
           List{Codec::H264Nvenc, Codec::H264Amf, Codec::H264Qsv, Codec::H264Cpu, Codec::H264Windows}));
    CHECK((encoderCandidates(Codec::Av1Amf, 3840, 2160) ==
           List{Codec::Av1Amf, Codec::Av1Nvenc, Codec::Av1Qsv, Codec::Av1Cpu, Codec::H264Cpu, Codec::H264Windows}));
    CHECK(first(Codec::H264Nvenc, 5120, 1440) == Codec::HevcNvenc);
    CHECK(first(Codec::H264Nvenc, 64, 64) == Codec::H264Cpu);
    CHECK((encoderCandidates(Codec::Ffv1, 1920, 1080) == List{Codec::Ffv1}));
    // A PC without any film encoder in its card.
    auto s = base(root / L"no card.mp4", 320, 180, 60);
    s.codec = Codec::H264Nvenc;
    std::vector<Codec> asked;
    s.encoderWorks = [&](Codec c) { asked.push_back(c); return c == Codec::H264Cpu; };
    auto p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    CHECK((asked == List{Codec::H264Nvenc, Codec::H264Amf, Codec::H264Qsv, Codec::H264Cpu}));
    CHECK(contains(p.note, "could not encode with NVIDIA H.264") && contains(p.note, "processor"));
    CHECK(p.encoder == "H.264 on the processor" && p.file == s.output);
    CHECK(probe(s.output)["nb_read_frames"] == "60");
    // An encoder that starts and then dies: the film begins again with the next one.
    // The runner hides the NVIDIA card (CUDA_VISIBLE_DEVICES=-1), so the real one refuses.
    s = base(root / L"dies.mp4", 320, 180, 60);
    s.codec = Codec::HevcNvenc;
    s.encoderWorks = [](Codec c) { return c == Codec::HevcNvenc || c == Codec::HevcCpu; };
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    auto info = probe(s.output);
    CHECK(info["nb_read_frames"] == "60" && info["codec_name"] == "hevc" && info["codec_tag_string"] == "hvc1");
    CHECK(contains(p.note, "NVIDIA HEVC"));
    // The real question, asked to the packed program.
    s = base(root / L"asked.mp4", 320, 180, 30);
    s.codec = Codec::H264Nvenc;
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    std::cout << "This PC without its NVIDIA card: " << p.encoder << "\n";
    CHECK(probe(s.output)["nb_read_frames"] == "30");
    // Windows' own encoder is the last resort of a package without the free ones.
    s = base(root / L"windows.mp4", 640, 360, 30);
    s.encoderWorks = [](Codec c) { return c == Codec::H264Windows; };
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    CHECK(probe(s.output)["codec_name"] == "h264");
    // Nothing at all: a sentence, no film, no crash.
    s = base(root / L"none.mp4", 320, 180, 30);
    s.encoderWorks = [](Codec) { return false; };
    p = make(s);
    CHECK(p.phase == Phase::Failed && contains(p.detail, "No film encoder works on this PC"));
    CHECK(!fs::exists(s.output));
    nothingLeft(root);
}

void drive() {
    // Full before the start.
    auto s = base(root / L"small.mp4", 320, 180, 30);
    s.freeBytes = [](const fs::path&) { return uint64_t(100) << 20; };
    bool refused = false;
    try { Session session(s, freeClock()); } catch (const std::exception& e) { refused = contains(e.what(), "Only 100 MB free on drive"); }
    CHECK(refused);
    // Filling up on the way, with sound: the first part stays, picture and sound equally long.
    wave(root / L"tone.wav", 40, [](double) { return true; });
    s = base(root / L"full.mp4", 320, 180, 2400);
    s.audioWav = root / L"tone.wav";
    bool full = false;
    s.freeBytes = [&](const fs::path&) { return full ? uint64_t(100) << 20 : uint64_t(1) << 40; };
    auto p = make(s, [&](Session&, const Progress& now) {
        if (now.frames >= 600) full = true;
        if (now.frames >= 600 && now.frames < 900) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
    CHECK(p.phase == Phase::Failed);
    check(contains(p.detail, "almost full") && contains(p.detail, "_unfinished.mp4"), p.detail);
    CHECK(p.file == root / L"full_unfinished.mp4" && !fs::exists(s.output));
    const double picture = std::stod(probe(p.file)["duration"]), tone = std::stod(probe(p.file, L"a:0")["duration"]);
    std::cout << "kept picture " << picture << " s, sound " << tone << " s: " << p.detail << "\n";
    CHECK(picture >= 10 && picture < 39);
    CHECK(tone <= picture + .1);
    // The encoder's own message.
    CHECK(explainEncoder("[out#0/mp4 @ 0000] Error writing trailer: No space left on device\r\n") == "The drive is full.");
    CHECK(explainEncoder("[a @ 1] [b @ 2] Unknown encoder 'x'\n") == "FFmpeg stopped: Unknown encoder 'x'");
    nothingLeft(root);
}

void ending() {
    // The world went away: keep the part, name the reason.
    auto s = base(root / L"stop.mp4", 320, 180, 1200);
    auto p = make(s, [](Session& session, const Progress& now) { if (now.frames == 300) session.requestStop("The scene was closed."); });
    CHECK(p.phase == Phase::Failed && p.detail.find("The scene was closed. The first 0:05 min were kept as") == 0);
    CHECK(probe(p.file)["nb_read_frames"] == "300");
    // The player's own wish leaves nothing.
    s = base(root / L"cancel.mp4", 320, 180, 1200);
    p = make(s, [](Session& session, const Progress& now) { if (now.frames == 300) session.requestCancel(); });
    CHECK(p.phase == Phase::Cancelled && !fs::exists(root / L"cancel_unfinished.mp4") && !fs::exists(s.output));
    // A film nobody expected took the name meanwhile: both survive.
    s = base(root / L"taken.mp4", 320, 180, 60);
    p = make(s, [&](Session&, const Progress& now) { if (now.frames == 10) std::ofstream(root / L"taken.mp4") << "other"; });
    CHECK(p.phase == Phase::Complete && p.file == root / L"taken_2.mp4");
    CHECK(fs::file_size(root / L"taken.mp4") == 5 && probe(p.file)["nb_read_frames"] == "60");
    // The worker as the game drives it: told again and again that the scene is gone.
    const auto drive = [&](const wchar_t* name, uint64_t frames, Phase from) {
        replay::controller::ExportWorker worker;
        replay::controller::ExportPlan plan;
        plan.settings = base(root / L"made by it" / name, 320, 180, frames);
        plan.clock = freeClock();
        plan.createOutputDirectory = true;
        CHECK(worker.start(std::move(plan)));
        Progress now{};
        const auto limit = GetTickCount64() + 60000;
        while (GetTickCount64() < limit) {
            if (worker.progress(now)) {
                if (now.phase != Phase::Capturing && now.phase != Phase::Encoding) return now;
                if (now.phase == from && now.frames >= 60) worker.stop("The scene was closed.");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("The worker never came to an end");
    };
    p = drive(L"early.mp4", 20000, Phase::Capturing);
    check(p.phase == Phase::Failed && p.file.filename() == L"early_unfinished.mp4",
          "Stopped early: phase " + std::to_string(int(p.phase)) + ", frames " + std::to_string(p.frames) + ", " + p.detail);
    CHECK(std::stoi(probe(p.file)["nb_read_frames"]) >= 60);
    p = drive(L"late.mp4", 600, Phase::Encoding); // Every frame is in: the film is finished all the same.
    check(p.phase == Phase::Complete, p.detail);
    CHECK(probe(p.file)["nb_read_frames"] == "600");
    // Time left: known soon, and it shrinks.
    s = base(root / L"time.mp4", 320, 180, 300);
    int64_t early = -1, late = -1;
    p = make(s, [&](Session&, const Progress& now) {
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
        if (now.frames == 200) early = now.remainingMs;
        if (now.frames == 290) late = now.remainingMs;
    });
    CHECK(p.phase == Phase::Complete && early > 500 && early < 10000 && late >= 0 && late < early);
    nothingLeft(root);
}

void longPaths() {
    auto deep = root;
    for (int i = 0; i < 6; ++i) deep /= L"a folder with 100% long names for films " + std::to_wstring(i);
    CHECK(deep.native().size() > 260);
    CHECK(makeDirectories(deep));
    auto s = base(deep / L"film.mp4", 320, 180, 60);
    s.grade.look = replay::fx::Look::noir;
    s.grade.intensity = 1;
    auto p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    CHECK(fs::file_size(longPath(s.output)) > 1000);
    fs::copy_file(longPath(s.output), root / L"copy.mp4");
    CHECK(probe(root / L"copy.mp4")["nb_read_frames"] == "60");
    s = base(deep / L"pictures", 320, 180, 3);
    s.codec = Codec::Png;
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    CHECK(fs::exists(longPath(s.output / L"000003.png")));
    nothingLeft(deep);
    fs::remove_all(fs::path(LR"(\\?\)" + root.native()));
}

// The other process of powerCut(): a long export that never ends by itself.
int endless(const fs::path& output) {
    auto s = base(output, 320, 180, 100000);
    s.audioWav = output.parent_path() / L"cut.wav";
    Session session(s, freeClock());
    finish(session, [](Session&, const Progress&) { std::this_thread::sleep_for(std::chrono::milliseconds(4)); });
    return 0;
}
void powerCut() {
    wave(root / L"cut.wav", 60, [](double t) { return t - std::floor(t) < .1; });
    // Exporter and encoder end in the same instant, without a goodbye.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    wchar_t self[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    std::wstring line = quote(self) + L" " + quote(ffmpeg.native()) + L" endless " + quote((root / L"My film.mp4").native());
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    CHECK(AssignProcessToJobObject(job, pi.hProcess));
    ResumeThread(pi.hThread);
    Sleep(9000);
    CHECK(WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);
    CHECK(recoverUnfinished(root).empty()); // Still at work: hands off.
    TerminateJobObject(job, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(job);
    Sleep(300);
    const auto kept = recoverUnfinished(root);
    CHECK(kept.size() == 1 && kept.front() == root / L"My film_unfinished.mp4");
    // As a player's program sees it: opens, and shows seconds of picture and sound in step.
    const auto shown = run(L"ffmpeg.exe", L"-v quiet -i " + quote(kept.front().native()) +
        L" -an -vf scale=1:1 -f rawvideo -pix_fmt gray pipe:1");
    std::cout << "power cut after 9 s: " << shown.size() / 60. << " s of film left\n";
    CHECK(shown.size() > 60);
    nothingLeft(root);
    CHECK(recoverUnfinished(root).empty());
}

void tenMinutes() {
    // A white picture and a tone together, once a minute, over ten minutes at 60 pictures a second.
    const auto on = [](double t) { return std::fmod(t + 30, 60) < .25; };
    wave(root / L"beep.wav", 601, on);
    for (const auto codec : {Codec::H264Cpu, Codec::Ffv1}) {
        auto s = base(root / (codec == Codec::Ffv1 ? L"sync.mkv" : L"sync.mp4"), 128, 72, 36060,
            [&](uint64_t us, std::vector<uint8_t>& p) { p.assign(128 * 72 * 4, on(us * 1e-6 + 1e-6) ? 255 : 0); });
        s.codec = codec;
        s.audioWav = root / L"beep.wav";
        if (codec == Codec::Ffv1) { // The same through the project mixer.
            s.audio.game_gain = {{0, 100}, {601000, 100}};
        }
        const auto p = make(s);
        check(p.phase == Phase::Complete, p.detail);
        const auto picture = gray(p.file, L"scale=1:1");
        CHECK(picture.size() == 36060);
        std::vector<double> flashes;
        for (size_t i = 0; i < picture.size(); ++i)
            if (uint8_t(picture[i]) > 128 && (!i || uint8_t(picture[i - 1]) <= 128)) flashes.push_back(i / 60.);
        const auto tones = beeps(sound(p.file));
        CHECK(flashes.size() == 10 && tones.size() == 10);
        double worst = 0;
        for (size_t i = 0; i < 10; ++i) worst = std::max(worst, std::abs(flashes[i] - tones[i]));
        std::cout << "ten minutes: picture and sound at most " << worst * 1000 << " ms apart\n";
        CHECK(worst < 1 / 60.);
        CHECK(std::abs(std::stod(probe(p.file)["start_time"])) < .001);
    }
}

void shapes() {
    // Shorts from an ultrawide picture: 9:16, cut from the middle.
    auto s = base(root / L"wide.mp4", 3440, 1440, 6, [](uint64_t, std::vector<uint8_t>& p) {
        p.assign(size_t(3440) * 1440 * 4, 255);
        for (unsigned y = 0; y < 1440; ++y) for (unsigned x = 0; x < 3440; ++x)
            if (x < 1300 || x >= 2140) std::fill_n(p.data() + (size_t(y) * 3440 + x) * 4, 3, uint8_t(0));
    });
    applyPreset(s, Preset::vertical);
    auto p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    auto info = probe(p.file);
    CHECK(info["width"] == "1080" && info["height"] == "1920" && info["r_frame_rate"] == "60/1");
    CHECK(uint8_t(gray(p.file, L"scale=1:1")[0]) > 230); // No bar, and nothing from the sides.
    // 4K from a 1440p game.
    s = base(root / L"up.mp4", 2560, 1440, 4);
    s.fpsNumerator = 30;
    applyPreset(s, Preset::uhd30);
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    info = probe(p.file);
    CHECK(info["width"] == "3840" && info["height"] == "2160" && info["pix_fmt"] == "yuv420p");
    // The game draws 16:9 in the middle of an ultrawide window: no black sides in the film.
    const auto pillars = [](uint64_t, std::vector<uint8_t>& q) {
        q.assign(size_t(3440) * 1440 * 4, 0);
        for (unsigned y = 0; y < 1440; ++y) for (unsigned x = 440; x < 3000; ++x) q[(size_t(y) * 3440 + x) * 4 + 1] = 200;
    };
    s = base(root / L"pillars.mp4", 3440, 1440, 4, pillars);
    s.cropSideBars = true;
    s.letterbox = Letterbox::scope239;
    p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    info = probe(p.file);
    CHECK(info["width"] == "2560" && info["height"] == "1440");
    const auto side = gray(p.file, L"crop=2:2:0:720,scale=1:1"), bar = gray(p.file, L"crop=2560:180:0:0,scale=1:1");
    CHECK(uint8_t(side[0]) > 100 && uint8_t(bar[0]) < 4);
    // A full ultrawide picture and a dark one stay as they are.
    s = base(root / L"whole.mp4", 3440, 1440, 2);
    s.cropSideBars = true;
    CHECK(make(s).phase == Phase::Complete && probe(s.output)["width"] == "3440");
}

void shutter() {
    // Equal moments come out untouched, whatever their number.
    Shutter one;
    std::vector<uint8_t> all(256 * 4);
    for (size_t i = 0; i < all.size(); ++i) all[i] = i % 4 == 3 ? 255 : uint8_t(i / 4);
    for (unsigned n = 1; n <= 8; ++n) {
        for (unsigned i = 0; i < n; ++i) one.add(all, false);
        std::vector<uint8_t> out;
        one.resolve(out);
        CHECK(out == all);
    }
    // Light, not code values: half white is 188, not 128.
    std::vector<uint8_t> black{0, 0, 0, 255}, white{255, 255, 255, 255}, out;
    one.add(black, false); one.add(white, false); one.resolve(out);
    CHECK(out[0] == 188 && out[3] == 255);
    // A white bar crossing the picture at 960 pixels a second. 180 degrees at 60 pictures a second
    // is open for 1/120 s: 8 pixels of travel, sampled at 0, 2, 4 and 6.
    auto s = base(root / L"blur.mkv", 480, 270, 30, [](uint64_t us, std::vector<uint8_t>& p) {
        p.assign(size_t(480) * 270 * 4, 0);
        const auto left = unsigned(std::llround(us * 960e-6));
        for (unsigned y = 0; y < 270; ++y) for (unsigned x = left; x < std::min(480u, left + 40); ++x)
            std::fill_n(p.data() + (size_t(y) * 480 + x) * 4, 3, uint8_t(255));
    });
    s.codec = Codec::Ffv1;
    s.motionBlur = MotionBlur::cinema180;
    applyShutter(s);
    CHECK(s.frames == 240 && s.fpsNumerator == 480);
    const auto p = make(s);
    check(p.phase == Phase::Complete, p.detail);
    auto info = probe(p.file);
    CHECK(info["nb_read_frames"] == "30" && info["r_frame_rate"] == "60/1");
    const auto row = gray(p.file, L"crop=480:1:0:100");
    for (unsigned frame : {0u, 5u, 20u}) {
        const auto* line = reinterpret_cast<const uint8_t*>(row.data()) + frame * 480;
        unsigned soft = 0, solid = 0, start = 480;
        for (unsigned x = 0; x < 480; ++x) {
            if (line[x] > 250) ++solid;
            else if (line[x] > 4) ++soft;
            if (line[x] > 4) start = std::min(start, x);
        }
        CHECK(solid == 34 && soft == 12 && start == frame * 16);
    }
    // The preset changes the rate of the film, not the number of moments in a frame.
    s = base(root / L"rate.mp4", 480, 270, 60);
    s.motionBlur = MotionBlur::cinema180;
    applyShutter(s);
    applyPreset(s, Preset::uhd30);
    CHECK(s.frames == 240 && s.fpsNumerator == 240);
}

void timing() {
    using replay::controller::ExportTiming;
    using replay::controller::TimelineWave;
    // 1 s normal, 1 s at a quarter, 1 s at double speed, then normal again.
    std::vector<replay_editor::ui::Marker> markers(4);
    const float speeds[] = {100, 25, 200, 100};
    for (int i = 0; i < 4; ++i) { markers[i].id = i + 1; markers[i].seconds = i; markers[i].speedPercent = speeds[i]; }
    const ExportTiming slow{0, 5, 1, markers};
    CHECK(std::abs(slow.duration() - 7.5) < 1e-6);
    CHECK(std::abs(slow.film(1.5) - 3) < 1e-6 && std::abs(slow.source(3) - 1.5) < 1e-6);
    replay::audio::Clip clip;
    clip.stereo.resize(48000 * 5 * 2);
    const double marks[] = {.5, 1.5, 2.5, 3.5, 4.5};
    for (double mark : marks) for (int i = 0; i < 2400; ++i)
        clip.stereo[size_t(mark * 48000 + i) * 2] = clip.stereo[size_t(mark * 48000 + i) * 2 + 1] = i / 20 % 2 ? 20000 : -20000;
    const auto tones = [&](const ExportTiming& t) {
        const auto file = root / L"timing.wav";
        TimelineWave film(file);
        film.add(clip, t, uint64_t(std::llround(t.duration() * 48000)), [] {});
        check(film.finish(), "No sound");
        return beeps(sound(file));
    };
    auto heard = tones(slow);
    CHECK(heard.size() == 5);
    for (int i = 0; i < 5; ++i) CHECK(std::abs(heard[i] - slow.film(marks[i])) < .002);
    // Time-lapse: twice as fast can still be heard, eight times is silent on purpose.
    const ExportTiming twice{0, 5, 2, {}};
    heard = tones(twice);
    CHECK(heard.size() == 5 && std::abs(twice.duration() - 2.5) < 1e-9);
    for (int i = 0; i < 5; ++i) CHECK(std::abs(heard[i] - marks[i] / 2) < .002);
    CHECK(tones({0, 5, 8, {}}).empty());
    CHECK(std::abs(ExportTiming{1, 5, 8, {}}.source(.25) - 3) < 1e-9);
}

void hdr() {
    // Sky and lamps above SDR white keep steps, darker light is untouched, hues stay.
    uint8_t px[3];
    int before = -1;
    for (float nits : {10.f, 50.f, 100.f, 150.f, 203.f, 300.f, 450.f, 650.f}) {
        const float v = nits / 80;
        replay::color::sdrPixel(v, v, v, px);
        CHECK(px[0] == px[1] && px[1] == px[2] && px[0] > before);
        if (nits <= 121) CHECK(px[0] == replay::color::sdrByte(v));
        before = px[0];
    }
    replay::color::sdrPixel(1000 / 80.f, 1000 / 80.f, 1000 / 80.f, px);
    CHECK(px[0] == 255);
    replay::color::sdrPixel(10, 5, 2.5f, px);
    CHECK(px[0] > px[1] && px[1] > px[2] && px[2] < 200);
}
}
int wmain(int argc, wchar_t** argv) try {
    check(argc >= 3, "Pass ffmpeg.exe and a mode");
    ffmpeg = argv[1];
    const std::wstring mode = argv[2];
    if (mode == L"endless") return endless(argv[3]);
    root = fs::current_path() / (L"export robust " + mode + L" " + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(root);
    const std::map<std::wstring, void (*)()> modes{{L"encoders", encoders}, {L"drive", drive}, {L"ending", ending},
        {L"longpaths", longPaths}, {L"powercut", powerCut}, {L"tenminutes", tenMinutes}, {L"shapes", shapes},
        {L"shutter", shutter}, {L"timing", timing}, {L"hdr", hdr}};
    const auto it = modes.find(mode);
    check(it != modes.end(), "Unknown mode");
    it->second();
    std::error_code ec;
    fs::remove_all(root, ec);
    std::cout << "ok\n";
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
