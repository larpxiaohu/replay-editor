// SPDX-License-Identifier: GPL-3.0-only
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "replay/fault_guard.hpp"
#include "replay/audio.hpp"
#include "replay/audio_mixer.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <thread>
#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#endif

namespace replay::audio {
struct Preview::Voice {
    static constexpr size_t quantum = 960;
    struct Buffer { WAVEHDR hdr{}; std::array<int16_t,quantum*2> pcm{}; };
    std::array<Buffer,2> buffers{};
    HANDLE done = CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HANDLE cancel = CreateEventW(nullptr,TRUE,FALSE,nullptr);
    HWAVEOUT output{};
    std::thread thread;
    std::shared_ptr<const Clip> clip;
    std::shared_ptr<const Mixer> mixer;
    double position;
    std::atomic<double> speed;

    Voice(std::shared_ptr<const Clip> c, std::shared_ptr<const Mixer> m, double p, double s)
        : clip(std::move(c)), mixer(std::move(m)), position(p), speed(s) {}
    ~Voice() {
        if (cancel) SetEvent(cancel);
        if (thread.joinable()) thread.join();
        if (output) {
            waveOutReset(output);
            for (auto& b : buffers)
                if (b.hdr.dwFlags & WHDR_PREPARED)
                    waveOutUnprepareHeader(output,&b.hdr,sizeof(b.hdr));
            waveOutClose(output);
        }
        if (done) CloseHandle(done);
        if (cancel) CloseHandle(cancel);
    }
    double total_frames() const {
        return mixer ? double(mixer->total_frames()) : double(clip->stereo.size() / 2);
    }
    bool queue(Buffer& b) {
        const auto remaining = total_frames() - position;
        if (remaining <= 0) return false;
        const double pace = speed.load(std::memory_order_relaxed);
        const auto n = static_cast<size_t>(std::min(double(quantum),std::ceil(remaining/pace)));
        if (!n) return false;
        position = mixer ? mixer->render(position,pace,b.pcm.data(),n)
                         : clip->render(position,pace,b.pcm.data(),n);
        const int level=previewPercent.load(std::memory_order_relaxed);
        if (level!=100) for (size_t i=0;i<n*2;++i) b.pcm[i]=static_cast<int16_t>(b.pcm[i]*level/100);
        b.hdr.dwBufferLength = static_cast<DWORD>(n*4);
        return waveOutWrite(output,&b.hdr,sizeof(b.hdr)) == MMSYSERR_NOERROR;
    }
    bool start() {
        WAVEFORMATEX fmt{WAVE_FORMAT_PCM,2,rate,rate*4,4,16,0};
        if (!cancel || !done || waveOutOpen(&output,WAVE_MAPPER,&fmt,
            reinterpret_cast<DWORD_PTR>(done),0,CALLBACK_EVENT) != MMSYSERR_NOERROR) return false;
        for (auto& b : buffers) {
            b.hdr.lpData = reinterpret_cast<char*>(b.pcm.data());
            b.hdr.dwBufferLength = sizeof(b.pcm);
            if (waveOutPrepareHeader(output,&b.hdr,sizeof(b.hdr)) != MMSYSERR_NOERROR) return false;
            if (position < total_frames() && !queue(b)) return false;
        }
        thread = std::thread([this] { safety::guard([this] { play_buffers(); }); });
        return true;
    }
    void play_buffers() {
        HANDLE events[]{cancel,done};
        size_t next = 0;
        while (!safety::disabled.load() && position < total_frames()) {
            if (WaitForMultipleObjects(2,events,FALSE,INFINITE) != WAIT_OBJECT_0+1) return;
            for (unsigned i=0;i<buffers.size() && position<total_frames();++i) {
                auto& b = buffers[next];
                if (!(b.hdr.dwFlags & WHDR_DONE)) break;
                if (!queue(b)) return;
                next = (next+1)%buffers.size();
            }
        }
    }
};
bool Preview::play(std::shared_ptr<const Clip> clip, double seconds, double speed) {
    stop();
    const double pos = seconds*rate;
    if (!clip || !(pos >= 0 && pos < double(clip->stereo.size()/2)) ||
        !(speed >= .05 && speed <= 2)) return false;
    auto next = std::make_unique<Voice>(std::move(clip),nullptr,pos,speed);
    if (!next->start()) return false;
    voice_ = next.release();
    return true;
}
bool Preview::play(std::shared_ptr<const Mixer> mixer, double seconds, double speed) {
    stop();
    const double pos = seconds*rate;
    if (!mixer || !(pos >= 0 && pos < double(mixer->total_frames())) ||
        !(speed >= .05 && speed <= 2)) return false;
    auto next = std::make_unique<Voice>(nullptr,std::move(mixer),pos,speed);
    if (!next->start()) return false;
    voice_ = next.release();
    return true;
}
bool Preview::set_speed(double speed) {
    if (!voice_ || !(speed >= .05 && speed <= 2)) return false;
    voice_->speed.store(speed, std::memory_order_relaxed);
    return true;
}
Preview::~Preview() { stop(); }
void Preview::stop() { delete voice_; voice_ = nullptr; }
}
