// SPDX-License-Identifier: GPL-3.0-only
#include "picture/track.hpp"
#include "replay/audio.hpp"
#include "replay/clip_format.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <wincodec.h>
#include <wrl/client.h>

namespace fs = std::filesystem;
using namespace replay;

namespace {
std::string fourcc_str(uint32_t tag) {
    std::string s(4, '?');
    for (int i = 0; i < 4; ++i) {
        unsigned char c = static_cast<unsigned char>((tag >> (8 * i)) & 0xFF);
        s[i] = (c >= 32 && c < 127) ? static_cast<char>(c) : '.';
    }
    return s;
}

uint64_t read_le(const uint8_t* p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}

bool write_png_rgba(const fs::path& path, unsigned w, unsigned h, const uint8_t* rgba) {
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))))
        return false;
    Microsoft::WRL::ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    if (FAILED(frame->SetSize(w, h))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt))) return false;
    std::vector<uint8_t> bgra(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        bgra[i * 4 + 0] = rgba[i * 4 + 2];
        bgra[i * 4 + 1] = rgba[i * 4 + 1];
        bgra[i * 4 + 2] = rgba[i * 4 + 0];
        bgra[i * 4 + 3] = rgba[i * 4 + 3];
    }
    if (FAILED(frame->WritePixels(h, w * 4, w * h * 4, bgra.data()))) return false;
    if (FAILED(frame->Commit())) return false;
    return SUCCEEDED(encoder->Commit());
}

struct FrameStats {
    uint8_t minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
    double meanY = 0.0;
    size_t nonBlack = 0;
    size_t total = 0;
};

FrameStats analyze_rgba(const uint8_t* rgba, unsigned w, unsigned h) {
    FrameStats s;
    s.total = size_t(w) * h;
    double sumY = 0.0;
    for (size_t i = 0; i < s.total; ++i) {
        const uint8_t r = rgba[i * 4 + 0];
        const uint8_t g = rgba[i * 4 + 1];
        const uint8_t b = rgba[i * 4 + 2];
        s.minR = std::min(s.minR, r); s.maxR = std::max(s.maxR, r);
        s.minG = std::min(s.minG, g); s.maxG = std::max(s.maxG, g);
        s.minB = std::min(s.minB, b); s.maxB = std::max(s.maxB, b);
        const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        sumY += y;
        if (r > 2 || g > 2 || b > 2) ++s.nonBlack;
    }
    if (s.total) s.meanY = sumY / double(s.total);
    return s;
}

struct RawFrame {
    uint64_t pts;
    uint64_t last;
    size_t bytes;
};

int inspect_clip(const fs::path& clipPath, const fs::path& dumpDir, const std::vector<double>& times) {
    format::Clip clip;
    std::string error;
    if (!format::load(clipPath, clip, error)) {
        std::cerr << "FAIL load " << clipPath.u8string() << ": " << error << "\n";
        return 1;
    }
    std::cout << "=== CLIP: " << clipPath.filename().u8string() << " ===\n";
    std::cout << "  file_bytes=" << fs::file_size(clipPath)
              << " duration_ms=" << clip.duration_ms
              << " (" << (clip.duration_ms * 0.001) << " s)"
              << " tracks=" << clip.tracks.size();
    if (!clip.assets.empty()) std::cout << " assets=" << clip.assets.size();
    std::cout << "\n";

    const format::Track* pictTrack = nullptr;
    for (size_t i = 0; i < clip.tracks.size(); ++i) {
        const auto& t = clip.tracks[i];
        std::cout << "  track[" << i << "] tag=" << fourcc_str(t.tag)
                  << " version=" << t.version
                  << " payload_bytes=" << t.payload.size() << "\n";
        if (t.tag == picture::Clip::tag) pictTrack = &t;
        if (t.tag == format::fourcc('W', 'A', 'V', 'E')) {
            audio::Clip pcm;
            std::istringstream wave(std::string(t.payload.begin(), t.payload.end()), std::ios::binary);
            if (audio::Clip::read_wave(wave, pcm)) {
                const size_t frames = pcm.stereo.size() / 2;
                int16_t peak = 0;
                for (int16_t s : pcm.stereo) peak = std::max<int16_t>(peak, s == INT16_MIN ? 32767 : std::abs(s));
                std::cout << "    WAVE: stereo_frames=" << frames
                          << " duration_s=" << (double(frames) / audio::rate)
                          << " peak_sample=" << peak << "\n";
            } else {
                std::cout << "    WAVE: parse FAILED\n";
            }
        }
    }

    if (!pictTrack) {
        std::cout << "  PICT: MISSING\n";
        return 0;
    }

    // Parse raw PICT header + frames
    const auto& p = pictTrack->payload;
    if (p.size() < 20) {
        std::cout << "  PICT: payload too small (" << p.size() << ")\n";
        return 1;
    }
    const bool gaps = pictTrack->version > 3;
    const bool isH264 = pictTrack->version == 2 || pictTrack->version == 5;
    const bool isHdr = pictTrack->version == 3 || pictTrack->version == 6;
    const unsigned w = unsigned(read_le(p.data() + 0, 4));
    const unsigned h = unsigned(read_le(p.data() + 4, 4));
    const uint64_t durUs = read_le(p.data() + 8, 8);
    const uint64_t count = read_le(p.data() + 16, 4);
    const char* fmtName = isHdr ? "HDR-PQ10" : (isH264 ? "H264-IDR" : "BC1");
    std::cout << "  PICT raw header: version=" << pictTrack->version
              << " format=" << fmtName
              << " gaps_flag=" << (gaps ? 1 : 0)
              << " resolution=" << w << "x" << h
              << " duration_us=" << durUs << " (" << (durUs * 1e-6) << " s)"
              << " frame_count=" << count << "\n";

    std::vector<RawFrame> frames;
    size_t pos = 20;
    const size_t fixedBlock = isHdr ? size_t(w) * h * 4 : size_t((w + 3) / 4) * ((h + 3) / 4) * 8;
    for (uint64_t i = 0; i < count && pos < p.size(); ++i) {
        if (pos + (gaps ? 16 : 8) + (isH264 ? 4 : 0) > p.size()) break;
        const uint64_t pts = read_le(p.data() + pos, 8); pos += 8;
        const uint64_t last = gaps ? read_le(p.data() + pos, 8) : durUs; if (gaps) pos += 8;
        const size_t sz = isH264 ? size_t(read_le(p.data() + pos, 4)) : fixedBlock; if (isH264) pos += 4;
        frames.push_back({pts, last, sz});
        pos += sz;
    }
    std::cout << "  PICT parsed raw frames=" << frames.size() << " consumed=" << pos << "/" << p.size() << "\n";
    if (!frames.empty()) {
        size_t minB = frames[0].bytes, maxB = frames[0].bytes, sumB = 0;
        for (const auto& f : frames) {
            minB = std::min(minB, f.bytes);
            maxB = std::max(maxB, f.bytes);
            sumB += f.bytes;
        }
        std::cout << "  first_frame: pts=" << frames.front().pts << " us (" << (frames.front().pts * 1e-6)
                  << " s) last=" << frames.front().last << " us (" << (frames.front().last * 1e-6) << " s)\n";
        std::cout << "  last_frame:  pts=" << frames.back().pts << " us (" << (frames.back().pts * 1e-6)
                  << " s) last=" << frames.back().last << " us (" << (frames.back().last * 1e-6) << " s)\n";
        std::cout << "  frame_bytes: min=" << minB << " max=" << maxB << " avg=" << (sumB / frames.size()) << "\n";

        // Build armed / disarmed intervals across [0, durUs]
        struct Seg { uint64_t a, b; bool armed; size_t count; };
        std::vector<Seg> segs;
        if (frames.front().pts > 0) {
            segs.push_back({0, frames.front().pts, false, 0});
        }
        uint64_t curA = frames.front().pts;
        uint64_t curB = frames.front().last;
        size_t curN = 1;
        for (size_t i = 1; i < frames.size(); ++i) {
            const auto& f = frames[i];
            if (f.pts <= curB + 1) {
                // Continuous armed interval (or previous frame held until next frame's pts)
                curB = std::max(curB, f.last);
                ++curN;
            } else {
                segs.push_back({curA, curB, true, curN});
                segs.push_back({curB + 1, f.pts, false, 0});
                curA = f.pts;
                curB = f.last;
                curN = 1;
            }
        }
        segs.push_back({curA, curB, true, curN});
        if (curB < durUs) {
            segs.push_back({curB + 1, durUs, false, 0});
        }
        uint64_t coveredUs = 0;
        std::cout << "  intervals (" << segs.size() << "):\n";
        for (const auto& s : segs) {
            if (s.armed) coveredUs += (s.b >= s.a ? (s.b - s.a) : 0);
            std::cout << "    [" << (s.a * 1e-6) << " s .. " << (s.b * 1e-6) << " s] ("
                      << s.a << " .. " << s.b << " us) "
                      << (s.armed ? "ARMED" : "DISARMED/GAP")
                      << " frames=" << s.count << "\n";
        }
        const double pct = durUs ? (100.0 * double(coveredUs) / double(durUs)) : 0.0;
        std::cout << "  coverage: " << (coveredUs * 1e-6) << " s / " << (durUs * 1e-6)
                  << " s (" << pct << "%)\n";

        // Print first 5 and last 5 frames
        const size_t show = std::min<size_t>(5, frames.size());
        std::cout << "  first " << show << " frames:\n";
        for (size_t i = 0; i < show; ++i) {
            std::cout << "    [" << i << "] pts=" << (frames[i].pts * 1e-6)
                      << "s last=" << (frames[i].last * 1e-6) << "s bytes=" << frames[i].bytes << "\n";
        }
        if (frames.size() > show) {
            std::cout << "  last " << show << " frames:\n";
            for (size_t i = frames.size() - show; i < frames.size(); ++i) {
                std::cout << "    [" << i << "] pts=" << (frames[i].pts * 1e-6)
                          << "s last=" << (frames[i].last * 1e-6) << "s bytes=" << frames[i].bytes << "\n";
            }
        }
    }

    auto parsed = picture::Clip::parse(*pictTrack);
    std::cout << "  picture::Clip::parse=" << (parsed ? "OK" : "FAILED") << "\n";
    if (!parsed) return 1;

    if (!times.empty()) {
        if (!dumpDir.empty()) fs::create_directories(dumpDir);
        const std::string stem = clipPath.stem().u8string();
        for (double sec : times) {
            const uint64_t pts = uint64_t(std::llround(std::max(0.0, sec) * 1e6));
            auto ft = parsed->frame_time(pts);
            auto win = parsed->sample(pts);
            std::cout << "  sample t=" << sec << "s (" << pts << " us): frame_time="
                      << (ft ? std::to_string(*ft) + " us" : "NONE");
            if (!win) {
                std::cout << " -> NO PICTURE\n";
                continue;
            }
            const uint8_t* rgba = win->sample(pts);
            if (!rgba) {
                std::cout << " -> window->sample(pts) returned NULL!\n";
                continue;
            }
            const auto st = analyze_rgba(rgba, parsed->width(), parsed->height());
            std::cout << " -> DECODED meanY=" << st.meanY
                      << " R=[" << int(st.minR) << "," << int(st.maxR) << "]"
                      << " G=[" << int(st.minG) << "," << int(st.maxG) << "]"
                      << " B=[" << int(st.minB) << "," << int(st.maxB) << "]"
                      << " nonBlack=" << st.nonBlack << "/" << st.total;
            if (!dumpDir.empty()) {
                char name[256];
                std::snprintf(name, sizeof(name), "%s_t%.3fs.png", stem.c_str(), sec);
                const fs::path outPng = dumpDir / name;
                const bool wrote = write_png_rgba(outPng, parsed->width(), parsed->height(), rgba);
                std::cout << " png=" << (wrote ? outPng.u8string() : "WRITE_FAILED");
            }
            std::cout << "\n";
        }
    }
    return 0;
}

int self_test() {
    // Minimal smoke check that Clip::parse + sample work on a 1-frame BC1 clip.
    const unsigned w = 8, h = 8;
    format::Track tr{picture::Clip::tag, 1, {}};
    auto put = [&](uint64_t v, unsigned n) {
        while (n--) { tr.payload.push_back(uint8_t(v)); v >>= 8; }
    };
    put(w, 4); put(h, 4); put(1000000, 8); put(1, 4);
    put(0, 8);
    // 2x2 BC1 blocks (each 8 bytes), solid white (c0=0xFFFF, c1=0xFFFF, idx=0)
    for (int i = 0; i < 4; ++i) {
        tr.payload.push_back(0xFF); tr.payload.push_back(0xFF);
        tr.payload.push_back(0xFF); tr.payload.push_back(0xFF);
        tr.payload.push_back(0); tr.payload.push_back(0); tr.payload.push_back(0); tr.payload.push_back(0);
    }
    auto parsed = picture::Clip::parse(tr);
    assert(parsed && parsed->frames() == 1);
    auto cov = parsed->coverage();
    assert(cov.has_picture() && cov.complete() && cov.percent() > 99.9f);
    auto win = parsed->sample(500000);
    assert(win);
    const uint8_t* rgba = win->sample(500000);
    assert(rgba && rgba[0] == 255 && rgba[1] == 255 && rgba[2] == 255);
    return 0;
}

int self_test_gaps() {
    // Test offline inspection + interval/coverage calculation + PNG dump on a synthetic .vclip with a disarmed gap.
    const auto base = fs::current_path() / ("clip-inspect-gaps-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { std::error_code e; fs::remove_all(dir, e); }
    } cleanup{base};

    const unsigned w = 8, h = 8;
    format::Track tr{picture::Clip::tag, 4, {}}; // BC1 with gaps
    auto put = [&](uint64_t v, unsigned n) {
        while (n--) { tr.payload.push_back(uint8_t(v)); v >>= 8; }
    };
    // 1.0s duration: [0..250ms] armed (white), [250ms..750ms) disarmed gap, [750ms..1.0s] armed (white) => 50% coverage.
    put(w, 4); put(h, 4); put(1000000, 8); put(2, 4);
    auto push_white_blocks = [&] {
        for (int i = 0; i < 4; ++i) {
            tr.payload.push_back(0xFF); tr.payload.push_back(0xFF);
            tr.payload.push_back(0xFF); tr.payload.push_back(0xFF);
            tr.payload.push_back(0); tr.payload.push_back(0); tr.payload.push_back(0); tr.payload.push_back(0);
        }
    };
    put(0, 8); put(249999, 8); push_white_blocks();
    put(750000, 8); put(1000000, 8); push_white_blocks();

    const fs::path clipPath = base / L"gapped.vclip";
    std::string err;
    assert(format::save(clipPath, format::Clip{1000, {tr}}, err));

    bool hasPic = false;
    float covPct = -1.f;
    assert(picture::inspect_file_coverage(clipPath, hasPic, covPct));
    assert(hasPic && std::abs(covPct - 50.f) < 0.5f);

    const fs::path dumpDir = base / L"pngs";
    assert(inspect_clip(clipPath, dumpDir, {0.1, 0.5, 0.8}) == 0);
    assert(fs::is_regular_file(dumpDir / L"gapped_t0.100s.png"));
    assert(!fs::exists(dumpDir / L"gapped_t0.500s.png")); // disarmed gap => no PNG
    assert(fs::is_regular_file(dumpDir / L"gapped_t0.800s.png"));

    // Also verify VCLP v2 (with asset manifest + ETRK v2 tag) works identically in
    // picture::inspect_file_coverage() and clip_inspect.
    format::Clip v2Clip{1000, {tr}, {{101, 0x12345678ULL, 1, 42, 1}}};
    const fs::path v2Path = base / L"gapped_v2.vclip";
    assert(format::save(v2Path, v2Clip, err));
    {
        std::ifstream rawIn(v2Path, std::ios::binary);
        uint8_t hdr[6]{};
        assert(rawIn.read(reinterpret_cast<char*>(hdr), sizeof(hdr)));
        assert(hdr[4] == 2 && hdr[5] == 0); // VCLP v2
    }
    hasPic = false;
    covPct = -1.f;
    assert(picture::inspect_file_coverage(v2Path, hasPic, covPct));
    assert(hasPic && std::abs(covPct - 50.f) < 0.5f);
    assert(inspect_clip(v2Path, dumpDir, {0.1, 0.5, 0.8}) == 0);
    assert(fs::is_regular_file(dumpDir / L"gapped_v2_t0.100s.png"));
    assert(!fs::exists(dumpDir / L"gapped_v2_t0.500s.png"));
    assert(fs::is_regular_file(dumpDir / L"gapped_v2_t0.800s.png"));
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int rc = 0;
    if (argc < 2 || std::string(argv[1]) == "--self-test") {
        rc = self_test();
    } else if (std::string(argv[1]) == "--self-test-gaps") {
        rc = self_test_gaps();
    } else {
        fs::path dumpDir;
        std::vector<double> times;
        std::vector<fs::path> clips;
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--dump-dir" && i + 1 < argc) {
                dumpDir = fs::u8path(argv[++i]);
            } else if (arg == "--times" && i + 1 < argc) {
                std::istringstream ss(argv[++i]);
                std::string tok;
                while (std::getline(ss, tok, ',')) {
                    if (!tok.empty()) times.push_back(std::stod(tok));
                }
            } else {
                clips.push_back(fs::u8path(arg));
            }
        }
        for (const auto& c : clips) {
            if (inspect_clip(c, dumpDir, times) != 0) rc = 1;
        }
    }
    CoUninitialize();
    return rc;
}
