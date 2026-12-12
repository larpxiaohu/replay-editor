// SPDX-License-Identifier: GPL-3.0-only
#include "../../include/replay/export.hpp"
#include "capture.hpp"
#include "audio_mix.hpp"
#include "../fx/preset_cube.h"
#include <fstream>
#include "../color/surface.h"
#include <windows.h>
#include <atomic>
#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <vector>
namespace replay::exporting {
namespace fs = std::filesystem;
namespace {
struct Format { const wchar_t* encoder; const wchar_t* pixels; const wchar_t* extension; };
constexpr Format formats[] = {
    {L"h264_nvenc",L"yuv420p",L".mp4"}, {L"hevc_nvenc",L"yuv420p",L".mp4"}, {L"av1_nvenc",L"yuv420p",L".mp4"},
    {L"h264_amf",L"nv12",L".mp4"}, {L"hevc_amf",L"nv12",L".mp4"}, {L"av1_amf",L"nv12",L".mp4"},
    {L"h264_qsv",L"nv12",L".mp4"}, {L"hevc_qsv",L"nv12",L".mp4"}, {L"av1_qsv",L"nv12",L".mp4"},
    {L"libx264",L"yuv420p",L".mp4"}, {L"libx265",L"yuv420p",L".mp4"}, {L"libsvtav1",L"yuv420p",L".mp4"},
    {L"prores_ks",L"yuv422p10le",L".mov"}, {L"dnxhd",L"yuv422p",L".mov"}, {L"ffv1",L"bgra",L".mkv"}, {L"png",L"rgba",L""},
    {L"libx265",L"yuv420p10le",L".mp4"}, {L"libsvtav1",L"yuv420p10le",L".mp4"}
};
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
std::wstring quote(const std::wstring& arg) {
    // Arguments are controlled literals, numbers or Windows paths (no quotes).
    if (arg.find(L'"') != std::wstring::npos) throw std::invalid_argument("Invalid quote in argument");
    std::wstring result = L"\"" + arg;
    for (auto i = arg.rbegin(); i != arg.rend() && *i == L'\\'; ++i) result += L'\\';
    return result + L"\"";
}
}
void applyPreset(Settings& settings, Preset preset) {
    if (preset == Preset::original) return;
    const auto& info = presets.at(static_cast<size_t>(preset));
    if (!settings.fpsNumerator || !settings.fpsDenominator || !settings.frames ||
        !settings.output.is_absolute() || settings.output.filename().empty())
        throw std::invalid_argument("Invalid preset export plan");

    Settings result = settings;
    if (info.fps && (settings.fpsNumerator != info.fps || settings.fpsDenominator != 1)) {
        // Cover the final partial frame without floating-point rounding.
        const uint64_t units = uint64_t(info.fps) * settings.fpsDenominator;
        if (settings.frames > UINT64_MAX / units)
            throw std::overflow_error("Export duration exceeds the preset frame range");
        const uint64_t ticks = settings.frames * units;
        result.frames = ticks / settings.fpsNumerator + (ticks % settings.fpsNumerator != 0);
        result.fpsNumerator = info.fps;
        result.fpsDenominator = 1;
    }
    result.outputWidth = info.width;
    result.outputHeight = info.height;
    switch (preset) {
    case Preset::archive: result.codec = Codec::Ffv1; break;
    case Preset::hevcHdr10: result.codec = Codec::HevcHdr10Cpu; break;
    case Preset::av1Hdr10: result.codec = Codec::Av1Hdr10Cpu; break;
    default: result.codec = Codec::H264Cpu; break;
    }
    const auto ext = formats[static_cast<size_t>(result.codec)].extension;
    auto base = settings.output.stem();
    base += "-";
    base += info.suffix;
    auto candidate = settings.output.parent_path() / base;
    candidate += ext;
    for (unsigned i = 2; fs::exists(candidate); ++i) {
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
    fs::path work, movie;
    std::vector<BYTE> frame;
    HANDLE input = nullptr;
    HANDLE process = nullptr;
    Impl(Settings config, Clock control) : s(std::move(config)), clock(std::move(control)),
        state{Phase::Capturing,0,s.frames,{}} {}
    bool hdr10() const { return s.codec == Codec::HevcHdr10Cpu || s.codec == Codec::Av1Hdr10Cpu; }
    void start() {
        if (!cancelEvent.handle || !writeEvent.handle) throw std::runtime_error("Could not create encoder events");
        if (!s.encoderWriteTimeoutMs || s.encoderWriteTimeoutMs == INFINITE || !s.frames || !s.fpsNumerator || !s.fpsDenominator ||
            static_cast<unsigned>(s.codec) >= std::size(formats) ||
            !clock.acquire || !clock.stepSeconds || !clock.release)
            throw std::invalid_argument("Invalid export settings or clock");
        if (hdr10() && s.grade.look != fx::Look::original && s.grade.intensity > 0)
            throw std::invalid_argument("The selected SDR look requires SDR output");
        const auto& format = formats[static_cast<unsigned>(s.codec)];
        if (s.ffmpeg.empty()) s.ffmpeg = packagedFfmpeg();
        if (!s.ffmpeg.is_absolute() || !fs::is_regular_file(s.ffmpeg))
            throw std::invalid_argument("Supply an absolute FFmpeg executable path or install ReplayEditor/ffmpeg/ffmpeg.exe beside the mod");
        if (!s.output.is_absolute() || fs::exists(s.output) ||
            (s.codec != Codec::Png && _wcsicmp(s.output.extension().c_str(),format.extension)) ||
            (!s.audioWav.empty() && (!s.audioWav.is_absolute() || !fs::is_regular_file(s.audioWav))))
            throw std::invalid_argument("Check audio, output extension and destination availability");
        static std::atomic<unsigned> sequence{};
        for (;;) {
            auto candidate = s.output.parent_path() / (L".replay-export-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(sequence.fetch_add(1)));
            if (fs::create_directory(candidate)) { work = std::move(candidate); break; }
        }
        movie = work / (std::wstring(L"video") + format.extension);
        if (s.codec == Codec::Png) fs::create_directory(movie);
        if (s.openPictures) {
            if (s.compose) throw std::invalid_argument("This edit requires a rendered scene export");
            pictures = s.openPictures(work, s.audioWav);
            if (hdr10() && !pictures.readHdr)
                throw std::invalid_argument("HDR10 export requires a recorded HDR picture track");
            if (!pictures.width || !pictures.height || !pictures.read)
                throw std::runtime_error("Recorded pictures unavailable");
        }
        held = clock.acquire();
        if (!held) throw std::runtime_error("Fixed-step clock unavailable");
    }
    void releaseClock() { if (held) { held = false; clock.release(); } }
    void clean() {
        releaseClock();
        if (process) {
            if (WaitForSingleObject(process,0) == WAIT_TIMEOUT) {
                TerminateProcess(process,1);
                WaitForSingleObject(process,1000);
            }
            CloseHandle(process);
            process = nullptr;
        }
        closeInput();
        std::error_code ec;
        if (!work.empty()) {
            fs::remove_all(work,ec);
            if (!ec) work.clear();
        }
    }
    ~Impl() { clean(); }
    void closeInput() {
        if (input) { CloseHandle(input); input = nullptr; }
    }
    void startEncoder() {
        auto f = formats[static_cast<unsigned>(s.codec)];
        std::vector<std::wstring> args{s.ffmpeg.native(),L"-nostdin",L"-hide_banner",L"-loglevel",L"error",
            L"-f",L"rawvideo",L"-pixel_format",hdr10()?L"rgb48le":(capture.bgra()?L"bgra":L"rgba"),L"-video_size",
            std::to_wstring(pictures.read ? pictures.width : capture.width())+L"x"+
            std::to_wstring(pictures.read ? pictures.height : capture.height()),L"-framerate",
            std::to_wstring(s.fpsNumerator)+L"/"+std::to_wstring(s.fpsDenominator),L"-i",L"pipe:0"};
        if (s.audio.enabled()) {
            append_mix_inputs(args,s,work);
            if (s.codec != Codec::Png)
                args.insert(args.end(),{L"-map",L"[mix]",L"-c:a",std::wstring_view(f.extension) == L".mp4" ? L"aac" : L"pcm_s16le"});
        } else if (!s.audioWav.empty() && s.codec == Codec::Png)
            fs::copy_file(s.audioWav, movie / L"audio.wav");
        else if (!s.audioWav.empty() && s.codec != Codec::Png)
            args.insert(args.end(),{L"-i",s.audioWav.native(),L"-map",L"0:v:0",L"-map",L"1:a:0",
                L"-af",L"apad",L"-t",std::to_wstring(static_cast<double>(s.frames)*s.fpsDenominator/s.fpsNumerator),L"-c:a",std::wstring_view(f.extension) == L".mp4"?L"aac":L"pcm_s16le"});
        args.insert(args.end(),{L"-c:v",f.encoder,L"-pix_fmt",f.pixels});
        if (hdr10()) {
            args.insert(args.end(),{L"-vf",L"scale=in_range=pc:out_color_matrix=bt2020:out_range=tv",
                L"-color_primaries",L"bt2020",L"-color_trc",L"smpte2084",L"-colorspace",L"bt2020nc",L"-color_range",L"tv"});
            // BT.2020 / D65 mastering target, 0.005 to 1000 cd/m2.
            if (s.codec == Codec::HevcHdr10Cpu)
                args.insert(args.end(),{L"-profile:v",L"main10",L"-x265-params",
                    L"master-display=G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)L(10000000,50)"});
            else
                args.insert(args.end(),{L"-svtav1-params",
                    L"mastering-display=G(0.170,0.797)B(0.131,0.046)R(0.708,0.292)WP(0.3127,0.3290)L(1000,0.005)"});
        } else {
            args.insert(args.end(),{L"-color_primaries",L"bt709",L"-color_trc",L"iec61966-2-1"});
            std::wstring filters;
            if (s.grade.look != fx::Look::original && s.grade.intensity > 0) {
                std::ofstream lut(work / L"look.cube");
                lut.exceptions(std::ios::failbit | std::ios::badbit);
                fx::writePresetCube(lut, s.grade);
                lut.close();
                filters = L"lut3d=file=look.cube:interp=trilinear";
            }
            if (s.codec != Codec::Png && s.codec != Codec::Ffv1) {
                std::wstring scale = L"scale=out_color_matrix=bt709:out_range=tv";
                if (s.outputWidth && s.outputHeight) {
                    const auto width = std::to_wstring(s.outputWidth), height = std::to_wstring(s.outputHeight);
                    // Crop before scaling to bound memory on very wide or tall source frames.
                    scale = L"crop=w='max(1,min(iw,ih*" + width + L"/" + height +
                        L"))':h='max(1,min(ih,iw*" + height + L"/" + width + L"))'," +
                        scale + L":w=" + width + L":h=" + height + L",setsar=1";
                }
                if (!filters.empty()) filters += L",";
                filters += scale;
                args.insert(args.end(),{L"-colorspace",L"bt709",L"-color_range",L"tv"});
            } else {
                args.insert(args.end(),{L"-colorspace",L"rgb",L"-color_range",L"pc"});
            }
            if (!filters.empty()) args.insert(args.end(),{L"-vf",filters});
        }
        if (s.codec == Codec::Dnxhr) args.insert(args.end(),{L"-profile:v",L"dnxhr_hq"});
        args.push_back(s.codec == Codec::Png ? L"video/%06d.png" : movie.native());
        if (s.codec == Codec::Png && s.audio.enabled())
            args.insert(args.end(),{L"-map",L"[mix]",L"-c:a",L"pcm_s16le",L"video/audio.wav"});
        std::wstring command;
        for (const auto& arg : args) command += quote(arg) + L" ";
        // Whitelist the child handles so simultaneous exports cannot inherit
        // each other's pipe writers and delay EOF.
        SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};
        const auto pipeName = LR"(\\.\pipe\ReplayEditor)" + work.filename().wstring();
        input = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1,65536,0,0,nullptr);
        if (input == INVALID_HANDLE_VALUE) {
            input = nullptr;
            throw std::runtime_error("Could not create FFmpeg input pipe");
        }
        HANDLE reader = CreateFileW(pipeName.c_str(),GENERIC_READ,0,&security,OPEN_EXISTING,0,nullptr);
        if (reader == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not open FFmpeg input pipe");
        struct ChildHandles {
            HANDLE pipe, sink;
            ~ChildHandles() {
                CloseHandle(pipe);
                if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
            }
        } handles{reader,CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     &security,OPEN_EXISTING,0,nullptr)};
        if (handles.sink == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Could not configure FFmpeg handles");
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr,1,0,&size);
        std::vector<BYTE> storage(size);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = reader;
        startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = handles.sink;
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList,1,0,&size))
            throw std::runtime_error("Could not initialize FFmpeg handle list");
        HANDLE inherited[]{reader,handles.sink};
        PROCESS_INFORMATION info{};
        const bool started = UpdateProcThreadAttribute(startup.lpAttributeList,0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),nullptr,nullptr) &&
            CreateProcessW(s.ffmpeg.c_str(),command.data(),nullptr,nullptr,TRUE,
                CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,nullptr,work.c_str(),
                &startup.StartupInfo,&info);
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!started) throw std::runtime_error("Could not launch FFmpeg");
        CloseHandle(info.hThread);
        process = info.hProcess;
    }
    bool sendFrame() {
        if (!process) startEncoder();
        if (pictures.read) {
            const uint64_t pts = uint64_t(double(state.frames)*s.fpsDenominator*1000000. / s.fpsNumerator);
            if (hdr10()) pictures.readHdr(pts,frame);
            else pictures.read(pts,frame);
            if (frame.size() != uint64_t(pictures.width)*pictures.height*(hdr10() ? 6 : 4))
                throw std::runtime_error("Recorded picture dimensions changed");
        } else capture.copyPixels(frame,hdr10());
        size_t offset = 0;
        while (offset < frame.size()) {
            DWORD written = 0;
            if (WaitForSingleObject(cancelEvent.handle,0) == WAIT_OBJECT_0) return false;
            const DWORD bytes = static_cast<DWORD>((std::min)(frame.size()-offset,size_t{65536}));
            OVERLAPPED op{};
            op.hEvent = writeEvent.handle;
            ResetEvent(op.hEvent);
            if (!WriteFile(input,frame.data()+offset,bytes,&written,&op)) {
                if (GetLastError() != ERROR_IO_PENDING)
                    throw std::runtime_error("FFmpeg stopped accepting frames");
                HANDLE events[]{cancelEvent.handle, op.hEvent};
                const DWORD wait = WaitForMultipleObjects(2,events,FALSE,s.encoderWriteTimeoutMs);
                if (wait != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(input,&op);
                    // Retain the frame and OVERLAPPED until cancellation completes.
                    GetOverlappedResult(input,&op,&written,TRUE);
                    if (wait == WAIT_OBJECT_0) return false;
                    throw std::runtime_error(wait == WAIT_TIMEOUT ? "FFmpeg input write timed out" :
                        "Could not wait for FFmpeg input");
                }
                if (!GetOverlappedResult(input,&op,&written,FALSE))
                    throw std::runtime_error("FFmpeg stopped accepting frames");
            }
            if (!written) throw std::runtime_error("FFmpeg accepted no input");
            offset += written;
        }
        return true;
    }
    void fail(const std::string& message) { state.phase = Phase::Failed; state.detail = message; clean(); }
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
    try {
        if (index != x.state.frames) throw std::runtime_error("Missing fixed-step frame");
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
    } catch (const std::exception& e) { x.fail(e.what()); return false; }
}
void Session::drain(ID3D12CommandQueue* q, bool usable) {
    auto& x = *impl;
    if (!x.pending) return;
    x.pending = false;
    try {
        if (!x.pictures.read) x.capture.wait(q);
        // The fence makes the storage reusable even if the host rejected the frame.
        // Leave the fixed-step clock and encoder at this index for a fresh capture.
        if (!usable) {
            if (WaitForSingleObject(x.cancelEvent.handle,0) == WAIT_OBJECT_0) cancel();
            return;
        }
        if (WaitForSingleObject(x.cancelEvent.handle,0) == WAIT_OBJECT_0 || !x.sendFrame() ||
            WaitForSingleObject(x.cancelEvent.handle,0) == WAIT_OBJECT_0) { cancel(); return; }
        if (++x.state.frames == x.state.total) {
            x.closeInput();
            x.releaseClock();
            x.state.phase = Phase::Encoding;
        }
        else if (!x.clock.stepSeconds(x.s.fpsDenominator,x.s.fpsNumerator))
            throw std::runtime_error("Fixed-step clock refused frame advance");
    } catch (const std::exception& e) { x.fail(e.what()); }
}
void Session::poll() {
    auto& x = *impl;
    if (x.pictures.read && x.state.phase == Phase::Capturing) {
        x.pending = true;
        drain(nullptr);
    }
    if (x.state.phase != Phase::Encoding) return;
    DWORD status;
    const auto wait = WaitForSingleObject(x.process,0);
    if (wait == WAIT_TIMEOUT) return;
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(x.process,&status) || status) {
        x.fail("FFmpeg failed. Check selected encoder, frame dimensions and free space.");
        return;
    }
    if (!MoveFileW(x.movie.c_str(),x.s.output.c_str())) { x.fail("Could not publish output"); return; }
    x.state.phase = Phase::Complete;
    x.clean();
}
void Session::requestCancel() noexcept { SetEvent(impl->cancelEvent.handle); }
void Session::cancel() {
    if (impl->state.phase != Phase::Capturing && impl->state.phase != Phase::Encoding) return;
    if (impl->pending) { requestCancel(); return; }
    impl->state.phase = Phase::Cancelled;
    impl->clean();
}
void Session::abandon() {
    impl->capture.retainPendingCopy();
    impl->pending = false;
    cancel();
}
Progress Session::progress() const { return impl->state; }
}
