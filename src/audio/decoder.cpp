// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "replay/audio_mixer.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <vector>

#ifdef REPLAY_PICTURE_AVCODEC
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/frame.h>
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
}
#endif

namespace replay::audio {
namespace {
namespace fs = std::filesystem;
constexpr uint64_t max_decoded_frames = 1800ull * rate; // 30 minutes at 48 kHz.

std::wstring module_ffmpeg_dir() {
    static const wchar_t anchor = 0;
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            &anchor, &module))
        return {};
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        const DWORD len = GetModuleFileNameW(module, buf.data(), static_cast<DWORD>(buf.size()));
        if (!len) return {};
        if (len < buf.size()) {
            return (fs::path(std::wstring(buf.data(), len)).parent_path() / L"ReplayEditor" / L"ffmpeg").native();
        }
        buf.resize(buf.size() * 2);
    }
}

std::string resolve_demuxer(const fs::path& path, bool allow_any_wav, fs::path& resolved) {
    if (allow_any_wav) {
        if (!path.is_absolute() || !fs::is_regular_file(path))
            throw std::invalid_argument("Game audio WAV file is missing or inaccessible");
        resolved = fs::canonical(path);
        return "wav";
    }
    if (GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE)
        throw std::invalid_argument("Audio on a mapped network drive is unsupported");
    resolved = fs::canonical(path);
    const auto drive = GetDriveTypeW(resolved.root_path().c_str());
    if ((drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_CDROM) ||
        !fs::is_regular_file(resolved))
        throw std::invalid_argument("Audio must be a regular file on a local drive");
    auto ext = resolved.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) {
        return c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c;
    });
    if (ext == L".wav") return "wav";
    if (ext == L".mp3") return "mp3";
    if (ext == L".flac") return "flac";
    if (ext == L".ogg") return "ogg";
    throw std::invalid_argument("Audio must be WAV, MP3, FLAC or Ogg");
}

#ifdef REPLAY_PICTURE_AVCODEC
// clang-format off
#define AUDIO_AV_FUNCTIONS(X) \
    X(avformat, avformat_open_input) \
    X(avformat, avformat_close_input) \
    X(avformat, avformat_find_stream_info) \
    X(avformat, av_find_best_stream) \
    X(avformat, av_find_input_format) \
    X(avformat, av_read_frame) \
    X(avcodec, avcodec_alloc_context3) \
    X(avcodec, avcodec_free_context) \
    X(avcodec, avcodec_parameters_to_context) \
    X(avcodec, avcodec_open2) \
    X(avcodec, avcodec_send_packet) \
    X(avcodec, avcodec_receive_frame) \
    X(avcodec, av_packet_alloc) \
    X(avcodec, av_packet_free) \
    X(avcodec, av_packet_unref) \
    X(avutil, av_frame_alloc) \
    X(avutil, av_frame_free) \
    X(avutil, av_frame_unref) \
    X(avutil, av_dict_set) \
    X(avutil, av_dict_free) \
    X(avutil, av_channel_layout_default) \
    X(avutil, av_channel_layout_uninit) \
    X(avutil, av_rescale_rnd) \
    X(swresample, swr_alloc_set_opts2) \
    X(swresample, swr_init) \
    X(swresample, swr_convert) \
    X(swresample, swr_get_delay) \
    X(swresample, swr_free)
// clang-format on

struct AvLibrary {
    HMODULE handle{};
    ~AvLibrary() { if (handle) FreeLibrary(handle); }
    bool open(const fs::path& dir, const char* name, int major) {
        if (handle) { FreeLibrary(handle); handle = nullptr; }
        auto p = dir / (std::string(name) + "-" + std::to_string(major) + ".dll");
        handle = LoadLibraryExW(p.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        return handle != nullptr;
    }
};

struct AvAudioApi {
    std::mutex mutex;
    AvLibrary avutil, avcodec, avformat, swresample;
    bool ready{};
#define DECL(lib, name) decltype(&::name) name{};
    AUDIO_AV_FUNCTIONS(DECL)
#undef DECL

    bool try_load_from(const fs::path& dir) {
        if (dir.empty()) return false;
        if (!avutil.open(dir, "avutil", LIBAVUTIL_VERSION_MAJOR) ||
            !swresample.open(dir, "swresample", LIBSWRESAMPLE_VERSION_MAJOR) ||
            !avcodec.open(dir, "avcodec", LIBAVCODEC_VERSION_MAJOR) ||
            !avformat.open(dir, "avformat", LIBAVFORMAT_VERSION_MAJOR))
            return false;
#define LOAD(lib, name) \
        if (!(name = reinterpret_cast<decltype(name)>(GetProcAddress(lib.handle, #name)))) \
            return false;
        AUDIO_AV_FUNCTIONS(LOAD)
#undef LOAD
        ready = true;
        return true;
    }

    bool ensure(const fs::path& ffmpeg_hint) {
        std::lock_guard lock(mutex);
        if (ready) return true;
        if (try_load_from(module_ffmpeg_dir())) return true;
        if (!ffmpeg_hint.empty() && try_load_from(ffmpeg_hint.parent_path())) return true;
        return false;
    }
};

AvAudioApi& av_api() {
    // Kept until the process ends: freeing libraries while Windows unloads us can hang the exit.
    static AvAudioApi& api = *new AvAudioApi;
    return api;
}

bool decode_with_libav(const fs::path& file, const std::string& demux, Clip& out,
                       std::string& error, const fs::path& ffmpeg_hint) {
    auto& a = av_api();
    if (!a.ensure(ffmpeg_hint)) return false;

    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    AVDictionary* opts = nullptr;
    AVChannelLayout out_layout{};
    AVChannelLayout in_layout{};
    bool has_in_layout = false;

    struct Cleanup {
        AvAudioApi& a;
        AVFormatContext*& fmt;
        AVCodecContext*& dec;
        SwrContext*& swr;
        AVPacket*& pkt;
        AVFrame*& frame;
        AVDictionary*& opts;
        AVChannelLayout& out_layout;
        AVChannelLayout& in_layout;
        bool& has_in_layout;
        ~Cleanup() {
            if (opts) a.av_dict_free(&opts);
            if (swr) a.swr_free(&swr);
            if (frame) a.av_frame_free(&frame);
            if (pkt) a.av_packet_free(&pkt);
            if (dec) a.avcodec_free_context(&dec);
            if (fmt) a.avformat_close_input(&fmt);
            a.av_channel_layout_uninit(&out_layout);
            if (has_in_layout) a.av_channel_layout_uninit(&in_layout);
        }
    } cleanup{a, fmt, dec, swr, pkt, frame, opts, out_layout, in_layout, has_in_layout};

    a.av_dict_set(&opts, "protocol_whitelist", "file", 0);
    const AVInputFormat* ifmt = demux.empty() ? nullptr : a.av_find_input_format(demux.c_str());
    const std::string utf8 = file.u8string();
    if (a.avformat_open_input(&fmt, utf8.c_str(), ifmt, &opts) < 0) {
        error = "FFmpeg could not open audio file";
        return false;
    }
    if (a.avformat_find_stream_info(fmt, nullptr) < 0) {
        error = "FFmpeg could not inspect audio stream";
        return false;
    }
    const AVCodec* codec = nullptr;
    const int stream_index = a.av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (stream_index < 0 || !codec) {
        error = "No readable audio stream in file";
        return false;
    }
    dec = a.avcodec_alloc_context3(codec);
    if (!dec || a.avcodec_parameters_to_context(dec, fmt->streams[stream_index]->codecpar) < 0 ||
        a.avcodec_open2(dec, codec, nullptr) < 0) {
        error = "FFmpeg could not initialize audio decoder";
        return false;
    }
    if (dec->sample_rate <= 0) {
        error = "Invalid audio sample rate";
        return false;
    }
    a.av_channel_layout_default(&out_layout, 2);
    // Joined files change their layout, rate or sample format midway. A
    // resampler set up for the first part would read planes that are not there.
    int swr_channels = 0, swr_rate = 0, swr_format = AV_SAMPLE_FMT_NONE;
    auto configure = [&](const AVChannelLayout& layout, int format, int sample_rate) -> bool {
        const int channels = layout.nb_channels > 0 ? layout.nb_channels : 2;
        if (swr && channels == swr_channels && format == swr_format && sample_rate == swr_rate) return true;
        if (swr) a.swr_free(&swr);
        const AVChannelLayout* source = &layout;
        if (layout.order == AV_CHANNEL_ORDER_UNSPEC || layout.nb_channels <= 0) {
            if (has_in_layout) a.av_channel_layout_uninit(&in_layout);
            a.av_channel_layout_default(&in_layout, channels);
            has_in_layout = true;
            source = &in_layout;
        }
        if (sample_rate <= 0 ||
            a.swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_S16, static_cast<int>(rate),
                                  source, static_cast<AVSampleFormat>(format), sample_rate, 0, nullptr) < 0 ||
            !swr || a.swr_init(swr) < 0) {
            error = "FFmpeg could not initialize audio resampler";
            return false;
        }
        swr_channels = channels;
        swr_format = format;
        swr_rate = sample_rate;
        return true;
    };
    if (!configure(dec->ch_layout, dec->sample_fmt, dec->sample_rate)) return false;
    pkt = a.av_packet_alloc();
    frame = a.av_frame_alloc();
    if (!pkt || !frame) {
        error = "Out of memory allocating FFmpeg audio buffers";
        return false;
    }

    Clip decoded;
    auto drain_decoder = [&]() -> bool {
        for (;;) {
            const int r = a.avcodec_receive_frame(dec, frame);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) {
                error = "Audio decoding error";
                return false;
            }
            if (!configure(frame->ch_layout, frame->format,
                           frame->sample_rate > 0 ? frame->sample_rate : dec->sample_rate)) {
                a.av_frame_unref(frame);
                return false;
            }
            const int64_t delay = a.swr_get_delay(swr, swr_rate);
            const int64_t est = a.av_rescale_rnd(delay + frame->nb_samples, static_cast<int64_t>(rate),
                                                 swr_rate, AV_ROUND_UP);
            if (est > 0) {
                const uint64_t current_frames = decoded.stereo.size() / 2;
                if (current_frames >= max_decoded_frames) {
                    a.av_frame_unref(frame);
                    return true;
                }
                const int out_cap = static_cast<int>(std::min<uint64_t>(
                    static_cast<uint64_t>(est), max_decoded_frames - current_frames));
                const size_t prev = decoded.stereo.size();
                decoded.stereo.resize(prev + static_cast<size_t>(out_cap) * 2);
                uint8_t* dst_planes[1] = {reinterpret_cast<uint8_t*>(decoded.stereo.data() + prev)};
                const int produced = a.swr_convert(swr, dst_planes, out_cap,
                                                   const_cast<const uint8_t**>(frame->extended_data),
                                                   frame->nb_samples);
                if (produced < 0) {
                    error = "Audio resampling error";
                    a.av_frame_unref(frame);
                    return false;
                }
                decoded.stereo.resize(prev + static_cast<size_t>(produced) * 2);
            }
            a.av_frame_unref(frame);
        }
    };

    while (a.av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == stream_index) {
            const int s = a.avcodec_send_packet(dec, pkt);
            if (s < 0 && s != AVERROR(EAGAIN)) {
                a.av_packet_unref(pkt);
                error = "Failed to feed audio packet to decoder";
                return false;
            }
            if (!drain_decoder()) {
                a.av_packet_unref(pkt);
                return false;
            }
            if (decoded.stereo.size() / 2 >= max_decoded_frames) {
                a.av_packet_unref(pkt);
                break;
            }
        }
        a.av_packet_unref(pkt);
    }
    if (decoded.stereo.size() / 2 < max_decoded_frames) {
        a.avcodec_send_packet(dec, nullptr);
        if (!drain_decoder()) return false;
        // Flush resampler delay buffer.
        for (;;) {
            const uint64_t current_frames = decoded.stereo.size() / 2;
            if (current_frames >= max_decoded_frames) break;
            const int out_cap = static_cast<int>(std::min<uint64_t>(4096, max_decoded_frames - current_frames));
            const size_t prev = decoded.stereo.size();
            decoded.stereo.resize(prev + static_cast<size_t>(out_cap) * 2);
            uint8_t* dst_planes[1] = {reinterpret_cast<uint8_t*>(decoded.stereo.data() + prev)};
            const int produced = a.swr_convert(swr, dst_planes, out_cap, nullptr, 0);
            if (produced <= 0) {
                decoded.stereo.resize(prev);
                break;
            }
            decoded.stereo.resize(prev + static_cast<size_t>(produced) * 2);
        }
    }
    out = std::move(decoded);
    error.clear();
    return true;
}
#endif

// Built-in WAV fallback when shared FFmpeg DLLs are not placed next to a standalone test executable.
bool decode_wav_builtin(const fs::path& file, Clip& out, std::string& error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "Cannot open WAV file";
        return false;
    }
    auto u16 = [](const uint8_t* p) -> uint16_t { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); };
    auto u32 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };
    uint8_t riff[12]{};
    if (!in.read(reinterpret_cast<char*>(riff), 12) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        error = "Not a valid RIFF WAVE file";
        return false;
    }
    uint16_t audio_fmt = 0, channels = 0, bits = 0;
    uint32_t sample_rate = 0;
    bool has_fmt = false, has_data = false;
    std::vector<uint8_t> raw;

    while (in.good()) {
        uint8_t hdr[8]{};
        if (!in.read(reinterpret_cast<char*>(hdr), 8)) break;
        const uint32_t size = u32(hdr + 4);
        if (std::memcmp(hdr, "fmt ", 4) == 0 && size >= 16 && size <= 65536) {
            std::vector<uint8_t> fmt(size);
            if (!in.read(reinterpret_cast<char*>(fmt.data()), size)) break;
            audio_fmt = u16(fmt.data());
            channels = u16(fmt.data() + 2);
            sample_rate = u32(fmt.data() + 4);
            bits = u16(fmt.data() + 14);
            if (audio_fmt == 0xFFFE && size >= 40) audio_fmt = u16(fmt.data() + 24);
            has_fmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            if (size > 512u * 1024u * 1024u) {
                error = "WAV data chunk too large";
                return false;
            }
            raw.resize(size);
            if (size && !in.read(reinterpret_cast<char*>(raw.data()), size)) {
                error = "Truncated WAV data";
                return false;
            }
            has_data = true;
        } else {
            in.seekg(size, std::ios::cur);
        }
        if (size & 1u) in.seekg(1, std::ios::cur);
        if (has_fmt && has_data) break;
    }
    if (!has_fmt || !has_data || !channels || channels > 32 ||
        sample_rate < 8000 || sample_rate > 384000) {
        error = "Unsupported WAV format";
        return false;
    }
    const bool is_pcm = (audio_fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32));
    const bool is_float = (audio_fmt == 3 && bits == 32);
    if (!is_pcm && !is_float) {
        error = "Unsupported WAV sample encoding";
        return false;
    }
    const uint32_t bps = bits / 8;
    const uint32_t stride = channels * bps;
    const uint64_t src_frames = raw.size() / stride;
    if (!src_frames) {
        out.stereo.clear();
        error.clear();
        return true;
    }
    auto read_sample = [&](uint64_t frame_idx, uint32_t ch) -> double {
        const uint8_t* p = raw.data() + frame_idx * stride + ch * bps;
        if (is_float) {
            float f{};
            std::memcpy(&f, p, 4);
            return std::isfinite(f) ? std::clamp(double(f), -1.0, 1.0) : 0.0;
        }
        if (bits == 8) return (int(p[0]) - 128) / 128.0;
        if (bits == 16) {
            int16_t v{};
            std::memcpy(&v, p, 2);
            return v / 32768.0;
        }
        if (bits == 24) {
            int32_t v = int32_t(p[0]) | (int32_t(p[1]) << 8) | (int32_t(int8_t(p[2])) << 16);
            return v / 8388608.0;
        }
        int32_t v{};
        std::memcpy(&v, p, 4);
        return v / 2147483648.0;
    };
    const uint64_t out_frames = std::min<uint64_t>(
        max_decoded_frames,
        (src_frames * rate + sample_rate / 2) / sample_rate);
    Clip decoded;
    decoded.stereo.resize(static_cast<size_t>(out_frames) * 2);
    if (sample_rate == rate && channels == 2 && is_pcm && bits == 16) {
        std::memcpy(decoded.stereo.data(), raw.data(), static_cast<size_t>(out_frames) * 4);
    } else {
        const double step = double(sample_rate) / double(rate);
        for (uint64_t i = 0; i < out_frames; ++i) {
            const double pos = i * step;
            const uint64_t a = std::min<uint64_t>(static_cast<uint64_t>(pos), src_frames - 1);
            const uint64_t b = std::min<uint64_t>(a + 1, src_frames - 1);
            const double frac = pos - double(a);
            const double l = read_sample(a, 0) * (1.0 - frac) + read_sample(b, 0) * frac;
            const double r = channels > 1
                ? (read_sample(a, 1) * (1.0 - frac) + read_sample(b, 1) * frac)
                : l;
            decoded.stereo[i * 2] = static_cast<int16_t>(std::clamp(std::llround(l * 32768.0), -32768ll, 32767ll));
            decoded.stereo[i * 2 + 1] = static_cast<int16_t>(std::clamp(std::llround(r * 32768.0), -32768ll, 32767ll));
        }
    }
    out = std::move(decoded);
    error.clear();
    return true;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.find(L'"') != std::wstring::npos) throw std::invalid_argument("Invalid quote in path");
    std::wstring res = L"\"" + arg;
    for (auto i = arg.rbegin(); i != arg.rend() && *i == L'\\'; ++i) res += L'\\';
    return res + L"\"";
}

bool decode_with_ffmpeg_exe(const fs::path& file, const std::string& demux, Clip& out,
                            std::string& error, const fs::path& ffmpeg_hint) {
    fs::path exe = ffmpeg_hint;
    if (exe.empty() || !fs::is_regular_file(exe)) {
        const auto dir = module_ffmpeg_dir();
        if (!dir.empty()) exe = fs::path(dir) / L"ffmpeg.exe";
    }
    if (exe.empty() || !fs::is_regular_file(exe)) {
        error = "FFmpeg decoder libraries and executable are unavailable";
        return false;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE read_pipe = nullptr, write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        error = "Cannot create FFmpeg decoder pipe";
        return false;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE nul_err = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &sa, OPEN_EXISTING, 0, nullptr);
    struct Handles {
        HANDLE r, w, ni, ne, proc{};
        ~Handles() {
            if (proc) CloseHandle(proc);
            if (r) CloseHandle(r);
            if (w) CloseHandle(w);
            if (ni && ni != INVALID_HANDLE_VALUE) CloseHandle(ni);
            if (ne && ne != INVALID_HANDLE_VALUE) CloseHandle(ne);
        }
    } h{read_pipe, write_pipe, nul_in, nul_err};
    if (nul_in == INVALID_HANDLE_VALUE || nul_err == INVALID_HANDLE_VALUE) {
        error = "Cannot open NUL handle for FFmpeg decoder";
        return false;
    }
    std::wstring wdemux(demux.begin(), demux.end());
    std::vector<std::wstring> args{
        exe.native(), L"-nostdin", L"-hide_banner", L"-loglevel", L"error",
        L"-protocol_whitelist", L"file", L"-f", wdemux, L"-i", file.native(),
        L"-vn", L"-sn", L"-dn", L"-ar", L"48000", L"-ac", L"2", L"-f", L"s16le", L"pipe:1"
    };
    std::wstring cmd;
    for (const auto& arg : args) cmd += quote_arg(arg) + L" ";

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<BYTE> storage(attr_size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul_in;
    si.StartupInfo.hStdOutput = write_pipe;
    si.StartupInfo.hStdError = nul_err;
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size)) {
        error = "Cannot initialize FFmpeg attribute list";
        return false;
    }
    HANDLE inherited[]{nul_in, write_pipe, nul_err};
    PROCESS_INFORMATION pi{};
    const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                              inherited, sizeof(inherited), nullptr, nullptr) &&
                    CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(h.w);
    h.w = nullptr;
    if (!ok) {
        error = "Failed to launch FFmpeg audio decoder";
        return false;
    }
    CloseHandle(pi.hThread);
    h.proc = pi.hProcess;

    std::vector<uint8_t> bytes;
    const size_t max_bytes = static_cast<size_t>(max_decoded_frames) * 4;
    uint8_t chunk[32768];
    DWORD got = 0;
    while (ReadFile(h.r, chunk, sizeof(chunk), &got, nullptr) && got > 0) {
        const size_t keep = std::min<size_t>(got, max_bytes - bytes.size());
        bytes.insert(bytes.end(), chunk, chunk + keep);
        if (bytes.size() >= max_bytes) break;
    }
    const bool full = bytes.size() >= max_bytes;
    // Stopped reading at the length limit: the child would block on the pipe.
    CloseHandle(h.r);
    h.r = nullptr;
    if (WaitForSingleObject(h.proc, full ? 0 : 30000) == WAIT_TIMEOUT) TerminateProcess(h.proc, 1);
    DWORD exit_code = 1;
    if (!full && (!GetExitCodeProcess(h.proc, &exit_code) || exit_code != 0)) {
        error = "FFmpeg failed to decode audio file";
        return false;
    }
    const size_t frames = bytes.size() / 4;
    Clip decoded;
    decoded.stereo.resize(frames * 2);
    if (frames) std::memcpy(decoded.stereo.data(), bytes.data(), frames * 4);
    out = std::move(decoded);
    error.clear();
    return true;
}
} // namespace

bool decode_file(const fs::path& path, Clip& out, std::string& error,
                 const fs::path& ffmpeg_hint, bool allow_any_wav) {
    try {
        fs::path resolved;
        const std::string demux = resolve_demuxer(path, allow_any_wav, resolved);
#ifdef REPLAY_PICTURE_AVCODEC
        if (av_api().ensure(ffmpeg_hint)) {
            return decode_with_libav(resolved, demux, out, error, ffmpeg_hint);
        }
#endif
        if (demux == "wav") {
            return decode_wav_builtin(resolved, out, error);
        }
        return decode_with_ffmpeg_exe(resolved, demux, out, error, ffmpeg_hint);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool decode_film_sound(const fs::path& path, Clip& out, std::string& error) {
    error.clear();
    try {
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            const auto wave = path / L"audio.wav";
            return fs::is_regular_file(wave, ec) && decode_file(wave, out, error, {}, true);
        }
        if (!path.is_absolute() || !fs::is_regular_file(path, ec)) { error = "The film is no longer in its folder"; return false; }
#ifdef REPLAY_PICTURE_AVCODEC
        if (av_api().ensure({})) {
            if (decode_with_libav(path, {}, out, error, {})) return !out.stereo.empty();
            if (error == "No readable audio stream in file") error.clear();
            return false;
        }
#endif
        error = "The sound of films needs the FFmpeg files of the camera suite.";
    } catch (const std::exception& e) { error = e.what(); }
    return false;
}
} // namespace replay::audio
