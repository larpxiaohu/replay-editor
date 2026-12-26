// SPDX-License-Identifier: GPL-3.0-only
#include "codec.hpp"
#ifdef REPLAY_PICTURE_AVCODEC
#include "replay/fault_guard.hpp"
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>
#include <windows.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace replay::picture {
namespace {
// clang-format off
#define PICTURE_AV_FUNCTIONS(X) \
    X(avcodec, avcodec_find_encoder_by_name) \
    X(avcodec, avcodec_find_decoder) \
    X(avcodec, avcodec_alloc_context3) \
    X(avcodec, avcodec_free_context) \
    X(avcodec, avcodec_open2) \
    X(avcodec, avcodec_send_frame) \
    X(avcodec, avcodec_receive_packet) \
    X(avcodec, avcodec_send_packet) \
    X(avcodec, avcodec_receive_frame) \
    X(avcodec, av_packet_alloc) \
    X(avcodec, av_packet_free) \
    X(avcodec, av_new_packet) \
    X(avutil, av_frame_alloc) \
    X(avutil, av_frame_free) \
    X(avutil, av_frame_get_buffer) \
    X(avutil, av_frame_make_writable) \
    X(avutil, av_opt_set) \
    X(swscale, sws_getContext) \
    X(swscale, sws_scale) \
    X(swscale, sws_freeContext)
// clang-format on
struct Library {
    HMODULE handle{};
    ~Library() {
        if (handle)
            FreeLibrary(handle);
    }
    bool open(const std::filesystem::path &dir, const char *name, int major) {
        auto path = dir / (std::string(name) + "-" + std::to_string(major) + ".dll");
        handle = LoadLibraryExW(path.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        return handle != nullptr;
    }
};
struct Api {
    Library avutil, avcodec, swscale;
    bool ready{};
#define DECL(lib, name) decltype(&::name) name{};
    PICTURE_AV_FUNCTIONS(DECL)
#undef DECL
    Api() {
        HMODULE module{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&decodeH264), &module))
            return;
        wchar_t path[32768];
        auto n = GetModuleFileNameW(module, path, 32768);
        if (!n || n == 32768)
            return;
        auto dir = std::filesystem::path(path).parent_path() / L"ReplayEditor" / L"ffmpeg";
        if (!avutil.open(dir, "avutil", LIBAVUTIL_VERSION_MAJOR) ||
            !avcodec.open(dir, "avcodec", LIBAVCODEC_VERSION_MAJOR) ||
            !swscale.open(dir, "swscale", LIBSWSCALE_VERSION_MAJOR))
            return;
#define LOAD(lib, name)                                                                                      \
    if (!(name = reinterpret_cast<decltype(name)>(GetProcAddress(lib.handle, #name))))                       \
        return;
        PICTURE_AV_FUNCTIONS(LOAD)
#undef LOAD
        ready = true;
    }
};
Api &api() {
    // Kept until the process ends: freeing libraries while Windows unloads us can hang the exit.
    static Api& a = *new Api;
    return a;
}
struct Codec {
    AVCodecContext *ctx{};
    AVFrame *frame{};
    AVPacket *packet{};
    SwsContext *scale{};
    ~Codec() {
        auto &a = api();
        if (scale)
            a.sws_freeContext(scale);
        if (frame)
            a.av_frame_free(&frame);
        if (packet)
            a.av_packet_free(&packet);
        if (ctx)
            a.avcodec_free_context(&ctx);
    }
    bool allocate(const AVCodec *codec) {
        auto &a = api();
        return codec && (ctx = a.avcodec_alloc_context3(codec)) && (packet = a.av_packet_alloc()) &&
               (frame = a.av_frame_alloc());
    }
};
// Independent samples must carry their own SPS, PPS and IDR.
bool independent(const uint8_t *data, int size) {
    bool sps = false, pps = false;
    for (int i = 2; i + 1 < size; ++i) {
        if (data[i] != 1 || data[i - 1] || data[i - 2])
            continue;
        switch (data[++i] & 31) {
        case 7:
            sps = true;
            break;
        case 8:
            pps = true;
            break;
        case 5:
            return sps && pps;
        }
    }
    return false;
}
bool validSize(unsigned w, unsigned h) {
    return w && h && w <= max_dimension && h <= max_dimension && uint64_t(w) * h <= max_pixels;
}
} // namespace
struct HardwareEncoder::State {
    Codec io;
    bool amd{};
    ~State() {
        // AMD's driver now and then never returns from closing its encoder. Whoever waits
        // for it takes no more pictures, so it is closed where nobody waits.
        if (!amd || !io.ctx) return;
        auto* ctx = std::exchange(io.ctx, nullptr);
        try {
            std::thread([ctx]() mutable {
                safety::attempt([&] { api().avcodec_free_context(&ctx); });
            }).detach();
        } catch (const std::exception&) { /* No thread to be had: it stays open. */ }
    }
    bool start(const char *encoder, unsigned w, unsigned h, bool bgra) {
        auto &a = api();
        auto codec = a.avcodec_find_encoder_by_name(encoder);
        if (!io.allocate(codec))
            return false;
        auto c = io.ctx;
        c->width = w;
        c->height = h;
        c->pix_fmt = AV_PIX_FMT_NV12;
        c->time_base = {1, 60};
        c->framerate = {60, 1};
        c->gop_size = 1;
        c->max_b_frames = 0;
        c->bit_rate = 24000000;
        c->rc_max_rate = c->bit_rate;
        c->rc_buffer_size = 1000000;
        c->flags |= AV_CODEC_FLAG_LOW_DELAY;
        auto opt = [&](const char *key, const char *value) { a.av_opt_set(c->priv_data, key, value, 0); };
        if (!std::strcmp(encoder, "h264_nvenc")) {
            opt("preset", "p1");
            opt("tune", "ull");
            opt("zerolatency", "1");
            opt("delay", "0");
        } else if (!std::strcmp(encoder, "h264_amf")) {
            amd = true;
            opt("usage", "ultralowlatency");
            opt("latency", "1");
            opt("async_depth", "1");
            opt("header_spacing", "1");
        } else {
            opt("preset", "veryfast");
            opt("forced_idr", "1");
            opt("repeat_pps", "1");
            opt("async_depth", "1");
        }
        if (a.avcodec_open2(c, codec, nullptr) < 0)
            return false;
        io.frame->format = c->pix_fmt;
        io.frame->width = w;
        io.frame->height = h;
        io.scale = a.sws_getContext(w, h, bgra ? AV_PIX_FMT_BGRA : AV_PIX_FMT_RGBA, w, h, c->pix_fmt,
                                    SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        return io.scale && a.av_frame_get_buffer(io.frame, 32) >= 0;
    }
    Bytes push(const Bytes &rgb) {
        auto &a = api();
        auto f = io.frame;
        if (a.av_frame_make_writable(f) < 0)
            return {};
        const uint8_t *src[4] = {rgb.data()};
        int stride[4] = {f->width * 4};
        if (a.sws_scale(io.scale, src, stride, 0, f->height, f->data, f->linesize) != f->height)
            return {};
        ++f->pts;
        f->pict_type = AV_PICTURE_TYPE_I;
        if (a.avcodec_send_frame(io.ctx, f) < 0 || a.avcodec_receive_packet(io.ctx, io.packet) < 0)
            return {};
        auto p = io.packet;
        if (!(p->flags & AV_PKT_FLAG_KEY) || p->size > 8 * 1024 * 1024 || !independent(p->data, p->size))
            return {};
        return {p->data, p->data + p->size};
    }
    bool bgra{};
};
HardwareEncoder::HardwareEncoder() = default;
HardwareEncoder::~HardwareEncoder() = default;
void HardwareEncoder::close() { state_.reset(); }
void HardwareEncoder::abandon() { (void)state_.release(); }
Bytes HardwareEncoder::encode(const Bytes &rgb, unsigned w, unsigned h, bool bgra) {
    if (!validSize(w, h) || (w & 1) || (h & 1) || rgb.size() != size_t(w) * h * 4 || !api().ready)
        return {};
    if (state_ && state_->io.ctx->width == int(w) && state_->io.ctx->height == int(h) && state_->bgra == bgra)
        return state_->push(rgb);
    state_.reset();
    for (auto name : {"h264_nvenc", "h264_amf", "h264_qsv"}) {
        auto s = std::make_unique<State>();
        if (!s->start(name, w, h, bgra))
            continue;
        s->io.frame->pts = 0;
        auto packet = s->push(rgb);
        if (packet.empty())
            continue;
        s->bgra = bgra;
        state_ = std::move(s);
        return packet;
    }
    return {};
}
Bytes decodeH264(const Bytes &bytes, unsigned w, unsigned h) {
    auto &a = api();
    if (!a.ready || !validSize(w, h) || bytes.empty() || bytes.size() > 8 * 1024 * 1024)
        return {};
    Codec io;
    auto codec = a.avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!io.allocate(codec))
        return {};
    io.ctx->thread_count = 1;
    // Hardware H.264 encoders (e.g. NVENC at 3440x1440 -> coded 3456x1440) and
    // FFmpeg SIMD buffer alignment pad coded dimensions beyond 16-pixel macroblocks.
    io.ctx->max_pixels = ((w + 127u) & ~127u) * uint64_t((h + 127u) & ~127u);
    if (a.avcodec_open2(io.ctx, codec, nullptr) < 0 || a.av_new_packet(io.packet, int(bytes.size())) < 0)
        return {};
    std::memcpy(io.packet->data, bytes.data(), bytes.size());
    if (a.avcodec_send_packet(io.ctx, io.packet) < 0 || a.avcodec_receive_frame(io.ctx, io.frame) < 0)
        return {};
    auto f = io.frame;
    if (f->width != int(w) || f->height != int(h))
        return {};
    io.scale = a.sws_getContext(w, h, AVPixelFormat(f->format), w, h, AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR,
                                nullptr, nullptr, nullptr);
    if (!io.scale)
        return {};
    Bytes pixels(size_t(w) * h * 4 + 64);
    uint8_t *dst[4] = {pixels.data()};
    int pitch[4] = {int(w * 4)};
    if (a.sws_scale(io.scale, f->data, f->linesize, 0, h, dst, pitch) != int(h))
        return {};
    pixels.resize(size_t(w) * h * 4);
    return pixels;
}
} // namespace replay::picture
#else
namespace replay::picture {
struct HardwareEncoder::State {};
HardwareEncoder::HardwareEncoder() = default;
HardwareEncoder::~HardwareEncoder() = default;
void HardwareEncoder::close() { state_.reset(); }
void HardwareEncoder::abandon() { (void)state_.release(); }
Bytes HardwareEncoder::encode(const Bytes &, unsigned, unsigned, bool) { return {}; }
Bytes decodeH264(const Bytes &, unsigned, unsigned) { return {}; }
} // namespace replay::picture
#endif
