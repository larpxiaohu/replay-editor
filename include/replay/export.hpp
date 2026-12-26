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
#include <vector>
struct ID3D12CommandQueue;
struct ID3D12Resource;
struct ID3D12GraphicsCommandList;
namespace replay::exporting {
enum class Codec { H264Nvenc, HevcNvenc, Av1Nvenc, H264Amf, HevcAmf, Av1Amf,
    H264Qsv, HevcQsv, Av1Qsv, H264Cpu, HevcCpu, Av1Cpu, ProRes, Dnxhr, Ffv1, Png, HevcHdr10Cpu, Av1Hdr10Cpu,
    H264Windows }; // The last one is a fallback and not offered in the menus.
enum class Quality { low = 0, medium = 1, high = 2, ultra = 3 };
enum class MotionBlur { off = 0, crisp90 = 1, cinema180 = 2, smooth270 = 3, heavy360 = 4 };
enum class Letterbox { off = 0, scope239 = 1, univisium200 = 2, flat185 = 3 };
inline double barAspect(Letterbox bars) {
    return bars == Letterbox::scope239 ? 2.39 : bars == Letterbox::univisium200 ? 2. : bars == Letterbox::flat185 ? 1.85 : 0;
}
enum class FilmGrain { off = 0, light = 1, medium = 2, heavy = 3 };
struct Chapter {
    uint64_t time_ms{};
    std::string title;
};
const wchar_t* codecExtension(Codec codec) noexcept;
const char* codecName(Codec codec) noexcept;
bool isDeliveryMp4Codec(Codec codec) noexcept;
bool isHardwareCodec(Codec codec) noexcept;
Codec cpuFallbackCodec(Codec codec) noexcept;
// Encoders tried for a request, best first: the chosen one, the same format on the other
// makers' cards, then the processor. H.264 beyond 4096 pixels prefers a card's HEVC.
std::vector<Codec> encoderCandidates(Codec codec, unsigned width, unsigned height);
// Rendered moments per output frame for a real shutter (1 = no blur), and how many
// of them the shutter is open for.
unsigned shutterSamples(MotionBlur) noexcept;
unsigned shutterOpen(MotionBlur) noexcept;
// An immutable picture timeline supplies tightly packed SDR RGBA on the export
// worker. The timestamp is relative to the beginning of the edited output.
struct PictureInput {
    unsigned width{}, height{};
    std::function<void(uint64_t time_us, std::vector<uint8_t>&)> read;
    // Optional native BT.2020 PQ source, packed little-endian RGB48.
    std::function<void(uint64_t time_us, std::vector<uint8_t>&)> readHdr;
    // Non-empty when exported cuts have partial picture gaps.
    std::string warning;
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
    // The colour look is in the frames already, under their titles: only the vignette is left.
    bool framesGraded = false;
    Quality quality = Quality::high;
    MotionBlur motionBlur = MotionBlur::off;
    Letterbox letterbox = Letterbox::off;
    FilmGrain filmGrain = FilmGrain::off;
    bool writeChapters = false;
    std::vector<Chapter> chapters;
    unsigned outputWidth{}, outputHeight{};
    // Hybrid mixed-project export: fixed canvas matching swapchain + per-frame picture callback.
    unsigned canvasWidth{}, canvasHeight{};
    bool canvasBgra{};
    // Rendered samples per output frame. frames and fpsNumerator count samples, so
    // clocks and composition keep their own time base. The first shutterOpen() samples
    // of every group are averaged in linear light into one frame of the film.
    unsigned subSamples = 1;
    // Cut black side bars off when the title draws 16:9 inside a wider window.
    bool cropSideBars = false;
    double pictureAspect{}; // of that picture, 0: look for the bars in the first frame
    // Stop with the part so far when the drive runs below this. 0 disables the check.
    uint64_t reserveBytes = 256ull << 20;
    // Test seams: free space of the drive, and whether an encoder works on this PC.
    std::function<uint64_t(const std::filesystem::path&)> freeBytes;
    std::function<bool(Codec)> encoderWorks;
    std::function<void(const std::filesystem::path& work, std::filesystem::path& audioWav)> prepareAudio;
    std::function<bool(uint64_t frameIndex)> isPictureFrame;
    std::function<bool(uint64_t frameIndex, unsigned width, unsigned height, bool bgra, bool hdr10,
                       std::vector<uint8_t>& pixels)> readPictureFrame;
};
void applyPreset(Settings&, Preset);
// Turn the selected motion blur into rendered samples. Call once frames and rate are final.
void applyShutter(Settings&);
// "Scene_2026-12-26_15-30-12.mp4" in the given directory.
std::filesystem::path exportFile(const std::filesystem::path& directory, const std::wstring& kind, Codec codec);
// Publish films left behind by a crash or a power cut as "..._unfinished". Films of a
// running export are left alone. Returns the published paths.
std::vector<std::filesystem::path> recoverUnfinished(const std::filesystem::path& directory) noexcept;
struct Clock {
    // Acquire exclusive paused clock at clip start, authorize one interval,
    // restore prior clock state. Release must never throw.
    std::function<bool()> acquire;
    std::function<bool(unsigned numerator, unsigned denominator)> stepSeconds;
    std::function<void()> release;
};
enum class Phase { Capturing, Encoding, Complete, Failed, Cancelled };
struct Progress {
    Phase phase;
    uint64_t frames, total;
    std::string detail;
    unsigned subSamples = 1;    // counted frames per frame of the film
    uint64_t elapsedMs = 0;
    int64_t remainingMs = -1;   // negative while unknown
    std::string encoder;        // what really encodes, empty until known
    std::string note;           // this PC could not do exactly as asked. Not an error
    std::filesystem::path file; // finished film, or the part that was kept
};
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
    // End the export for a reason other than the player's wish. The part so far is
    // kept, and the reason becomes Progress::detail. Safe from any thread.
    void requestStop(std::string reason) noexcept;
    void cancel();
    // Teardown after host callbacks stop. Preserve any unacknowledged GPU copy.
    void abandon();
    Progress progress() const;
    bool wantsPictureFrame() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
