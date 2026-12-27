// SPDX-License-Identifier: GPL-3.0-only
#include "../../include/replay/export.hpp"
#include "capture.hpp"
#include "audio_mix.hpp"
#include "encoder_process.hpp"
#include "shutter.hpp"
#include "side_bars.hpp"
#include "../fx/preset_cube.h"
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include "../color/surface.h"
#include <windows.h>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>
namespace replay::exporting {
namespace fs = std::filesystem;
namespace {
struct Format { const wchar_t* encoder; const wchar_t* pixels; const wchar_t* extension; const char* name; };
constexpr Format formats[] = {
    {L"h264_nvenc",L"yuv420p",L".mp4","H264Nvenc"}, {L"hevc_nvenc",L"yuv420p",L".mp4","HevcNvenc"}, {L"av1_nvenc",L"yuv420p",L".mp4","Av1Nvenc"},
    {L"h264_amf",L"nv12",L".mp4","H264Amf"}, {L"hevc_amf",L"nv12",L".mp4","HevcAmf"}, {L"av1_amf",L"nv12",L".mp4","Av1Amf"},
    {L"h264_qsv",L"nv12",L".mp4","H264Qsv"}, {L"hevc_qsv",L"nv12",L".mp4","HevcQsv"}, {L"av1_qsv",L"nv12",L".mp4","Av1Qsv"},
    {L"libx264",L"yuv420p",L".mp4","H264Cpu"}, {L"libx265",L"yuv420p",L".mp4","HevcCpu"}, {L"libsvtav1",L"yuv420p",L".mp4","Av1Cpu"},
    {L"prores_ks",L"yuv422p10le",L".mov","ProRes"}, {L"dnxhd",L"yuv422p",L".mov","Dnxhr"}, {L"ffv1",L"bgra",L".mkv","Ffv1"}, {L"png",L"rgba",L"","Png"},
    {L"libx265",L"yuv420p10le",L".mp4","HevcHdr10Cpu"}, {L"libsvtav1",L"yuv420p10le",L".mp4","Av1Hdr10Cpu"},
    {L"h264_mf",L"nv12",L".mp4","H264Windows"}
};
// Plain names for the player, in the order of Codec.
constexpr const char* spokenNames[] = {
    "NVIDIA H.264", "NVIDIA HEVC", "NVIDIA AV1", "AMD H.264", "AMD HEVC", "AMD AV1",
    "Intel H.264", "Intel HEVC", "Intel AV1", "H.264 on the processor", "HEVC on the processor",
    "AV1 on the processor", "ProRes", "DNxHR", "FFV1 lossless", "PNG pictures",
    "HDR10 HEVC on the processor", "HDR10 AV1 on the processor", "H.264 of Windows"
};
static_assert(std::size(spokenNames) == std::size(formats));
const char* spoken(Codec codec) { return spokenNames[static_cast<size_t>(codec)]; }
// Encoders whose driver never answered. Asking again would cost the player the same wait
// at every export, so they rest until the game is started again.
std::atomic<uint32_t> silentEncoders{0};
// REPLAY_EDITOR_NO_CARD_ENCODER=1 makes every film on the processor.
bool cardEncodersAllowed() {
    wchar_t value[4]{};
    return !GetEnvironmentVariableW(L"REPLAY_EDITOR_NO_CARD_ENCODER", value, 4) || value[0] == L'0';
}
struct EncoderStopped : std::runtime_error {
    using std::runtime_error::runtime_error;
    bool driveFull() const { return std::string_view(what()).find("drive is full") != std::string_view::npos; }
};
uint64_t freeSpace(const fs::path& directory) {
    ULARGE_INTEGER bytes{};
    return GetDiskFreeSpaceExW(directory.c_str(), &bytes, nullptr, nullptr) ? bytes.QuadPart : UINT64_MAX;
}
std::string megabytes(uint64_t bytes) { return std::to_string(bytes >> 20) + " MB"; }
std::string clockText(double seconds) {
    const auto whole = static_cast<uint64_t>(std::max(0., seconds));
    const auto rest = std::to_string(whole % 60);
    return std::to_string(whole / 60) + (rest.size() < 2 ? ":0" : ":") + rest;
}
// Move a finished file to its name. A taken name gets a number, and a file that a virus
// scanner or the indexer still holds is tried again for a few seconds.
fs::path publishFile(const fs::path& from, const fs::path& to) {
    auto target = to;
    unsigned number = 1, busy = 0;
    for (;;) {
        if (MoveFileW(from.c_str(), longPath(target).c_str())) return target;
        const auto error = GetLastError();
        std::error_code ec;
        if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS || fs::exists(longPath(target), ec)) {
            if (++number > 9999) return {};
            target = to.parent_path() / to.stem();
            target += L"_" + std::to_wstring(number);
            target += to.extension();
        } else if ((error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED || error == ERROR_LOCK_VIOLATION) &&
                   busy++ < 25) Sleep(200);
        else return {};
    }
}
fs::path unfinishedName(const fs::path& output) {
    auto name = output.parent_path() / output.stem();
    name += L"_unfinished";
    name += output.extension();
    return name;
}
std::string escapeChapterTitle(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\r' || c == '\n') { out.push_back(' '); continue; }
        if (c == '=' || c == ';' || c == '#' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}
void writeChaptersFile(const fs::path& file, const std::vector<Chapter>& chapters, uint64_t totalMs) {
    std::vector<Chapter> sorted = chapters;
    std::sort(sorted.begin(), sorted.end(), [](const Chapter& a, const Chapter& b) {
        return a.time_ms < b.time_ms;
    });
    std::ofstream out(file, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.imbue(std::locale::classic());
    out << ";FFMETADATA1\n";
    for (size_t i = 0; i < sorted.size(); ++i) {
        const uint64_t start = std::min(sorted[i].time_ms, totalMs);
        const uint64_t next = (i + 1 < sorted.size()) ? std::min(sorted[i + 1].time_ms, totalMs) : totalMs;
        const uint64_t end = next > start ? next : start + 1;
        const std::string title = sorted[i].title.empty() ? ("Chapter " + std::to_string(i + 1)) : sorted[i].title;
        out << "[CHAPTER]\nTIMEBASE=1/1000\nSTART=" << start << "\nEND=" << end
            << "\ntitle=" << escapeChapterTitle(title) << "\n";
    }
}
void appendQualityArgs(std::vector<std::wstring>& args, Codec codec, Quality quality) {
    const unsigned q = static_cast<unsigned>(quality) <= 3u ? static_cast<unsigned>(quality) : 2u;
    switch (codec) {
    case Codec::H264Nvenc:
    case Codec::HevcNvenc:
    case Codec::Av1Nvenc: {
        constexpr const wchar_t* cqs[4] = {L"28", L"23", L"19", L"15"};
        constexpr const wchar_t* presets[4] = {L"p3", L"p4", L"p5", L"p6"};
        args.insert(args.end(), {L"-rc", L"vbr", L"-cq", cqs[q], L"-b:v", L"0", L"-preset", presets[q]});
        break;
    }
    case Codec::H264Amf:
    case Codec::HevcAmf:
    case Codec::Av1Amf: {
        constexpr const wchar_t* qps[4] = {L"28", L"23", L"19", L"15"};
        // AV1 counts to 255 where the older formats count to 51.
        constexpr const wchar_t* av1[4] = {L"140", L"110", L"80", L"56"};
        const auto* qp = codec == Codec::Av1Amf ? av1[q] : qps[q];
        args.insert(args.end(), {L"-rc", L"cqp", L"-qp_i", qp, L"-qp_p", qp});
        if (codec == Codec::H264Amf) args.insert(args.end(), {L"-qp_b", qp});
        break;
    }
    case Codec::H264Qsv:
    case Codec::HevcQsv:
    case Codec::Av1Qsv: {
        constexpr const wchar_t* gqs[4] = {L"28", L"23", L"19", L"15"};
        args.insert(args.end(), {L"-global_quality", gqs[q]});
        break;
    }
    case Codec::H264Windows: {
        constexpr const wchar_t* levels[4] = {L"60", L"72", L"85", L"95"};
        args.insert(args.end(), {L"-rate_control", L"quality", L"-quality", levels[q]});
        break;
    }
    case Codec::H264Cpu:
    case Codec::HevcCpu:
    case Codec::HevcHdr10Cpu: {
        constexpr const wchar_t* crfs[4] = {L"28", L"23", L"18", L"14"};
        constexpr const wchar_t* presets[4] = {L"veryfast", L"medium", L"medium", L"slow"};
        args.insert(args.end(), {L"-crf", crfs[q], L"-preset", presets[q]});
        break;
    }
    case Codec::Av1Cpu:
    case Codec::Av1Hdr10Cpu: {
        constexpr const wchar_t* crfs[4] = {L"36", L"30", L"24", L"18"};
        args.insert(args.end(), {L"-crf", crfs[q]});
        break;
    }
    case Codec::ProRes: {
        constexpr const wchar_t* profiles[4] = {L"1", L"2", L"3", L"3"};
        args.insert(args.end(), {L"-profile:v", profiles[q]});
        break;
    }
    case Codec::Dnxhr: {
        constexpr const wchar_t* profiles[4] = {L"dnxhr_sq", L"dnxhr_hq", L"dnxhr_hq", L"dnxhr_hq"};
        args.insert(args.end(), {L"-profile:v", profiles[q]});
        break;
    }
    default:
        break;
    }
}
fs::path packagedFfmpeg() {
    // This address belongs to the module containing the exporter (the mod DLL
    // in production, the standalone test executable in a smoke test).
    static const wchar_t moduleAnchor = 0;
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, &moduleAnchor, &module))
        throw std::runtime_error("Cannot locate the replay editor module");
    std::vector<wchar_t> path(MAX_PATH);
    for (;;) {
        DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!length) throw std::runtime_error("Cannot read the replay editor module path");
        if (length < path.size())
            return fs::path(std::wstring(path.data(), length)).parent_path() /
                L"ReplayEditor" / L"ffmpeg" / L"ffmpeg.exe";
        path.resize(path.size() * 2);
    }
}
}
const wchar_t* codecExtension(Codec codec) noexcept {
    const auto idx = static_cast<size_t>(codec);
    return idx < std::size(formats) ? formats[idx].extension : L".mp4";
}
const char* codecName(Codec codec) noexcept {
    const auto idx = static_cast<size_t>(codec);
    return idx < std::size(formats) ? formats[idx].name : "H264Nvenc";
}
bool isDeliveryMp4Codec(Codec codec) noexcept {
    const auto idx = static_cast<unsigned>(codec);
    return idx <= static_cast<unsigned>(Codec::Av1Cpu) || codec == Codec::H264Windows;
}
bool isHardwareCodec(Codec codec) noexcept {
    const auto idx = static_cast<unsigned>(codec);
    return idx <= static_cast<unsigned>(Codec::Av1Qsv);
}
Codec cpuFallbackCodec(Codec codec) noexcept {
    switch (codec) {
    case Codec::H264Nvenc: case Codec::H264Amf: case Codec::H264Qsv: return Codec::H264Cpu;
    case Codec::HevcNvenc: case Codec::HevcAmf: case Codec::HevcQsv: return Codec::HevcCpu;
    case Codec::Av1Nvenc:  case Codec::Av1Amf:  case Codec::Av1Qsv:  return Codec::Av1Cpu;
    default: return codec;
    }
}
std::vector<Codec> encoderCandidates(Codec codec, unsigned width, unsigned height) {
    std::vector<Codec> list;
    const auto add = [&](Codec c) { if (std::find(list.begin(), list.end(), c) == list.end()) list.push_back(c); };
    // The smallest picture a card's encoder accepts.
    const bool tiny = width < 256 || height < 128;
    const auto cards = [&](Codec nvidia) { if (!tiny) for (int maker = 0; maker < 3; ++maker) add(Codec(int(nvidia) + maker * 3)); };
    if (isHardwareCodec(codec)) {
        const auto first = Codec(static_cast<int>(codec) % 3);
        // No card writes H.264 beyond 4096 pixels: a 5120 wide film is HEVC on the card.
        if (first == Codec::H264Nvenc && (width > 4096 || height > 4096)) cards(Codec::HevcNvenc);
        else {
            if (!tiny) add(codec);
            cards(first);
        }
        add(cpuFallbackCodec(codec));
    } else add(codec);
    if (isDeliveryMp4Codec(codec)) {
        add(Codec::H264Cpu);
        if (!tiny && width <= 4096 && height <= 2304) add(Codec::H264Windows);
    }
    return list;
}
unsigned shutterSamples(MotionBlur blur) noexcept { return blur == MotionBlur::off ? 1 : 8; }
unsigned shutterOpen(MotionBlur blur) noexcept {
    switch (blur) {
    case MotionBlur::crisp90: return 2;
    case MotionBlur::cinema180: return 4;
    case MotionBlur::smooth270: return 6;
    case MotionBlur::heavy360: return 8;
    default: return 1;
    }
}
void applyShutter(Settings& settings) {
    const auto samples = shutterSamples(settings.motionBlur);
    if (samples < 2 || settings.subSamples != 1) return;
    if (settings.frames > UINT64_MAX / samples || settings.fpsNumerator > UINT_MAX / samples)
        throw std::overflow_error("Export duration exceeds the motion blur range");
    settings.subSamples = samples;
    settings.frames *= samples;
    settings.fpsNumerator *= samples;
}
fs::path exportFile(const fs::path& directory, const std::wstring& kind, Codec codec) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t stamp[40];
    swprintf_s(stamp, L"_%04u-%02u-%02u_%02u-%02u-%02u", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    const auto base = directory / (kind + stamp);
    std::error_code ec;
    for (unsigned number = 1;; ++number) {
        auto file = base;
        if (number > 1) file += L"_" + std::to_wstring(number);
        file += codecExtension(codec);
        if (!fs::exists(longPath(file), ec)) return file;
    }
}
std::vector<fs::path> recoverUnfinished(const fs::path& directory) noexcept try {
    std::vector<fs::path> published;
    std::error_code ec;
    std::vector<fs::path> left;
    for (fs::directory_iterator it(longPath(directory), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().native().compare(0, 15, L".replay-export-") == 0 && it->is_directory(ec))
            left.push_back(it->path());
    for (const auto& work : left) {
        // The exporter keeps this file open and unshared for as long as it lives.
        const auto lock = work / L"owner.lock";
        Handle owner(CreateFileW(lock.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        if (!owner && GetLastError() != ERROR_FILE_NOT_FOUND) continue;
        if (!owner) {
            const auto age = fs::file_time_type::clock::now() - fs::last_write_time(work, ec);
            if (ec || age < std::chrono::minutes(2)) continue; // Perhaps being created now.
        }
        fs::path movie;
        for (const auto* name : {L"video.mp4", L"video.mov", L"video.mkv", L"video"})
            if (fs::exists(work / name, ec)) { movie = work / name; break; }
        bool keep = false;
        if (!movie.empty()) {
            // Less than this holds a header and no picture.
            keep = fs::is_directory(movie, ec) ? fs::exists(movie / L"000001.png", ec) : fs::file_size(movie, ec) > 8192;
        }
        if (keep) {
            std::string name;
            std::ifstream stored(work / L"name.txt", std::ios::binary);
            std::getline(stored, name);
            if (name.size() > 400) name.clear();
            auto wanted = name.empty() ? fs::path(L"Export") : fs::u8path(name).filename();
            if (!fs::is_directory(movie, ec)) wanted.replace_extension(movie.extension());
            // An encoder that is still writing its last frames holds the file: next time.
            const auto file = publishFile(movie, unfinishedName(directory / wanted));
            if (file.empty()) continue;
            published.push_back(file);
        }
        owner.reset();
        fs::remove_all(work, ec);
    }
    return published;
} catch (...) { return {}; }
void applyPreset(Settings& settings, Preset preset) {
    if (preset == Preset::original) return;
    const auto& info = presets.at(static_cast<size_t>(preset));
    if (!settings.fpsNumerator || !settings.fpsDenominator || !settings.frames ||
        !settings.output.is_absolute() || settings.output.filename().empty())
        throw std::invalid_argument("Invalid preset export plan");

    Settings result = settings;
    const unsigned rate = info.fps * settings.subSamples;
    if (info.fps && (settings.fpsNumerator != rate || settings.fpsDenominator != 1)) {
        // Cover the final partial frame without floating-point rounding.
        const uint64_t units = uint64_t(rate) * settings.fpsDenominator;
        if (settings.frames > UINT64_MAX / units)
            throw std::overflow_error("Export duration exceeds the preset frame range");
        const uint64_t ticks = settings.frames * units;
        result.frames = ticks / settings.fpsNumerator + (ticks % settings.fpsNumerator != 0);
        result.fpsNumerator = rate;
        result.fpsDenominator = 1;
    }
    result.outputWidth = info.width;
    result.outputHeight = info.height;
    switch (preset) {
    case Preset::archive: result.codec = Codec::Ffv1; break;
    case Preset::hevcHdr10: result.codec = Codec::HevcHdr10Cpu; break;
    case Preset::av1Hdr10: result.codec = Codec::Av1Hdr10Cpu; break;
    default:
        if (!isDeliveryMp4Codec(result.codec)) result.codec = Codec::H264Cpu;
        break;
    }
    const auto ext = formats[static_cast<size_t>(result.codec)].extension;
    auto base = settings.output.stem();
    base += "-";
    base += info.suffix;
    auto candidate = settings.output.parent_path() / base;
    candidate += ext;
    for (unsigned i = 2; fs::exists(longPath(candidate)); ++i) {
        candidate = settings.output.parent_path() / base;
        candidate += L"-" + std::to_wstring(i) + ext;
    }
    result.output = std::move(candidate);
    settings = std::move(result);
}

struct Session::Impl {
    Settings s;
    Clock clock;
    bool held = false;
    Capture capture;
    PictureInput pictures;
    bool pending = false;
    struct Event {
        HANDLE handle = CreateEventW(nullptr,TRUE,FALSE,nullptr);
        ~Event() { if (handle) CloseHandle(handle); }
    } cancelEvent, writeEvent;
    Progress state;
    fs::path work, movie, log, directory;
    // Working directory of the encoder. Windows allows no long path there.
    fs::path shortDirectory;
    Handle owner; // See recoverUnfinished.
    std::vector<BYTE> frame;
    Shutter shutter;
    HANDLE input = nullptr;
    HANDLE process = nullptr;
    Codec active;
    std::set<Codec> failed;
    uint64_t written = 0; // Frames of the film the encoder has taken.
    unsigned sideBars = 0; // Black columns on either side of the title's picture.
    ULONGLONG started = 0, checked = 0, flushed = 0, lifeAt = 0;
    uint64_t lifeSigns = 0;
    std::mutex reasonLock;
    std::string reason;
    Impl(Settings config, Clock control) : s(std::move(config)), clock(std::move(control)),
        state{Phase::Capturing,0,s.frames,{}}, active(s.codec) {}
    bool hdr10() const { return s.codec == Codec::HevcHdr10Cpu || s.codec == Codec::Av1Hdr10Cpu; }
    unsigned open() const { return s.subSamples > 1 ? std::min(shutterOpen(s.motionBlur), s.subSamples) : 1; }
    double seconds(uint64_t frames) const { return double(frames) * s.fpsDenominator / s.fpsNumerator; }
    uint64_t freeBytes() const { return s.freeBytes ? s.freeBytes(directory) : freeSpace(directory); }
    std::string drive() const { return s.output.root_name().u8string(); }
    std::string takeReason() {
        std::lock_guard lock(reasonLock);
        return std::exchange(reason, {});
    }
    void start() {
        if (!cancelEvent.handle || !writeEvent.handle) throw std::runtime_error("Could not create encoder events");
        if (!s.encoderWriteTimeoutMs || s.encoderWriteTimeoutMs == INFINITE || !s.frames || !s.fpsNumerator || !s.fpsDenominator ||
            static_cast<unsigned>(s.codec) >= std::size(formats) || !s.subSamples ||
            !clock.acquire || !clock.stepSeconds || !clock.release)
            throw std::invalid_argument("Invalid export settings or clock");
        if (const auto rest = s.frames % s.subSamples) s.frames += s.subSamples - rest;
        state.total = s.frames;
        state.subSamples = s.subSamples;
        if (hdr10() && !fx::gradeIsIdentity(s.grade))
            throw std::invalid_argument("The selected SDR look requires SDR output");
        const auto& format = formats[static_cast<unsigned>(s.codec)];
        if (s.ffmpeg.empty()) s.ffmpeg = packagedFfmpeg();
        if (!s.ffmpeg.is_absolute() || !fs::is_regular_file(s.ffmpeg))
            throw std::invalid_argument("FFmpeg, the program that writes the film, is not installed. Let the launcher download it for the camera suite, then export again. (ReplayEditor\\ffmpeg\\ffmpeg.exe)");
        if (!s.output.is_absolute() || fs::exists(longPath(s.output)) ||
            (s.codec != Codec::Png && _wcsicmp(s.output.extension().c_str(),format.extension)) ||
            (!s.audioWav.empty() && (!s.audioWav.is_absolute() || !fs::is_regular_file(s.audioWav))))
            throw std::invalid_argument("Check audio, output extension and destination availability");
        directory = longPath(s.output.parent_path());
        if (const auto bytes = freeBytes(); s.reserveBytes && bytes < s.reserveBytes * 2)
            throw std::runtime_error("Only " + megabytes(bytes) + " free on drive " + drive() +
                ". An export needs at least " + megabytes(s.reserveBytes * 2) + ".");
        static std::atomic<unsigned> sequence{};
        for (;;) {
            // The plain parent keeps room for the prefix: the folder adds up to 60 characters.
            const auto name = L".replay-export-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(sequence.fetch_add(1));
            const auto candidate = longPath(s.output.parent_path() / name / L"").parent_path();
            if (CreateDirectoryW(candidate.c_str(), nullptr)) { work = candidate; break; }
            if (const auto error = GetLastError(); error != ERROR_ALREADY_EXISTS)
                throw std::runtime_error("Windows refused to create a folder in " + s.output.parent_path().u8string() +
                    " (error " + std::to_string(error) + "). Choose another export folder.");
        }
        owner = Handle(CreateFileW((work / L"owner.lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
        std::ofstream(work / L"name.txt", std::ios::binary) << s.output.filename().u8string();
        log = work / L"encoder.log";
        shortDirectory = work;
        if (work.native().size() > 230) {
            shortDirectory = fs::temp_directory_path() / work.filename();
            fs::create_directories(shortDirectory);
        }
        movie = work / (std::wstring(L"video") + format.extension);
        if (s.codec == Codec::Png) fs::create_directory(movie);
        // A long export must not end because the PC goes to sleep. Lasts until clean().
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
        if (s.openPictures) {
            if (s.compose) throw std::invalid_argument("This edit requires a rendered scene export");
            pictures = s.openPictures(work, s.audioWav);
            if (hdr10() && !pictures.readHdr)
                throw std::invalid_argument("HDR10 export requires a recorded HDR picture track");
            if (!pictures.width || !pictures.height || !pictures.read)
                throw std::runtime_error("Recorded pictures unavailable");
            if (!pictures.warning.empty())
                state.detail = pictures.warning;
        } else {
            if (s.readPictureFrame && (!s.canvasWidth || !s.canvasHeight))
                throw std::invalid_argument("Mixed export requires fixed canvas dimensions");
            if (s.prepareAudio) s.prepareAudio(work, s.audioWav);
        }
        held = clock.acquire();
        if (!held) throw std::runtime_error("Fixed-step clock unavailable");
    }
    void releaseClock() { if (held) { held = false; clock.release(); } }
    void endEncoder(DWORD patience) {
        closeInput();
        if (!process) return;
        if (WaitForSingleObject(process, patience) == WAIT_TIMEOUT) {
            TerminateProcess(process, 1);
            WaitForSingleObject(process, 5000);
        }
        CloseHandle(process);
        process = nullptr;
    }
    void clean() {
        releaseClock();
        endEncoder(0);
        owner.reset();
        std::error_code ec;
        if (!work.empty()) {
            SetThreadExecutionState(ES_CONTINUOUS);
            if (shortDirectory != work) fs::remove_all(shortDirectory,ec);
            fs::remove_all(work,ec);
            if (!ec) work.clear();
        }
    }
    ~Impl() { clean(); }
    void closeInput() {
        if (input) { CloseHandle(input); input = nullptr; }
    }
    // Encode eight small frames, scaled to the film's size, with the settings of the film.
    bool encoderWorks(Codec codec, unsigned width, unsigned height) {
        if (s.encoderWorks) return s.encoderWorks(codec);
        if (isHardwareCodec(codec) && (!cardEncodersAllowed() || silentEncoders.load() & (1u << unsigned(codec)))) return false;
        const auto sample = work / L"probe.raw", messages = work / L"probe.log";
        std::error_code ec;
        if (!fs::exists(sample, ec)) {
            std::ofstream raw(sample, std::ios::binary);
            const std::vector<char> grey(64 * 64 * 4 * 8, 96);
            raw.write(grey.data(), static_cast<std::streamsize>(grey.size()));
        }
        const auto& f = formats[static_cast<size_t>(codec)];
        std::vector<std::wstring> args{s.ffmpeg.native(),L"-nostdin",L"-hide_banner",L"-loglevel",L"error",
            L"-f",L"rawvideo",L"-pixel_format",L"rgba",L"-video_size",L"64x64",L"-framerate",
            std::to_wstring(s.fpsNumerator)+L"/"+std::to_wstring(uint64_t(s.fpsDenominator)*s.subSamples),
            L"-i",sample.native(),L"-vf",L"scale="+std::to_wstring(width)+L":"+std::to_wstring(height),
            L"-c:v",f.encoder,L"-pix_fmt",f.pixels};
        appendQualityArgs(args, codec, s.quality);
        args.insert(args.end(), {L"-f",L"null",L"-"});
        Handle probe = launchEncoder(s.ffmpeg, args, nullptr, messages, shortDirectory);
        HANDLE events[]{cancelEvent.handle, probe.value};
        const auto wait = WaitForMultipleObjects(2, events, FALSE, 20000);
        DWORD status = 1;
        if (wait != WAIT_OBJECT_0 + 1) {
            TerminateProcess(probe.value, 1);
            WaitForSingleObject(probe.value, 1000);
            if (wait == WAIT_TIMEOUT) silentEncoders |= 1u << unsigned(codec);
            return wait == WAIT_OBJECT_0; // Cancelled: the first write ends the export.
        }
        return GetExitCodeProcess(probe.value, &status) && !status;
    }
    void chooseEncoder(unsigned width, unsigned height) {
        active = s.codec;
        if (!isDeliveryMp4Codec(s.codec)) return;
        for (const auto candidate : encoderCandidates(s.codec, width, height)) {
            if (failed.count(candidate)) continue;
            if (!encoderWorks(candidate, width, height)) { failed.insert(candidate); continue; }
            active = candidate;
            // The same format on the maker's card that is in this PC is what was asked for.
            const bool sameFormat = isHardwareCodec(s.codec) && isHardwareCodec(active) && int(s.codec) % 3 == int(active) % 3;
            if (sameFormat) return;
            if (failed.count(s.codec))
                state.note = std::string("This PC could not encode with ") + spoken(s.codec) + ". The film was made with " +
                    spoken(active) + ".";
            else if (active != s.codec && width >= 256 && height >= 128)
                state.note = std::string("This film is too wide for ") + spoken(s.codec) + ". It was made with " + spoken(active) + ".";
            return;
        }
        throw std::runtime_error(std::string("No film encoder works on this PC. Update the graphics driver or install the editor again. ") +
            explainEncoder(encoderMessages(work / L"probe.log")));
    }
    void startEncoder() {
        const unsigned rawW = pictures.read ? pictures.width : (s.canvasWidth ? s.canvasWidth : capture.width());
        const unsigned rawH = pictures.read ? pictures.height : (s.canvasHeight ? s.canvasHeight : capture.height());
        const bool encBgra = pictures.read ? false : (s.canvasWidth ? s.canvasBgra : capture.bgra());
        sideBars = !s.cropSideBars ? 0 : s.pictureAspect > 0 ? sideBarsOf(rawW, rawH, s.pictureAspect) : findSideBars(frame, rawW, rawH, hdr10() ? 6 : 4, hdr10() ? 6 : 3);
        const unsigned encW = rawW - sideBars * 2, encH = rawH;
        chooseEncoder(s.outputWidth ? s.outputWidth : std::max(2u, encW & ~1u),
                      s.outputHeight ? s.outputHeight : std::max(2u, encH & ~1u));
        state.encoder = spoken(active);
        const Codec activeCodec = active;
        auto f = formats[static_cast<unsigned>(activeCodec)];
        const auto rate = std::to_wstring(s.fpsNumerator)+L"/"+std::to_wstring(uint64_t(s.fpsDenominator)*s.subSamples);
        std::vector<std::wstring> args{s.ffmpeg.native(),L"-nostdin",L"-hide_banner",L"-loglevel",L"error",
            L"-f",L"rawvideo",L"-pixel_format",hdr10()?L"rgb48le":(encBgra?L"bgra":L"rgba"),L"-video_size",
            std::to_wstring(rawW)+L"x"+std::to_wstring(rawH),L"-framerate",rate,L"-i",L"pipe:0"};
        // All -i input arguments must precede all output arguments (-map, -c:*, -af, -t).
        std::vector<std::wstring> audioOutArgs;
        unsigned nextInputIndex = 1;
        bool hasExplicitMap = false;
        const bool aac = std::wstring_view(f.extension) == L".mp4";
        const auto addAudioCodec = [&] {
            audioOutArgs.insert(audioOutArgs.end(), {L"-c:a", aac ? L"aac" : L"pcm_s16le"});
            if (aac) audioOutArgs.insert(audioOutArgs.end(), {L"-b:a", L"256k"});
        };
        if (s.audio.enabled()) {
            if (activeCodec == Codec::Png) {
                render_mix_wave(s, movie / L"audio.wav");
            } else {
                const auto mixed = work / L"mixed.wav";
                std::error_code ec;
                if (!fs::exists(mixed, ec)) render_mix_wave(s, mixed);
                args.insert(args.end(), {L"-protocol_whitelist", L"file", L"-f", L"wav", L"-i", mixed.native()});
                audioOutArgs.insert(audioOutArgs.end(), {L"-map", L"0:v:0", L"-map", L"1:a:0"});
                addAudioCodec();
                nextInputIndex = 2;
                hasExplicitMap = true;
            }
        } else if (!s.audioWav.empty() && activeCodec == Codec::Png) {
            fs::copy_file(s.audioWav, movie / L"audio.wav");
        } else if (!s.audioWav.empty() && activeCodec != Codec::Png) {
            args.insert(args.end(), {L"-i", s.audioWav.native()});
            audioOutArgs.insert(audioOutArgs.end(), {L"-map", L"0:v:0", L"-map", L"1:a:0",
                L"-af", L"apad", L"-t", std::to_wstring(seconds(s.frames))});
            addAudioCodec();
            nextInputIndex = 2;
            hasExplicitMap = true;
        }
        int chaptersInputIndex = -1;
        if (s.writeChapters && !s.chapters.empty() && activeCodec != Codec::Png) {
            const uint64_t totalMs = std::max<uint64_t>(1,
                static_cast<uint64_t>(std::llround(seconds(s.frames) * 1000.0)));
            const fs::path chaptersPath = work / L"chapters.txt";
            writeChaptersFile(chaptersPath, s.chapters, totalMs);
            args.insert(args.end(), {L"-f", L"ffmetadata", L"-i", chaptersPath.native()});
            chaptersInputIndex = static_cast<int>(nextInputIndex++);
        }
        args.insert(args.end(), audioOutArgs.begin(), audioOutArgs.end());
        if (chaptersInputIndex >= 0) {
            if (!hasExplicitMap) {
                args.insert(args.end(), {L"-map", L"0:v:0"});
                hasExplicitMap = true;
            }
            args.insert(args.end(), {L"-map_metadata", std::to_wstring(chaptersInputIndex)});
        }
        args.insert(args.end(),{L"-c:v",f.encoder,L"-pix_fmt",f.pixels});
        appendQualityArgs(args, activeCodec, s.quality);
        if (aac) {
            // A key frame every two seconds: quick seeking, and little is lost in a power cut.
            const auto gop = std::max(1., 2. / seconds(s.subSamples));
            args.insert(args.end(), {L"-g", std::to_wstring(static_cast<unsigned>(std::min(gop, 600.)))});
            // Apple devices and some editors only open HEVC under this name.
            if (std::wstring_view(f.encoder).find(L"hevc") == 0 || std::wstring_view(f.encoder) == L"libx265")
                args.insert(args.end(), {L"-tag:v", L"hvc1"});
        }
        std::wstring filters;
        auto appendFilter = [&](const std::wstring& flt) {
            if (flt.empty()) return;
            if (!filters.empty()) filters += L",";
            filters += flt;
        };
        // Rendered films carry their blur already. Recorded pictures only have their neighbours.
        const auto appendBlur = [&] {
            if (s.subSamples > 1) return;
            switch (s.motionBlur) {
            case MotionBlur::crisp90:   appendFilter(L"tmix=frames=2:weights='3 1'"); break;
            case MotionBlur::cinema180: appendFilter(L"tmix=frames=3:weights='1 2 1'"); break;
            case MotionBlur::smooth270: appendFilter(L"tmix=frames=4:weights='1 2 2 1'"); break;
            case MotionBlur::heavy360:  appendFilter(L"tmix=frames=5:weights='1 2 3 2 1'"); break;
            default: break;
            }
        };
        const auto appendBars = [&](unsigned finalW, unsigned finalH) {
            if (s.letterbox == Letterbox::off) return;
            // Compute exact bar height against final output dimensions. In FFmpeg drawbox,
            // h=0 means full frame height (solid black!), so omit drawbox whenever barH == 0
            // (e.g. an ultrawide 3440x1440 frame exported at original aspect with 2.39:1).
            const double targetAspect = s.letterbox == Letterbox::scope239 ? 2.39
                : s.letterbox == Letterbox::univisium200 ? 2.00 : 1.85;
            const double rawBar = (double(finalH) - double(finalW) / targetAspect) * 0.5;
            unsigned barH = (rawBar >= 1.0) ? static_cast<unsigned>(std::floor(rawBar)) : 0u;
            if (barH * 2u >= finalH) barH = 0u;
            if (!barH) return;
            const std::wstring hStr = std::to_wstring(barH);
            const std::wstring yBot = std::to_wstring(finalH - barH);
            appendFilter(L"drawbox=x=0:y=0:w=iw:h=" + hStr + L":color=black@1:t=fill");
            appendFilter(L"drawbox=x=0:y=" + yBot + L":w=iw:h=" + hStr + L":color=black@1:t=fill");
        };
        if (sideBars)
            appendFilter(L"crop=w=" + std::to_wstring(encW) + L":h=ih:x=" + std::to_wstring(sideBars) + L":y=0");
        if (hdr10()) {
            if (s.filmGrain != FilmGrain::off) state.note = "Film grain is only made for SDR films. This HDR film has none.";
            appendBlur();
            const unsigned finalW = std::max(2u, encW & ~1u), finalH = std::max(2u, encH & ~1u);
            std::wstring scale = L"scale=in_range=pc:out_color_matrix=bt2020:out_range=tv";
            if (finalW != encW || finalH != encH)
                scale += L":w=" + std::to_wstring(finalW) + L":h=" + std::to_wstring(finalH);
            appendFilter(scale);
            appendFilter(L"setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc:range=tv");
            appendBars(finalW, finalH);
            args.insert(args.end(),{L"-vf",filters,
                L"-color_primaries",L"bt2020",L"-color_trc",L"smpte2084",L"-colorspace",L"bt2020nc",L"-color_range",L"tv"});
            // BT.2020 / D65 mastering target, 0.005 to 1000 cd/m2.
            if (activeCodec == Codec::HevcHdr10Cpu)
                args.insert(args.end(),{L"-profile:v",L"main10",L"-x265-params",
                    L"master-display=G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)L(10000000,50)"});
            else
                args.insert(args.end(),{L"-svtav1-params",
                    L"mastering-display=G(0.170,0.797)B(0.131,0.046)R(0.708,0.292)WP(0.3127,0.3290)L(1000,0.005)"});
        } else {
            args.insert(args.end(),{L"-color_primaries",L"bt709",L"-color_trc",L"iec61966-2-1"});
            const bool yuvOutput = (activeCodec != Codec::Png && activeCodec != Codec::Ffv1);
            const bool hasScaleTarget = yuvOutput && s.outputWidth && s.outputHeight;
            const unsigned finalW = hasScaleTarget ? s.outputWidth
                : (yuvOutput ? std::max(1u, encW & ~1u) : encW);
            const unsigned finalH = hasScaleTarget ? s.outputHeight
                : (yuvOutput ? std::max(1u, encH & ~1u) : encH);
            if (hasScaleTarget) {
                const auto width = std::to_wstring(s.outputWidth), height = std::to_wstring(s.outputHeight);
                // Crop to output aspect before grading/vignette/scaling so ultrawide inputs match the target frame.
                appendFilter(L"crop=w='max(1,min(iw,ih*" + width + L"/" + height +
                             L"))':h='max(1,min(ih,iw*" + height + L"/" + width + L"))'");
            }
            if (!s.framesGraded && fx::gradeNeedsLut(s.grade)) {
                std::ofstream lut(shortDirectory / L"look.cube");
                lut.exceptions(std::ios::failbit | std::ios::badbit);
                fx::writePresetCube(lut, s.grade);
                lut.close();
                appendFilter(L"lut3d=file=look.cube:interp=trilinear");
            }
            if (std::isfinite(s.grade.vignette) && s.grade.vignette > 1e-4f) {
                const float v = std::clamp(s.grade.vignette, 0.f, 1.f);
                std::wostringstream vs;
                vs.imbue(std::locale::classic());
                vs << L"vignette=angle=" << std::fixed << std::setprecision(4) << (0.25f + v * 0.95f);
                appendFilter(vs.str());
            }
            appendBlur();
            if (s.filmGrain != FilmGrain::off) {
                const wchar_t* strength = s.filmGrain == FilmGrain::light ? L"3"
                    : s.filmGrain == FilmGrain::medium ? L"6" : L"11";
                if (yuvOutput)
                    appendFilter(std::wstring(L"noise=alls=") + strength + L":allf=t+u");
                else
                    appendFilter(std::wstring(L"noise=c0s=") + strength + L":c1s=" + strength +
                                 L":c2s=" + strength + L":c3s=0:allf=t+u");
            }
            if (yuvOutput) {
                std::wstring scale = L"scale=out_color_matrix=bt709:out_range=tv";
                if (hasScaleTarget) {
                    // Lanczos keeps a 1440p picture sharp in a 4K film.
                    scale += L":w=" + std::to_wstring(s.outputWidth) +
                             L":h=" + std::to_wstring(s.outputHeight) + L":flags=lanczos,setsar=1";
                } else if ((encW & 1u) || (encH & 1u)) {
                    scale += L":w='trunc(iw/2)*2':h='trunc(ih/2)*2'";
                }
                appendFilter(scale);
                args.insert(args.end(),{L"-colorspace",L"bt709",L"-color_range",L"tv"});
            } else {
                args.insert(args.end(),{L"-colorspace",L"rgb",L"-color_range",L"pc"});
            }
            appendBars(finalW, finalH);
            if (!filters.empty()) args.insert(args.end(),{L"-vf",filters});
        }
        // Written in pieces that each play on their own, and turned into an ordinary file at
        // the end: after a crash or a power cut the film so far still opens. delay_moov keeps
        // the start times of picture and sound equal.
        if (aac || std::wstring_view(f.extension) == L".mov")
            args.insert(args.end(), {L"-movflags", L"+hybrid_fragmented+delay_moov"});
        // Hand every finished piece to Windows at once instead of in blocks of 256 KB.
        if (activeCodec != Codec::Png) args.insert(args.end(), {L"-flush_packets", L"1"});
        if (activeCodec == Codec::Png) {
            std::wstring folder;
            if (shortDirectory == work) folder = L"video";
            else for (const auto c : movie.native()) folder += c == L'%' ? L"%%" : std::wstring(1, c);
            args.push_back(folder + (shortDirectory == work ? L"/" : L"\\") + L"%06d.png");
        } else args.insert(args.end(), {L"-y", movie.native()});
        SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};
        const auto pipeName = LR"(\\.\pipe\ReplayEditor)" + work.filename().wstring() + L"-" + std::to_wstring(failed.size());
        input = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1,65536,0,0,nullptr);
        if (input == INVALID_HANDLE_VALUE) {
            input = nullptr;
            throw std::runtime_error("Could not create FFmpeg input pipe");
        }
        Handle reader(CreateFileW(pipeName.c_str(),GENERIC_READ,0,&security,OPEN_EXISTING,0,nullptr));
        if (!reader) throw std::runtime_error("Could not open FFmpeg input pipe");
        Handle child = launchEncoder(s.ffmpeg, args, reader.value, log, shortDirectory);
        process = std::exchange(child.value, nullptr);
        if (!started) started = GetTickCount64();
    }
    [[noreturn]] void encoderStopped() {
        DWORD status = 0;
        if (process) WaitForSingleObject(process, 5000);
        if (process) GetExitCodeProcess(process, &status);
        throw EncoderStopped(explainEncoder(encoderMessages(log)));
    }
    bool writeFrameBytes() {
        size_t offset = 0;
        while (offset < frame.size()) {
            DWORD written = 0;
            if (WaitForSingleObject(cancelEvent.handle,0) == WAIT_OBJECT_0) return false;
            const DWORD bytes = static_cast<DWORD>((std::min)(frame.size()-offset,size_t{65536}));
            OVERLAPPED op{};
            op.hEvent = writeEvent.handle;
            ResetEvent(op.hEvent);
            if (!WriteFile(input,frame.data()+offset,bytes,&written,&op)) {
                if (GetLastError() != ERROR_IO_PENDING) encoderStopped();
                HANDLE events[]{cancelEvent.handle, op.hEvent};
                const DWORD wait = WaitForMultipleObjects(2,events,FALSE,s.encoderWriteTimeoutMs);
                if (wait != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(input,&op);
                    // Retain the frame and OVERLAPPED until cancellation completes.
                    GetOverlappedResult(input,&op,&written,TRUE);
                    if (wait == WAIT_OBJECT_0) return false;
                    if (wait == WAIT_TIMEOUT) {
                        silentEncoders |= 1u << unsigned(active);
                        throw EncoderStopped("FFmpeg input write timed out");
                    }
                    throw std::runtime_error("Could not wait for FFmpeg input");
                }
                if (!GetOverlappedResult(input,&op,&written,FALSE)) encoderStopped();
            }
            if (!written) encoderStopped();
            offset += written;
        }
        return true;
    }
    // While the last frames are written there is nothing to hand over that could time out.
    // An encoder at work grows its file or uses the processor; one that hangs does neither.
    bool encoderSilent() {
        FILETIME made{}, ended{}, kernel{}, user{};
        GetProcessTimes(process, &made, &ended, &kernel, &user);
        std::error_code ec;
        const uint64_t signs = (uint64_t(kernel.dwLowDateTime) + user.dwLowDateTime) ^
            (s.codec == Codec::Png ? 0 : fs::file_size(movie, ec) * 0x9E3779B97F4A7C15ull);
        const auto now = GetTickCount64();
        if (signs != lifeSigns || !lifeAt) { lifeSigns = signs; lifeAt = now; }
        return now - lifeAt >= s.encoderWriteTimeoutMs;
    }
    // Give up on the encoder in use. True if another one may take over from the first frame.
    bool dropEncoder(const EncoderStopped& error) {
        if (!isHardwareCodec(active) || error.driveFull() || (written && !pictures.read)) return false;
        failed.insert(active);
        endEncoder(0);
        return true;
    }
    void watchDrive() {
        const auto now = GetTickCount64();
        if (s.reserveBytes && now - checked >= 1000) {
            checked = now;
            if (freeBytes() < s.reserveBytes)
                throw std::runtime_error("Drive " + drive() + " is almost full, so the export ended early.");
        }
        // Windows keeps written data in memory for a while. This is what a power cut costs.
        if (now - flushed >= 15000) {
            flushed = now;
            if (s.codec != Codec::Png)
                if (Handle file(CreateFileW(movie.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                            nullptr, OPEN_EXISTING, 0, nullptr)); file) FlushFileBuffers(file.value);
        }
    }
    // Pass on the sample in `frame`, of index state.frames. False: cancelled.
    // Moves state.frames and the clock on, or back to the start for another encoder.
    bool deliver() {
        const unsigned sample = static_cast<unsigned>(state.frames % s.subSamples), last = open() - 1;
        if (s.subSamples > 1) {
            shutter.add(frame, hdr10());
            if (sample == last) shutter.resolve(frame);
        }
        if (sample == last) {
            watchDrive();
            for (;;) try {
                if (!process) startEncoder();
                if (!writeFrameBytes()) return false;
                ++written;
                break;
            } catch (const EncoderStopped& error) {
                if (!dropEncoder(error)) throw;
                if (written) { restart(); return true; }
            }
        }
        // Moments the shutter is closed for need no picture.
        const unsigned steps = s.subSamples > 1 && sample == last ? s.subSamples - last : 1;
        state.frames += steps;
        if (state.frames >= state.total) {
            closeInput();
            releaseClock();
            state.phase = Phase::Encoding;
            return true;
        }
        for (unsigned i = 0; i < steps; ++i)
            if (!clock.stepSeconds(s.fpsDenominator,s.fpsNumerator))
                throw std::runtime_error("The game world was no longer available for the export.");
        return true;
    }
    void restart() {
        written = 0;
        started = lifeAt = 0;
        state.frames = 0;
        state.phase = Phase::Capturing;
        shutter.clear();
    }
    void readPicture() {
        const uint64_t pts = uint64_t(double(state.frames)*s.fpsDenominator*1000000. / s.fpsNumerator);
        if (hdr10()) pictures.readHdr(pts,frame);
        else pictures.read(pts,frame);
        if (frame.size() != uint64_t(pictures.width)*pictures.height*(hdr10() ? 6 : 4))
            throw std::runtime_error("Recorded picture dimensions changed");
    }
    // Close the film where it is and give it its "unfinished" name.
    void keepPart() {
        const double length = seconds(written * s.subSamples);
        if (!process || length < 0.5) return;
        closeInput();
        DWORD status = 1;
        const bool closed = WaitForSingleObject(process, 60000) == WAIT_OBJECT_0 &&
            GetExitCodeProcess(process, &status) && !status;
        endEncoder(0);
        std::error_code ec;
        auto part = movie;
        if (s.codec != Codec::Png) {
            const auto bytes = fs::file_size(movie, ec);
            if (ec || bytes < 1024) return;
            // The sound was given in full: cut it where the picture ends.
            if (closed && (s.audio.enabled() || !s.audioWav.empty()) && freeBytes() > bytes + (16ull << 20)) {
                const auto shorter = work / (L"part" + movie.extension().wstring());
                std::vector<std::wstring> args{s.ffmpeg.native(),L"-nostdin",L"-hide_banner",L"-loglevel",L"error",
                    L"-i",movie.native(),L"-map",L"0",L"-c",L"copy",L"-t",std::to_wstring(length)};
                if (movie.extension() == L".mp4") args.insert(args.end(), {L"-movflags",L"+faststart"});
                args.push_back(shorter.native());
                try {
                    Handle cut = launchEncoder(s.ffmpeg, args, nullptr, work / L"part.log", shortDirectory);
                    status = 1;
                    if (WaitForSingleObject(cut.value, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(cut.value, &status);
                    else { TerminateProcess(cut.value, 1); WaitForSingleObject(cut.value, 5000); }
                    if (!status && fs::file_size(shorter, ec) > 1024 && !ec) part = shorter;
                } catch (const std::exception&) {}
            }
        }
        const auto file = publishFile(part, unfinishedName(s.output));
        if (file.empty()) return;
        state.file = file;
        state.detail += " The first " + clockText(length) + " min were kept as \"" + file.filename().u8string() + "\".";
    }
    void fail(const std::string& message) {
        releaseClock();
        state.phase = Phase::Failed;
        state.detail = message;
        try { keepPart(); } catch (const std::exception&) {}
        clean();
    }
    Progress report() const {
        auto p = state;
        if (started) {
            p.elapsedMs = GetTickCount64() - started;
            if (p.phase == Phase::Capturing && p.elapsedMs > 1500 && p.frames > p.subSamples && p.total > p.frames)
                p.remainingMs = static_cast<int64_t>(double(p.elapsedMs) / p.frames * (p.total - p.frames));
        }
        return p;
    }
};
Session::Session(Settings s, Clock c) : impl(std::make_unique<Impl>(std::move(s),std::move(c))) { impl->start(); }
Session::~Session() = default;
bool Session::record(uint64_t index, ID3D12GraphicsCommandList* list, ID3D12Resource* buffer) {
    return record(index,list,buffer,color::legacySpace(buffer ? buffer->GetDesc().Format : DXGI_FORMAT_UNKNOWN));
}
bool Session::record(uint64_t index, ID3D12GraphicsCommandList* list, ID3D12Resource* buffer,
                     DXGI_COLOR_SPACE_TYPE space) {
    auto& x = *impl;
    if (x.pictures.read || x.state.phase != Phase::Capturing || x.pending || index < x.state.frames) return false;
    if (x.s.isPictureFrame && x.s.isPictureFrame(index)) return false;
    if (WaitForSingleObject(x.cancelEvent.handle, 0) == WAIT_OBJECT_0) return false;
    try {
        if (index != x.state.frames) throw std::runtime_error("Missing fixed-step frame");
        if (x.s.canvasWidth && buffer) {
            const auto desc = buffer->GetDesc();
            const bool isBgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            if (desc.Width != x.s.canvasWidth || desc.Height != x.s.canvasHeight || (!x.hdr10() && isBgra != x.s.canvasBgra))
                throw std::runtime_error("The size of the game window changed during the export.");
        }
        if (x.hdr10() && space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 &&
            space != DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
            throw std::invalid_argument("HDR10 export requires HDR10 or linear scRGB input");
        if (x.s.compose) {
            const HRESULT result = x.s.compose(index, list, buffer);
            if (result == E_PENDING) return false;
            if (FAILED(result)) throw std::runtime_error("Could not composite project frame");
        }
        x.capture.record(list,buffer,space);
        x.pending = true;
        return true;
    } catch (const std::exception& e) {
        // This is the game's Present thread. Ending the film means waiting for the encoder
        // and the drive, so the worker does that at its next poll.
        requestStop(e.what());
        return false;
    }
}
void Session::drain(ID3D12CommandQueue* q, bool usable) {
    auto& x = *impl;
    if (!x.pending) return;
    x.pending = false;
    const auto cancelled = [&] { return WaitForSingleObject(x.cancelEvent.handle,0) == WAIT_OBJECT_0; };
    try {
        if (!x.pictures.read) x.capture.wait(q);
        // The fence makes the storage reusable even if the host rejected the frame.
        // Leave the fixed-step clock and encoder at this index for a fresh capture.
        if (!usable) {
            if (cancelled()) cancel();
            return;
        }
        if (cancelled()) { cancel(); return; }
        if (x.pictures.read) x.readPicture();
        else x.capture.copyPixels(x.frame, x.hdr10());
        const bool finishing = x.state.total - x.state.frames <= x.s.subSamples;
        if (!x.deliver() || (!finishing && cancelled())) cancel();
    } catch (const std::exception& e) { x.fail(e.what()); }
}
void Session::poll() {
    auto& x = *impl;
    if (x.state.phase == Phase::Capturing && !x.pending &&
        WaitForSingleObject(x.cancelEvent.handle, 0) == WAIT_OBJECT_0) { cancel(); return; }
    if (x.pictures.read && x.state.phase == Phase::Capturing) {
        x.pending = true;
        drain(nullptr);
    } else if (x.s.readPictureFrame && x.state.phase == Phase::Capturing && !x.pending) {
        if (!x.s.isPictureFrame || x.s.isPictureFrame(x.state.frames)) {
            try {
                if (WaitForSingleObject(x.cancelEvent.handle, 0) == WAIT_OBJECT_0) { cancel(); return; }
                const bool got = x.s.readPictureFrame(x.state.frames, x.s.canvasWidth, x.s.canvasHeight,
                                                      x.s.canvasBgra, x.hdr10(), x.frame);
                if (got) {
                    const uint64_t expectedBytes = uint64_t(x.s.canvasWidth) * x.s.canvasHeight * (x.hdr10() ? 6 : 4);
                    if (x.frame.size() != expectedBytes)
                        throw std::runtime_error("Mixed picture frame dimensions mismatch");
                    if (!x.deliver()) { cancel(); return; }
                }
            } catch (const std::exception& e) {
                x.fail(e.what());
                return;
            }
        }
    }
    if (x.state.phase != Phase::Encoding) return;
    DWORD status;
    const auto wait = WaitForSingleObject(x.process,0);
    const bool silent = wait == WAIT_TIMEOUT && x.encoderSilent();
    if (wait == WAIT_TIMEOUT && !silent) return;
    if (silent) {
        silentEncoders |= 1u << unsigned(x.active);
        TerminateProcess(x.process, 1);
        WaitForSingleObject(x.process, 1000);
    }
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(x.process,&status) || status) {
        const EncoderStopped error(silent ? std::string("The encoder ") + spoken(x.active) + " stopped answering." :
            explainEncoder(encoderMessages(x.log)));
        if (x.pictures.read && x.dropEncoder(error)) {
            // Recorded pictures can be read again, so the next encoder starts over.
            x.held = x.clock.acquire();
            if (x.held) { x.restart(); return; }
        }
        x.fail(error.what());
        return;
    }
    const auto file = publishFile(x.movie, x.s.output);
    if (file.empty()) {
        // Never throw a finished film away: it stays where it is and is picked up at the next start.
        x.state.phase = Phase::Failed;
        x.state.file = x.movie;
        x.state.detail = "The film is finished, but Windows did not let it be renamed. It is \"" +
            x.movie.filename().u8string() + "\" in the folder " + x.work.filename().u8string() + ".";
        x.owner.reset();
        x.work.clear();
        x.clean();
        SetThreadExecutionState(ES_CONTINUOUS);
        return;
    }
    x.state.file = file;
    x.state.phase = Phase::Complete;
    x.clean();
}
void Session::requestCancel() noexcept { SetEvent(impl->cancelEvent.handle); }
void Session::requestStop(std::string reason) noexcept {
    {
        std::lock_guard lock(impl->reasonLock);
        if (impl->reason.empty()) impl->reason = std::move(reason);
    }
    SetEvent(impl->cancelEvent.handle);
}
void Session::cancel() {
    auto& x = *impl;
    if (x.state.phase != Phase::Capturing && x.state.phase != Phase::Encoding) return;
    if (x.pending) { requestCancel(); return; }
    if (const auto reason = x.takeReason(); !reason.empty()) {
        ResetEvent(x.cancelEvent.handle);
        // With every frame delivered the film no longer needs the game.
        if (x.state.phase == Phase::Capturing) x.fail(reason);
        return;
    }
    x.state.phase = Phase::Cancelled;
    x.clean();
}
void Session::abandon() {
    impl->capture.retainPendingCopy();
    impl->pending = false;
    cancel();
}
Progress Session::progress() const { return impl->report(); }
bool Session::wantsPictureFrame() const noexcept {
    const auto& x = *impl;
    return x.state.phase == Phase::Capturing && !x.pending &&
           x.s.readPictureFrame && x.s.isPictureFrame && x.s.isPictureFrame(x.state.frames);
}
}
