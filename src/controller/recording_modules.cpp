// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"
#include "replay/audio_host.hpp"
#include "replay/snapshot_file_sink.hpp"
#include <sstream>

namespace replay::controller {
namespace fs = std::filesystem;
std::filesystem::path default_clip_directory() {
    auto root=default_edit_root();
    return root.empty() ? root : root/L"clips";
}

RecordingModules::RecordingModules(fs::path directory, LocalRecordingEpoch epoch,
                                   const tracks::SnapshotView* view)
    : directory_(std::move(directory)), epoch_(epoch), view_(view) {}

bool RecordingModules::capture(uint8_t* dst, size_t capacity, size_t& used) {
    const auto session = epoch_ ? epoch_() : 0;
    if (!session) return false;
    if (view_) return view_->local_session_epoch == session &&
                      tracks::ReaderTrackSource(*view_).capture(dst, capacity, used);
    // Media-only hosts have a presentation clock but no coherent entity lease.
    tracks::Frame frame;
    frame.generation = session;
    return (pictures_ || audio::host_capture().enabled()) && tracks::encode(frame, dst, capacity, used);
}

void RecordingModules::snapshot(ui::Snapshot& state) {
    for (auto& job : pending_) {
        if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
        try { state.status = job.get(); }
        catch (...) { state.status = "Clip save failed."; }
    }
}

std::unique_ptr<ClipSink> RecordingModules::new_clip() {
    const auto session = epoch_ ? epoch_() : 0;
    if (!session || directory_.empty()) return {};
    return make_snapshot_sink([this, session](uint64_t origin, uint64_t end, format::Clip&& clip) {
        auto slot = std::find_if(pending_.begin(), pending_.end(), [](auto& job){ return !job.valid(); });
        if (slot == pending_.end() || epoch_() != session) return false;
        try {
            *slot = std::async(std::launch::async, &RecordingModules::write, this,
                               session, origin, end, std::move(clip));
            return true;
        } catch (...) { return false; }
    });
}

namespace {
// Finalize a manual take in parts before the media rings overwrite its start.
class ManualSink final : public ClipSink {
    std::unique_ptr<ClipSink> part_;
    uint64_t origin_{}, offset_{};
public:
    explicit ManualSink(std::unique_ptr<ClipSink> sink) : part_(std::move(sink)) {}
    bool begin() override { return part_->begin(); }
    void set_origin(uint64_t origin) override {
        origin_ = origin;
        part_->set_origin(origin);
    }
    bool append(uint64_t pts, const uint8_t* data, size_t size) override {
        if (pts - offset_ >= 45000000) {
            part_->set_end(origin_ + pts);
            if (!part_->commit() || !part_->begin()) return false;
            offset_ = pts;
            part_->set_origin(origin_ + pts);
        }
        return part_->append(pts - offset_, data, size);
    }
    void set_end(uint64_t end) override { part_->set_end(end); }
    bool commit() override { return part_->commit(); }
    void abort() noexcept override { part_->abort(); }
};
}

std::unique_ptr<ClipSink> RecordingModules::new_manual_clip() {
    auto sink = new_clip();
    return sink ? std::make_unique<ManualSink>(std::move(sink)) : nullptr;
}

std::string RecordingModules::write(uint64_t session, uint64_t origin, uint64_t end, format::Clip clip) {
    constexpr auto changed = "Clip discarded after session change.";
    if (epoch_() != session) return changed;
    auto pictures = pictures_ ? pictures_->snapshot(origin, end) : picture::Clip{};
    auto sound = audio::host_capture().snapshot(origin * 1000, end * 1000, true);
    if (pictures.frames()) {
        // File header, checksum, three track descriptors and WAV header fit in 128 bytes.
        const size_t overhead = 128 + clip.tracks.front().payload.size() + sound.stereo.size() * sizeof(int16_t);
        if (overhead >= format::clip_limit) return "Clip exceeds the file size limit.";
        auto pict = pictures.serialize(format::clip_limit - overhead);
        if (pict.payload.empty()) return "Picture track exceeds the file size limit.";
        clip.tracks.push_back(std::move(pict));
    }
    if (!sound.stereo.empty()) {
        std::ostringstream wave(std::ios::binary);
        if (!sound.write_wave(wave)) return "Audio encoding failed.";
        auto bytes = wave.str();
        clip.tracks.push_back({game_audio_tag, 1, {bytes.begin(), bytes.end()}});
    }
    if (epoch_() != session) return changed;
    if (!view_ && clip.tracks.size() == 1) return "No completed media samples.";
    fs::create_directories(directory_);
    static std::atomic<uint64_t> sequence{};
    // Reserve a private staging directory. Never replace an existing gallery clip.
    const auto prefix = L"Clip-" + std::to_wstring(std::chrono::system_clock::now().time_since_epoch().count())
                      + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-";
    fs::path stage, path;
    do {
        path = directory_ / (prefix + std::to_wstring(sequence++) + L".vclip");
        stage = path;
        stage += L".stage";
    } while (!fs::create_directory(stage));
    struct Cleanup {
        fs::path dir, file;
        ~Cleanup() { std::error_code ec; fs::remove(file, ec); fs::remove(dir, ec); }
    } cleanup{stage, stage / L"clip"};
    std::string error;
    if (!format::save(cleanup.file, clip, error)) return "Clip save failed. " + error;
    if (epoch_() != session) return changed;
    if (!MoveFileExW(cleanup.file.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
        return "Clip publication failed.";
    return "Clip saved.";
}
}
