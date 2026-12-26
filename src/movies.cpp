// SPDX-License-Identifier: GPL-3.0-only
#include "replay/movies.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#ifdef REPLAY_PICTURE_AVCODEC
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libswscale/swscale.h>
}
#endif

namespace replay::movies {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

constexpr unsigned kMaxDim = 16384;
constexpr std::uint64_t kMaxPixels = 7680ull * 4320;
std::atomic<unsigned long long> g_tempCounter{};

bool fail(std::string& error, const std::string& message) {
    error = message;
    return false;
}

bool ext_eq(const fs::path& p, const wchar_t* ending) {
    return _wcsicmp(p.extension().c_str(), ending) == 0;
}

bool is_hidden_name(const fs::path& name) {
    const auto& s = name.native();
    return s.empty() || s.front() == L'.';
}

char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool name_less_ci(const std::string& a, const std::string& b) {
    return std::lexicographical_compare(
        a.begin(), a.end(), b.begin(), b.end(),
        [](char x, char y) {
            return static_cast<unsigned char>(ascii_lower(x)) <
                   static_cast<unsigned char>(ascii_lower(y));
        });
}

std::string format_file_date(const fs::path& p) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data)) return {};
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&data.ftLastWriteTime, &local) ||
        !FileTimeToSystemTime(&local, &st))
        return {};
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

bool valid_dimensions(unsigned w, unsigned h) {
    return w > 0 && h > 0 && w <= kMaxDim && h <= kMaxDim &&
           static_cast<std::uint64_t>(w) * h <= kMaxPixels;
}

struct ComScope {
    bool initialized{};
    explicit ComScope(DWORD kind = COINIT_MULTITHREADED) {
        const HRESULT hr = CoInitializeEx(nullptr, kind);
        initialized = SUCCEEDED(hr);
    }
    ~ComScope() {
        if (initialized) CoUninitialize();
    }
};

std::vector<fs::path> list_png_frames(const fs::path& dir, std::uintmax_t* total_bytes = nullptr) {
    std::vector<fs::path> frames;
    std::uintmax_t bytes = 0;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        const auto status = item.symlink_status(ec);
        if (ec || !fs::is_regular_file(status)) continue;
        const auto sz = item.file_size(ec);
        if (!ec) bytes += sz;
        if (ext_eq(item.path(), L".png")) frames.push_back(item.path());
    }
    std::sort(frames.begin(), frames.end(), [](const fs::path& a, const fs::path& b) {
        return _wcsicmp(a.filename().c_str(), b.filename().c_str()) < 0;
    });
    if (total_bytes) *total_bytes = bytes;
    return frames;
}

#ifdef REPLAY_PICTURE_AVCODEC
// clang-format off
#define MOVIES_AV_FUNCTIONS(X) \
    X(avformat, avformat_open_input) \
    X(avformat, avformat_close_input) \
    X(avformat, avformat_find_stream_info) \
    X(avformat, av_find_best_stream) \
    X(avformat, av_read_frame) \
    X(avformat, av_seek_frame) \
    X(avcodec, avcodec_find_decoder) \
    X(avcodec, avcodec_alloc_context3) \
    X(avcodec, avcodec_free_context) \
    X(avcodec, avcodec_parameters_to_context) \
    X(avcodec, avcodec_open2) \
    X(avcodec, avcodec_send_packet) \
    X(avcodec, avcodec_receive_frame) \
    X(avcodec, avcodec_flush_buffers) \
    X(avcodec, av_packet_alloc) \
    X(avcodec, av_packet_free) \
    X(avcodec, av_packet_unref) \
    X(avutil, av_frame_alloc) \
    X(avutil, av_frame_free) \
    X(swscale, sws_getContext) \
    X(swscale, sws_scale) \
    X(swscale, sws_freeContext)
// clang-format on

struct Library {
    HMODULE handle{};
    ~Library() {
        if (handle) FreeLibrary(handle);
    }
    bool open(const fs::path& dir, const char* name, int major) {
        const auto path = dir / (std::string(name) + "-" + std::to_string(major) + ".dll");
        handle = LoadLibraryExW(path.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        return handle != nullptr;
    }
};

struct AvApi {
    Library avutil, avcodec, avformat, swscale;
    bool ready{};
#define DECL(lib, name) decltype(&::name) name{};
    MOVIES_AV_FUNCTIONS(DECL)
#undef DECL

    bool try_dir(const fs::path& dir) {
        if (!fs::is_directory(dir)) return false;
        if (!avutil.open(dir, "avutil", LIBAVUTIL_VERSION_MAJOR) ||
            !avcodec.open(dir, "avcodec", LIBAVCODEC_VERSION_MAJOR) ||
            !avformat.open(dir, "avformat", LIBAVFORMAT_VERSION_MAJOR) ||
            !swscale.open(dir, "swscale", LIBSWSCALE_VERSION_MAJOR)) {
            if (swscale.handle) { FreeLibrary(swscale.handle); swscale.handle = nullptr; }
            if (avformat.handle) { FreeLibrary(avformat.handle); avformat.handle = nullptr; }
            if (avcodec.handle) { FreeLibrary(avcodec.handle); avcodec.handle = nullptr; }
            if (avutil.handle) { FreeLibrary(avutil.handle); avutil.handle = nullptr; }
            return false;
        }
#define LOAD(lib, name)                                                                         \
    if (!(name = reinterpret_cast<decltype(name)>(GetProcAddress(lib.handle, #name))))          \
        return false;
        MOVIES_AV_FUNCTIONS(LOAD)
#undef LOAD
        return true;
    }

    AvApi() {
        HMODULE module{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&decoder_available), &module))
            return;
        wchar_t path[32768];
        const auto n = GetModuleFileNameW(module, path, 32768);
        if (!n || n == 32768) return;
        const auto base = fs::path(path).parent_path();
        if (try_dir(base / L"ReplayEditor" / L"ffmpeg") || try_dir(base)) {
            ready = true;
        }
    }
};

AvApi& av_api() {
    // Never freed: unloading FFmpeg while the game shuts down can hang the exit.
    static AvApi& api = *new AvApi;
    return api;
}

double rational_to_double(AVRational r) {
    return (r.den > 0 && r.num > 0) ? static_cast<double>(r.num) / static_cast<double>(r.den) : 0.0;
}

double stream_fps(const AVStream* stream) {
    if (!stream) return 0.0;
    double f = rational_to_double(stream->avg_frame_rate);
    if (f <= 0.0 || f > 1000.0) f = rational_to_double(stream->r_frame_rate);
    if (f <= 0.0 || f > 1000.0) f = 30.0;
    return f;
}

double compute_duration(const AVFormatContext* fmt, const AVStream* stream) {
    if (fmt && fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
        return static_cast<double>(fmt->duration) / static_cast<double>(AV_TIME_BASE);
    if (stream && stream->duration != AV_NOPTS_VALUE && stream->duration > 0 && stream->time_base.den > 0)
        return static_cast<double>(stream->duration) * stream->time_base.num / stream->time_base.den;
    if (stream && stream->nb_frames > 0) {
        const double fps = stream_fps(stream);
        if (fps > 0.0) return static_cast<double>(stream->nb_frames) / fps;
    }
    return 0.0;
}

void compute_fit(unsigned src_w, unsigned src_h, unsigned max_w, unsigned max_h,
                 unsigned& dst_w, unsigned& dst_h) {
    if (!src_w || !src_h || !max_w || !max_h) {
        dst_w = dst_h = 0;
        return;
    }
    if (src_w <= max_w && src_h <= max_h) {
        dst_w = src_w;
        dst_h = src_h;
        return;
    }
    const double scale = std::min(static_cast<double>(max_w) / src_w,
                                  static_cast<double>(max_h) / src_h);
    dst_w = std::max(1u, static_cast<unsigned>(std::lround(src_w * scale)));
    dst_h = std::max(1u, static_cast<unsigned>(std::lround(src_h * scale)));
}

bool convert_avframe_rgba(AvApi& api, const AVFrame* frame, SwsContext*& sws,
                          int& sws_src_w, int& sws_src_h, int& sws_src_fmt,
                          unsigned dst_w, unsigned dst_h, Frame& out) {
    if (!frame || frame->width <= 0 || frame->height <= 0 || !dst_w || !dst_h) return false;
    if (!sws || sws_src_w != frame->width || sws_src_h != frame->height ||
        sws_src_fmt != frame->format) {
        if (sws) api.sws_freeContext(sws);
        sws = api.sws_getContext(frame->width, frame->height, static_cast<AVPixelFormat>(frame->format),
                                 static_cast<int>(dst_w), static_cast<int>(dst_h), AV_PIX_FMT_RGBA,
                                 SWS_BILINEAR, nullptr, nullptr, nullptr);
        sws_src_w = frame->width;
        sws_src_h = frame->height;
        sws_src_fmt = frame->format;
    }
    if (!sws) return false;
    out.width = dst_w;
    out.height = dst_h;
    out.rgba.resize(static_cast<size_t>(dst_w) * dst_h * 4 + 64);
    uint8_t* dst[4] = {out.rgba.data()};
    int stride[4] = {static_cast<int>(dst_w * 4)};
    const int rows = api.sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
    if (rows != static_cast<int>(dst_h)) {
        out.rgba.clear();
        out.width = out.height = 0;
        return false;
    }
    out.rgba.resize(static_cast<size_t>(dst_w) * dst_h * 4);
    return true;
}
#endif

} // namespace

bool is_movie_extension(const fs::path& path) {
    return ext_eq(path, L".mp4") || ext_eq(path, L".mkv") ||
           ext_eq(path, L".mov") || ext_eq(path, L".webm");
}

bool decoder_available() {
#ifdef REPLAY_PICTURE_AVCODEC
    return av_api().ready;
#else
    return false;
#endif
}

Frame scale_fit(const Frame& src, unsigned max_width, unsigned max_height) {
    if (!src.width || !src.height || !max_width || !max_height ||
        src.rgba.size() < static_cast<size_t>(src.width) * src.height * 4)
        return {};
    if (src.width <= max_width && src.height <= max_height) return src;
    const double scale = std::min(static_cast<double>(max_width) / src.width,
                                  static_cast<double>(max_height) / src.height);
    const unsigned dst_w = std::max(1u, static_cast<unsigned>(std::lround(src.width * scale)));
    const unsigned dst_h = std::max(1u, static_cast<unsigned>(std::lround(src.height * scale)));
    Frame out;
    out.width = dst_w;
    out.height = dst_h;
    out.rgba.resize(static_cast<size_t>(dst_w) * dst_h * 4);
    for (unsigned y = 0; y < dst_h; ++y) {
        const unsigned sy = std::min(src.height - 1,
                                     static_cast<unsigned>((static_cast<std::uint64_t>(2 * y + 1) * src.height) / (2 * dst_h)));
        const auto* srow = src.rgba.data() + static_cast<size_t>(sy) * src.width * 4;
        auto* drow = out.rgba.data() + static_cast<size_t>(y) * dst_w * 4;
        for (unsigned x = 0; x < dst_w; ++x) {
            const unsigned sx = std::min(src.width - 1,
                                         static_cast<unsigned>((static_cast<std::uint64_t>(2 * x + 1) * src.width) / (2 * dst_w)));
            std::memcpy(drow + x * 4, srow + sx * 4, 4);
        }
    }
    return out;
}

void make_mini_preview(const Frame& src, std::uint32_t* dst, int dst_w, int dst_h) {
    if (!dst || dst_w <= 0 || dst_h <= 0) return;
    std::fill_n(dst, static_cast<size_t>(dst_w) * dst_h, 0xff000000u);
    if (!src.width || !src.height || src.rgba.size() < static_cast<size_t>(src.width) * src.height * 4)
        return;
    const int fit_w = std::max(1, std::min(dst_w, static_cast<int>(
        static_cast<std::uint64_t>(src.width) * dst_h / src.height)));
    const int fit_h = std::max(1, std::min(dst_h, static_cast<int>(
        static_cast<std::uint64_t>(src.height) * dst_w / src.width)));
    const int ox = (dst_w - fit_w) / 2;
    const int oy = (dst_h - fit_h) / 2;
    for (int y = 0; y < fit_h; ++y) {
        const unsigned sy = std::min(src.height - 1,
                                     static_cast<unsigned>((static_cast<std::uint64_t>(2 * y + 1) * src.height) / (2 * fit_h)));
        for (int x = 0; x < fit_w; ++x) {
            const unsigned sx = std::min(src.width - 1,
                                         static_cast<unsigned>((static_cast<std::uint64_t>(2 * x + 1) * src.width) / (2 * fit_w)));
            const auto* p = src.rgba.data() + (static_cast<size_t>(sy) * src.width + sx) * 4;
            dst[(oy + y) * dst_w + (ox + x)] =
                static_cast<std::uint32_t>(p[0]) |
                (static_cast<std::uint32_t>(p[1]) << 8) |
                (static_cast<std::uint32_t>(p[2]) << 16) |
                (static_cast<std::uint32_t>(p[3]) << 24);
        }
    }
}

bool write_png(const fs::path& path, const std::uint8_t* rgba, unsigned width, unsigned height,
               std::string& error) try {
    if (!rgba || !valid_dimensions(width, height))
        return fail(error, "Invalid PNG image dimensions");
    if (path.empty())
        return fail(error, "Empty PNG destination path");
    if (!path.parent_path().empty()) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) return fail(error, "Could not create destination directory: " + ec.message());
    }

    ComScope com;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return fail(error, "Could not initialize Windows Imaging Component");

    auto temp = path;
    temp += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(g_tempCounter.fetch_add(1));

    struct TempGuard {
        fs::path file;
        bool committed{};
        ~TempGuard() {
            if (!committed) {
                std::error_code ec;
                fs::remove(file, ec);
            }
        }
    } guard{temp};

    {
        ComPtr<IWICStream> stream;
        if (FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromFilename(temp.c_str(), GENERIC_WRITE)))
            return fail(error, "Could not open temporary PNG file");

        ComPtr<IWICBitmapEncoder> encoder;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
            FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
            return fail(error, "Could not initialize PNG encoder");

        ComPtr<IWICBitmapFrameEncode> frame;
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
            FAILED(frame->Initialize(nullptr)) ||
            FAILED(frame->SetSize(width, height)))
            return fail(error, "Could not configure PNG frame");

        WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&pixelFormat)))
            return fail(error, "Could not set PNG pixel format");

        const UINT stride = width * 4;
        const size_t total = static_cast<size_t>(stride) * height;
        std::vector<std::uint8_t> converted(total);
        const bool swapRB = IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppBGRA) != FALSE;
        if (swapRB) {
            for (size_t i = 0; i < total; i += 4) {
                converted[i + 0] = rgba[i + 2];
                converted[i + 1] = rgba[i + 1];
                converted[i + 2] = rgba[i + 0];
                converted[i + 3] = rgba[i + 3];
            }
        } else if (IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppRGBA)) {
            std::memcpy(converted.data(), rgba, total);
        } else {
            return fail(error, "Unsupported negotiated WIC PNG pixel format");
        }

        if (FAILED(frame->WritePixels(height, stride, static_cast<UINT>(converted.size()),
                                      converted.data())) ||
            FAILED(frame->Commit()) ||
            FAILED(encoder->Commit()))
            return fail(error, "Could not encode PNG pixels");
    }

    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail(error, "Could not publish PNG file: " + std::system_category().message(GetLastError()));
    guard.committed = true;
    error.clear();
    return true;
} catch (const std::exception& e) {
    return fail(error, e.what());
}

bool read_png(const fs::path& path, Frame& out, std::string& error) try {
    if (path.empty()) return fail(error, "Empty PNG path");
    ComScope com;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))))
        return fail(error, "Could not initialize Windows Imaging Component");

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)))
        return fail(error, "Could not open PNG file");

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)))
        return fail(error, "Could not read PNG frame");

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !valid_dimensions(w, h))
        return fail(error, "Invalid PNG dimensions");

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return fail(error, "Could not convert PNG to RGBA");

    const UINT stride = w * 4;
    Frame result;
    result.width = w;
    result.height = h;
    result.rgba.resize(static_cast<size_t>(stride) * h);
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(result.rgba.size()),
                                     result.rgba.data())))
        return fail(error, "Could not copy PNG pixels");
    out = std::move(result);
    error.clear();
    return true;
} catch (const std::exception& e) {
    return fail(error, e.what());
}

bool probe(const fs::path& path, Entry& entry, Frame* thumbnail, unsigned sequence_fps) try {
    if (thumbnail) *thumbnail = {};
    entry.duration_seconds = 0.0;
    entry.width = 0;
    entry.height = 0;
    entry.playable = false;
    entry.unplayable_reason.clear();

    if (entry.kind == Kind::png_sequence) {
        std::uintmax_t bytes = 0;
        auto frames = list_png_frames(path, &bytes);
        entry.frame_count = static_cast<unsigned>(frames.size());
        entry.bytes = bytes;
        if (frames.empty()) {
            entry.unplayable_reason = "PNG sequence contains no frames.";
            return false;
        }
        const unsigned fps = sequence_fps ? sequence_fps : 60u;
        entry.duration_seconds = static_cast<double>(frames.size()) / static_cast<double>(fps);
        Frame first;
        std::string readErr;
        if (read_png(frames.front(), first, readErr)) {
            entry.width = first.width;
            entry.height = first.height;
            entry.playable = true;
            if (thumbnail) *thumbnail = scale_fit(first, preview_max_width, preview_max_height);
            return true;
        }
        entry.unplayable_reason = readErr;
        return false;
    }

#ifdef REPLAY_PICTURE_AVCODEC
    auto& api = av_api();
    if (!api.ready) {
        entry.unplayable_reason = "In-editor video decoder libraries are not available.";
        return false;
    }
    AVFormatContext* fmt = nullptr;
    const std::string utf8 = path.u8string();
    if (api.avformat_open_input(&fmt, utf8.c_str(), nullptr, nullptr) < 0 || !fmt) {
        entry.unplayable_reason = "Could not open movie container.";
        return false;
    }
    struct Guard {
        AvApi& api;
        AVFormatContext* fmt{};
        AVCodecContext* ctx{};
        AVPacket* pkt{};
        AVFrame* frame{};
        SwsContext* sws{};
        ~Guard() {
            if (sws) api.sws_freeContext(sws);
            if (frame) api.av_frame_free(&frame);
            if (pkt) api.av_packet_free(&pkt);
            if (ctx) api.avcodec_free_context(&ctx);
            if (fmt) api.avformat_close_input(&fmt);
        }
    } g{api, fmt};

    if (api.avformat_find_stream_info(g.fmt, nullptr) < 0) {
        entry.unplayable_reason = "Could not inspect movie streams.";
        return false;
    }
    const int videoStream = api.av_find_best_stream(g.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (videoStream < 0) {
        entry.unplayable_reason = "No video stream found.";
        return false;
    }
    AVStream* st = g.fmt->streams[videoStream];
    entry.duration_seconds = compute_duration(g.fmt, st);
    if (st->codecpar && st->codecpar->width > 0 && st->codecpar->height > 0) {
        entry.width = static_cast<unsigned>(st->codecpar->width);
        entry.height = static_cast<unsigned>(st->codecpar->height);
    }
    if (!valid_dimensions(entry.width, entry.height)) {
        entry.unplayable_reason = "Unsupported video dimensions.";
        return false;
    }
    const AVCodec* codec = api.avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        entry.unplayable_reason = "No decoder for this video codec.";
        return false;
    }
    g.ctx = api.avcodec_alloc_context3(codec);
    g.pkt = api.av_packet_alloc();
    g.frame = api.av_frame_alloc();
    if (!g.ctx || !g.pkt || !g.frame ||
        api.avcodec_parameters_to_context(g.ctx, st->codecpar) < 0) {
        entry.unplayable_reason = "Could not configure video decoder.";
        return false;
    }
    g.ctx->thread_count = 1;
    if (api.avcodec_open2(g.ctx, codec, nullptr) < 0) {
        entry.unplayable_reason = "Could not open video decoder.";
        return false;
    }

    bool decoded = false;
    for (int tries = 0; tries < 256 && !decoded; ++tries) {
        const int r = api.av_read_frame(g.fmt, g.pkt);
        if (r < 0) {
            // Flush decoder at EOF for short videos.
            api.avcodec_send_packet(g.ctx, nullptr);
            if (api.avcodec_receive_frame(g.ctx, g.frame) == 0) decoded = true;
            break;
        }
        if (g.pkt->stream_index == videoStream) {
            if (api.avcodec_send_packet(g.ctx, g.pkt) >= 0 &&
                api.avcodec_receive_frame(g.ctx, g.frame) == 0) {
                decoded = true;
            }
        }
        api.av_packet_unref(g.pkt);
    }
    if (!decoded) {
        entry.unplayable_reason = "Could not decode a video frame.";
        return false;
    }
    entry.playable = true;
    if (thumbnail) {
        unsigned tw = 0, th = 0;
        compute_fit(static_cast<unsigned>(g.frame->width), static_cast<unsigned>(g.frame->height),
                    preview_max_width, preview_max_height, tw, th);
        int sw = 0, sh = 0, sf = -1;
        convert_avframe_rgba(api, g.frame, g.sws, sw, sh, sf, tw, th, *thumbnail);
    }
    return true;
#else
    (void)path;
    entry.unplayable_reason = "Built without in-editor video decoder support.";
    return false;
#endif
} catch (...) {
    entry.unplayable_reason = "Unexpected error inspecting export.";
    return false;
}

bool list(const fs::path& dir, std::vector<Entry>& entries, std::string& error,
          bool probe_media, unsigned sequence_fps) try {
    std::vector<Entry> found;
    std::error_code ec;
    if (fs::exists(dir, ec)) {
        if (ec) return fail(error, ec.message());
        for (const auto& item : fs::directory_iterator(dir)) {
            const auto& p = item.path();
            if (is_hidden_name(p.filename())) continue;
            const auto status = fs::symlink_status(p, ec);
            if (ec) continue;
            if (fs::is_regular_file(status)) {
                if (!is_movie_extension(p)) continue;
                Entry entry;
                entry.path = p;
                entry.name = p.filename().u8string();
                entry.kind = Kind::movie;
                entry.modified = item.last_write_time(ec);
                entry.date_text = format_file_date(p);
                entry.bytes = item.file_size(ec);
                if (probe_media) probe(p, entry, nullptr, sequence_fps);
                found.push_back(std::move(entry));
            } else if (fs::is_directory(status)) {
                std::uintmax_t bytes = 0;
                auto frames = list_png_frames(p, &bytes);
                if (frames.empty()) continue;
                Entry entry;
                entry.path = p;
                entry.name = p.filename().u8string();
                entry.kind = Kind::png_sequence;
                entry.modified = item.last_write_time(ec);
                entry.date_text = format_file_date(p);
                entry.bytes = bytes;
                entry.frame_count = static_cast<unsigned>(frames.size());
                entry.duration_seconds = static_cast<double>(frames.size()) /
                                         static_cast<double>(sequence_fps ? sequence_fps : 60u);
                if (probe_media) probe(p, entry, nullptr, sequence_fps);
                found.push_back(std::move(entry));
            }
        }
    }
    sort(found, SortOrder::newest);
    entries.swap(found);
    error.clear();
    return true;
} catch (const fs::filesystem_error& e) {
    return fail(error, e.what());
}

void sort(std::vector<Entry>& entries, SortOrder order) {
    switch (order) {
    case SortOrder::newest:
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (a.modified != b.modified) return a.modified > b.modified;
            return name_less_ci(a.name, b.name);
        });
        break;
    case SortOrder::name:
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (name_less_ci(a.name, b.name)) return true;
            if (name_less_ci(b.name, a.name)) return false;
            return a.path < b.path;
        });
        break;
    case SortOrder::longest:
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            const double da = std::isfinite(a.duration_seconds) ? a.duration_seconds : 0.0;
            const double db = std::isfinite(b.duration_seconds) ? b.duration_seconds : 0.0;
            if (da != db) return da > db;
            return name_less_ci(a.name, b.name);
        });
        break;
    case SortOrder::largest:
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (a.bytes != b.bytes) return a.bytes > b.bytes;
            return name_less_ci(a.name, b.name);
        });
        break;
    }
}

bool remove(const fs::path& export_dir, const fs::path& target, std::string& error) try {
    if (export_dir.empty() || target.empty())
        return fail(error, "Invalid export path");
    if (is_hidden_name(target.filename()) || target.filename() == L"." || target.filename() == L"..")
        return fail(error, "Refusing to delete hidden or relative entry");

    std::error_code ec;
    const auto canonDir = fs::weakly_canonical(export_dir, ec);
    if (ec || !fs::is_directory(canonDir))
        return fail(error, "Export folder does not exist");
    const auto canonParent = fs::weakly_canonical(target.parent_path(), ec);
    if (ec || canonParent != canonDir)
        return fail(error, "Target is outside the export folder");

    const auto status = fs::symlink_status(target, ec);
    if (ec || !fs::exists(status))
        return fail(error, "Finished export no longer exists");
    if (fs::is_symlink(status))
        return fail(error, "Refusing to delete symbolic link");

    if (fs::is_regular_file(status)) {
        if (!is_movie_extension(target))
            return fail(error, "Refusing to delete non-movie file");
        if (!fs::remove(target, ec) || ec)
            return fail(error, ec ? ec.message() : "Could not remove movie file");
        error.clear();
        return true;
    }
    if (fs::is_directory(status)) {
        if (list_png_frames(target).empty())
            return fail(error, "Refusing to delete directory that is not a PNG sequence");
        for (const auto& item : fs::directory_iterator(target)) {
            const bool ours = fs::is_regular_file(item.symlink_status()) &&
                (ext_eq(item.path(), L".png") || _wcsicmp(item.path().filename().c_str(), L"audio.wav") == 0);
            if (!ours) return fail(error, "The folder holds other files. Delete it in Explorer.");
        }
        fs::remove_all(target, ec);
        if (ec) return fail(error, ec.message());
        error.clear();
        return true;
    }
    return fail(error, "Unsupported export entry type");
} catch (const fs::filesystem_error& e) {
    return fail(error, e.what());
}

namespace {
std::mutex exports_lock;
fs::path exports_override;
fs::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR text = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &text)) && text) path = text;
    CoTaskMemFree(text);
    return path;
}
bool shell_allowed() {
    wchar_t value[4]{};
    return !GetEnvironmentVariableW(L"REPLAY_EDITOR_NO_SHELL", value, 4) || value[0] == L'0';
}
}

void set_exports_override(const fs::path& directory) {
    std::lock_guard lock(exports_lock);
    exports_override = directory;
}

fs::path exports_directory(const fs::path& data_root) {
    {
        std::lock_guard lock(exports_lock);
        if (exports_override.is_absolute()) return exports_override;
    }
    if (data_root.empty()) return {};
    // Asked from Windows, not from the environment: test runs redirect the latter.
    static const fs::path own = known_folder(FOLDERID_LocalAppData), videos = known_folder(FOLDERID_Videos);
    if (!own.empty() && !videos.empty() && data_root == own / "ReplayEditor") return videos / L"GTA VI";
    return data_root / "exports";
}

bool show_in_folder(const fs::path& file, std::string& error) try {
    std::error_code ec;
    if (!file.is_absolute() || !fs::exists(file, ec)) return fail(error, "The film is no longer in its folder");
    if (!shell_allowed()) { error.clear(); return true; }
    ComScope com(COINIT_APARTMENTTHREADED); // Explorer asks for it.
    PIDLIST_ABSOLUTE item = nullptr;
    const auto hr = SHParseDisplayName(file.c_str(), nullptr, &item, 0, nullptr);
    if (SUCCEEDED(hr)) {
        const auto opened = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        CoTaskMemFree(item);
        if (SUCCEEDED(opened)) { error.clear(); return true; }
    }
    return open_folder(file.parent_path(), error);
} catch (const std::exception& e) {
    return fail(error, e.what());
}

bool open_folder(const fs::path& dir, std::string& error) try {
    if (dir.empty()) return fail(error, "Export folder path is empty");
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return fail(error, "Could not create export folder: " + ec.message());
    if (!shell_allowed()) { error.clear(); return true; }
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32)
        return fail(error, "Could not open export folder in Explorer");
    error.clear();
    return true;
} catch (const std::exception& e) {
    return fail(error, e.what());
}

struct Player::Impl {
    fs::path path;
    Kind kind{Kind::movie};
    double duration{};
    double fps{60.0};
    unsigned src_w{}, src_h{};
    bool open_state{};

    // PNG sequence state
    std::vector<fs::path> png_frames;
    size_t last_png_index = SIZE_MAX;

#ifdef REPLAY_PICTURE_AVCODEC
    AVFormatContext* fmt{};
    AVCodecContext* ctx{};
    AVPacket* pkt{};
    AVFrame* frame{};
    AVFrame* incoming{}; // a failed read empties its frame; the last picture has to stay
    SwsContext* sws{};
    int sws_src_w{}, sws_src_h{}, sws_src_fmt{-1};
    int video_stream{-1};
    double current_pts{-1.0};
    bool has_frame{};
    bool frame_delivered{};
    Frame cached_frame;
#endif

    void close() {
        open_state = false;
        path.clear();
        duration = 0.0;
        fps = 60.0;
        src_w = src_h = 0;
        png_frames.clear();
        last_png_index = SIZE_MAX;
#ifdef REPLAY_PICTURE_AVCODEC
        auto& api = av_api();
        if (api.ready) {
            if (sws) api.sws_freeContext(sws);
            if (frame) api.av_frame_free(&frame);
            if (incoming) api.av_frame_free(&incoming);
            if (pkt) api.av_packet_free(&pkt);
            if (ctx) api.avcodec_free_context(&ctx);
            if (fmt) api.avformat_close_input(&fmt);
        }
        sws = nullptr;
        frame = incoming = nullptr;
        pkt = nullptr;
        ctx = nullptr;
        fmt = nullptr;
        sws_src_w = sws_src_h = 0;
        sws_src_fmt = -1;
        video_stream = -1;
        current_pts = -1.0;
        has_frame = false;
        cached_frame = {};
#endif
    }

    ~Impl() { close(); }

#ifdef REPLAY_PICTURE_AVCODEC
    // Fit the frame that was decoded last. Frames that are only passed on the way need none.
    bool show_av() {
        auto& api = av_api();
        unsigned tw = 0, th = 0;
        compute_fit(static_cast<unsigned>(frame->width), static_cast<unsigned>(frame->height),
                    player_max_width, player_max_height, tw, th);
        return convert_avframe_rgba(api, frame, sws, sws_src_w, sws_src_h, sws_src_fmt, tw, th, cached_frame);
    }
    bool decode_next_av(bool& eof) {
        eof = false;
        auto& api = av_api();
        for (;;) {
            const int rx = api.avcodec_receive_frame(ctx, incoming);
            if (rx == 0) {
                std::swap(frame, incoming);
                const AVStream* st = fmt->streams[video_stream];
                const int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE
                                       ? frame->best_effort_timestamp
                                       : frame->pts;
                if (ts != AV_NOPTS_VALUE && st->time_base.den > 0) {
                    const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
                    current_pts = std::max(0.0, static_cast<double>(ts - start) *
                                                    st->time_base.num / st->time_base.den);
                } else {
                    current_pts = has_frame ? (current_pts + 1.0 / std::max(1.0, fps)) : 0.0;
                }
                has_frame = true;
                frame_delivered = false;
                return true;
            }
            if (rx == AVERROR_EOF) {
                eof = true;
                return false;
            }
            if (rx != AVERROR(EAGAIN)) return false;

            bool sent = false;
            while (!sent) {
                const int rd = api.av_read_frame(fmt, pkt);
                if (rd < 0) {
                    api.avcodec_send_packet(ctx, nullptr);
                    sent = true;
                } else {
                    if (pkt->stream_index == video_stream) {
                        api.avcodec_send_packet(ctx, pkt);
                        sent = true;
                    }
                    api.av_packet_unref(pkt);
                }
            }
        }
    }
#endif
};

Player::Player() : impl_(std::make_unique<Impl>()) {}
Player::~Player() = default;

bool Player::open(const fs::path& path, std::string& error, unsigned sequence_fps) {
    close();
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::exists(status)) return fail(error, "Finished export not found");

    if (fs::is_directory(status)) {
        auto frames = list_png_frames(path);
        if (frames.empty()) return fail(error, "PNG sequence has no frames");
        Frame first;
        if (!read_png(frames.front(), first, error)) return false;
        impl_->kind = Kind::png_sequence;
        impl_->path = path;
        impl_->png_frames = std::move(frames);
        impl_->fps = static_cast<double>(sequence_fps ? sequence_fps : 60u);
        impl_->duration = static_cast<double>(impl_->png_frames.size()) / impl_->fps;
        impl_->src_w = first.width;
        impl_->src_h = first.height;
        impl_->open_state = true;
        error.clear();
        return true;
    }

#ifdef REPLAY_PICTURE_AVCODEC
    auto& api = av_api();
    if (!api.ready)
        return fail(error, "In-editor video decoder libraries are not available.");
    const std::string utf8 = path.u8string();
    if (api.avformat_open_input(&impl_->fmt, utf8.c_str(), nullptr, nullptr) < 0 || !impl_->fmt) {
        close();
        return fail(error, "Could not open movie file");
    }
    if (api.avformat_find_stream_info(impl_->fmt, nullptr) < 0) {
        close();
        return fail(error, "Could not read movie stream info");
    }
    impl_->video_stream = api.av_find_best_stream(impl_->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (impl_->video_stream < 0) {
        close();
        return fail(error, "No video stream found");
    }
    AVStream* st = impl_->fmt->streams[impl_->video_stream];
    const AVCodec* codec = api.avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        close();
        return fail(error, "Unsupported video codec");
    }
    impl_->ctx = api.avcodec_alloc_context3(codec);
    impl_->pkt = api.av_packet_alloc();
    impl_->frame = api.av_frame_alloc();
    impl_->incoming = api.av_frame_alloc();
    if (!impl_->ctx || !impl_->pkt || !impl_->frame || !impl_->incoming ||
        api.avcodec_parameters_to_context(impl_->ctx, st->codecpar) < 0) {
        close();
        return fail(error, "Could not initialize video decoder");
    }
    // Enough for a 4K film without taking the game's processors.
    impl_->ctx->thread_count = std::clamp(static_cast<int>(std::thread::hardware_concurrency() / 4), 1, 4);
    if (api.avcodec_open2(impl_->ctx, codec, nullptr) < 0) {
        close();
        return fail(error, "Could not open video decoder");
    }
    impl_->kind = Kind::movie;
    impl_->path = path;
    impl_->fps = stream_fps(st);
    impl_->duration = compute_duration(impl_->fmt, st);
    impl_->src_w = static_cast<unsigned>(std::max(0, st->codecpar->width));
    impl_->src_h = static_cast<unsigned>(std::max(0, st->codecpar->height));
    bool eof = false;
    if (!impl_->decode_next_av(eof) || !impl_->show_av()) {
        close();
        return fail(error, "Could not decode first video frame");
    }
    impl_->open_state = true;
    error.clear();
    return true;
#else
    return fail(error, "Built without in-editor video decoder support.");
#endif
}

void Player::close() { impl_->close(); }
bool Player::is_open() const { return impl_->open_state; }
const fs::path& Player::path() const { return impl_->path; }
double Player::duration_seconds() const { return impl_->duration; }
double Player::fps() const { return impl_->fps; }
unsigned Player::source_width() const { return impl_->src_w; }
unsigned Player::source_height() const { return impl_->src_h; }

bool Player::read_at(double target_seconds, Frame& out, bool& frame_changed, std::string& error) {
    frame_changed = false;
    if (!impl_->open_state) return fail(error, "No finished movie is open");
    target_seconds = std::max(0.0, std::isfinite(target_seconds) ? target_seconds : 0.0);

    if (impl_->kind == Kind::png_sequence) {
        if (impl_->png_frames.empty()) return fail(error, "Empty PNG sequence");
        const size_t idx = std::min(impl_->png_frames.size() - 1,
                                    static_cast<size_t>(std::floor(target_seconds * impl_->fps)));
        if (idx == impl_->last_png_index) {
            error.clear();
            return true;
        }
        Frame raw;
        if (!read_png(impl_->png_frames[idx], raw, error)) return false;
        out = scale_fit(raw, player_max_width, player_max_height);
        impl_->last_png_index = idx;
        frame_changed = true;
        error.clear();
        return true;
    }

#ifdef REPLAY_PICTURE_AVCODEC
    auto& api = av_api();
    const double frame_step = 1.0 / std::max(1.0, impl_->fps);
    // Seek when jumping backwards or jumping far forward (> 1.5s).
    if (!impl_->has_frame || target_seconds + 0.001 < impl_->current_pts ||
        target_seconds - impl_->current_pts > 1.5) {
        AVStream* st = impl_->fmt->streams[impl_->video_stream];
        const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
        const int64_t target_ts =
            start + (st->time_base.num > 0
                         ? static_cast<int64_t>(target_seconds * st->time_base.den / st->time_base.num)
                         : 0);
        api.av_seek_frame(impl_->fmt, impl_->video_stream, target_ts, AVSEEK_FLAG_BACKWARD);
        api.avcodec_flush_buffers(impl_->ctx);
        impl_->has_frame = false;
        impl_->current_pts = -1.0;
        bool eof = false;
        if (!impl_->decode_next_av(eof)) {
            return fail(error, "Could not decode frame after seek");
        }
        frame_changed = true;
    }
    int steps = 0;
    while (impl_->current_pts + frame_step * 0.5 < target_seconds && steps < 180) {
        bool eof = false;
        if (!impl_->decode_next_av(eof)) break;
        frame_changed = true;
        ++steps;
    }
    if (frame_changed || !impl_->frame_delivered) {
        if (!impl_->show_av()) return fail(error, "Could not show the film's picture");
        out = impl_->cached_frame;
        impl_->frame_delivered = true;
        frame_changed = true;
    }
    error.clear();
    return true;
#else
    return fail(error, "Built without in-editor video decoder support.");
#endif
}

} // namespace replay::movies
