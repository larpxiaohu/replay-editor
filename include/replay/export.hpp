// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "clip_format.hpp"
#include "look.hpp"
#include "export_preset.hpp"
#include <cstdint>
#include <windows.h>
#include <dxgicommon.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
struct ID3D12CommandQueue;
struct ID3D12Resource;
struct ID3D12GraphicsCommandList;
namespace replay::exporting {
enum class Codec { H264Nvenc, HevcNvenc, Av1Nvenc, H264Amf, HevcAmf, Av1Amf,
    H264Qsv, HevcQsv, Av1Qsv, H264Cpu, HevcCpu, Av1Cpu, ProRes, Dnxhr, Ffv1, Png, HevcHdr10Cpu, Av1Hdr10Cpu };
// An immutable picture timeline supplies tightly packed SDR RGBA on the export
// worker. The timestamp is relative to the beginning of the edited output.
struct PictureInput {
    unsigned width{}, height{};
    std::function<void(uint64_t time_us, std::vector<uint8_t>&)> read;
    // Optional native BT.2020 PQ source, packed little-endian RGB48.
    std::function<void(uint64_t time_us, std::vector<uint8_t>&)> readHdr;
};
struct Settings {
    std::function<PictureInput(const std::filesystem::path& work, std::filesystem::path& audioWav)> openPictures;
    // Empty selects ReplayEditor/ffmpeg/ffmpeg.exe beside the loaded mod DLL.
    std::filesystem::path ffmpeg, output, audioWav;
    unsigned fpsNumerator = 60, fpsDenominator = 1;
    uint64_t frames = 0;
    Codec codec = Codec::H264Nvenc;
    unsigned encoderWriteTimeoutMs = 30000; // Maximum wait per 64 KiB write.
    // Record project content before GPU readback. E_PENDING retries the same
    // frame without advancing the clock. Submit recorded work even on failure.
    std::function<long(uint64_t, ID3D12GraphicsCommandList*, ID3D12Resource*)> compose;
    format::AudioMix audio; // Copy Project::audio at export start.
    fx::Grade grade{};
    unsigned outputWidth{}, outputHeight{};
};
void applyPreset(Settings&, Preset);
struct Clock {
    // Acquire exclusive paused clock at clip start, authorize one interval,
    // restore prior clock state. Release must never throw.
    std::function<bool()> acquire;
    std::function<bool(unsigned numerator, unsigned denominator)> stepSeconds;
    std::function<void()> release;
};
enum class Phase { Capturing, Encoding, Complete, Failed, Cancelled };
struct Progress { Phase phase; uint64_t frames, total; std::string detail; };
// Serialize all calls except requestCancel(), including destruction. After a successful record, the
// owner MUST submit the list, then call drain on a worker using that same queue
// before cancelling or destroying the session. Keep the source buffer alive
// through drain. Record before drawing UI with the buffer in PRESENT state.
class Session {
public:
    Session(Settings settings, Clock clock);
    ~Session();
    Session(const Session&) = delete;
    bool record(uint64_t frameIndex, ID3D12GraphicsCommandList*, ID3D12Resource*);
    bool record(uint64_t frameIndex, ID3D12GraphicsCommandList*, ID3D12Resource*, DXGI_COLOR_SPACE_TYPE);
    // An unusable retired copy is fenced and discarded for a retry at the same index.
    void drain(ID3D12CommandQueue* submittedQueue, bool usable = true);
    // Poll once per UI tick during encoding. No GPU or clock access required.
    void poll();
    // Interrupt an active drain from the UI. Caller must keep the session alive.
    // Use cancel() on the owner thread when drain is idle.
    void requestCancel() noexcept;
    void cancel();
    // Teardown after host callbacks stop. Preserve any unacknowledged GPU copy.
    void abandon();
    Progress progress() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
