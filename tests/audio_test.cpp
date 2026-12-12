// SPDX-License-Identifier: GPL-3.0-only
#include "replay/audio.hpp"
#include "replay/audio_host.hpp"
#include "xiaohu_mod_api.h"
#include <cassert>
#include <sstream>
using namespace replay::audio;
static uint64_t session = 1;
extern "C" __declspec(dllexport) uint64_t xiaohu_local_recording_epoch_v1() { return session; }
static XiaohuAudioCallback callback;
static int32_t install(XiaohuAudioCallback fn) { callback = fn; return 1; }
int main() {
    XiaohuModApi api{};
    api.size = sizeof(api); api.version = 1; api.on_audio = install;
    assert(attach_audio(&api) && callback);
    int16_t sample[2]{321,-321};
    XiaohuAudio block{sample,1,48000,2,4,16,1,1000000};
    host_capture().set_local_session(true);
    callback(&block);
    assert((host_capture().snapshot(1000000,1020833).stereo == std::vector<int16_t>{321,-321}));
    host_capture().set_local_session(true);
    std::vector<int16_t> pcm(480), expected;
    block = {pcm.data(),480,48000,1,2,16,1,0};
    for (auto timestamp : {0u, 5000000u, 20000000u}) {
        block.timestamp_ns = timestamp;
        for (auto& value : pcm) {
            value = static_cast<int16_t>(1 + expected.size()/2);
            expected.push_back(value);
            expected.push_back(value);
        }
        callback(&block);
    }
    assert(host_capture().snapshot(0,30000000).stereo == expected);
    block.timestamp_ns = 300000000;
    callback(&block);
    assert(host_capture().snapshot(290000000,300000000).stereo == std::vector<int16_t>(960));
    assert(host_capture().snapshot(300000000,300020833).stereo.front() == pcm.front());
    session = 0;
    block = {sample,1,48000,2,4,16,1,2000000};
    callback(&block);
    assert(host_capture().snapshot(1000000,2020833).stereo.empty());
    session = 2;
    callback(&block);
    assert(host_capture().snapshot(1000000,2020833).stereo.empty());
    host_capture().set_local_session(true);
    assert((host_capture().snapshot(2000000,2020833).stereo == std::vector<int16_t>{0,0}));
    callback(&block);
    assert((host_capture().snapshot(2000000,2020833).stereo == std::vector<int16_t>{321,-321}));
    host_capture().set_local_session(true);
    capturePercent.store(50);
    callback(&block);
    assert((host_capture().snapshot(2000000,2020833).stereo == std::vector<int16_t>{160,-160}));
    capturePercent.store(100);
    Capture unavailable(1, nullptr);
    unavailable.set_local_session(true);
    assert(!unavailable.enabled());
    Capture c(1);
    int16_t mono[]{10,20,30,40};
    Packet p{mono,4,24000,1,Encoding::s16,1000000000};
    assert(!c.append(p));
    c.set_local_session(true);
    assert(c.append(p));
    assert(!c.append(p));
    auto a = c.snapshot(p.start_ns,p.start_ns+250000);
    assert(a.stereo.size()==24);
    for (int i=0;i<16;i++) assert(a.stereo[i]==mono[i/4]);
    for (int i=16;i<24;i++) assert(a.stereo[i]==0);
    int16_t out[8];
    assert(a.render(1,.5,out,4)==3);
    assert(out[0]==10 && out[2]==15 && out[4]==20);
    std::stringstream wav;
    assert(a.write_wave(wav));
    Clip loaded;
    assert(Clip::read_wave(wav,loaded) && loaded.stereo==a.stereo);
    auto truncated = wav.str(); truncated.pop_back();
    std::istringstream bad(truncated);
    assert(!Clip::read_wave(bad,loaded) && loaded.stereo==a.stereo);
    float stereo[]{-1,1,.25f,-.25f};
    p = {stereo,2,48000,2,Encoding::f32,2000000000};
    assert(c.append(p));
    auto wrapped = c.snapshot(p.start_ns-41667,p.start_ns+41667);
    assert((wrapped.stereo==std::vector<int16_t>{0,0,0,0,-32768,32767,8192,-8192}));
    auto expired = c.snapshot(1000000000,1000041667);
    assert((expired.stereo==std::vector<int16_t>(4)));
    c.set_local_session(true);
    // Start two frames before wrap, then overlap the last two frames.
    int16_t native[]{1,2,3,4,5,6,7,8};
    p = {native,4,48000,2,Encoding::s16,999958333};
    assert(c.append(p));
    p.start_ns = 1000000000;
    assert(c.append(p));
    p.start_ns = 1000083333;
    p.data = nullptr;
    assert(c.append(p));
    assert((c.snapshot(999958333,1000166667).stereo ==
            std::vector<int16_t>{1,2,3,4,5,6,7,8,5,6,7,8,0,0,0,0,0,0,0,0}));
    c.set_local_session(false);
    assert(!c.append(p) && c.snapshot(0,1000000).stereo.empty());
}
