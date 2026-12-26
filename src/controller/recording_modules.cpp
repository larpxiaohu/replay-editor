// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"
#include "export/capture.hpp"
#include "replay/audio_host.hpp"
#include "replay/fault_guard.hpp"
#include "replay/gallery.hpp"

#include "replay/stills.hpp"
#include "export/side_bars.hpp"
#include "replay/v4_scene_host.hpp"
#include <algorithm>
#include <sstream>

namespace replay::controller {
namespace fs = std::filesystem;

struct RecordingModules::PendingStill {
    exporting::Capture capture;
    uint64_t frame{};
    fs::path stillsDir;
    std::string labelName{"FrozenShot"};
    fx::Grade grade{};
    std::vector<format::Cue> cues;
    uint64_t sourceUs{};
    std::mutex mutex;
    std::condition_variable cv;
    bool submitted{};
    bool retired{};
    bool retiredOk{};
    bool stopping{};
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    ID3D12CommandQueue* submittedQueue{};
};

std::filesystem::path default_clip_directory() {
    auto root=default_edit_root();
    return root.empty() ? root : root/L"clips";
}

RecordingModules::RecordingModules(fs::path directory, LocalRecordingEpoch epoch,
                                   const tracks::SnapshotView* view)
    : directory_(std::move(directory)), epoch_(epoch), view_(view) {
    history_.on_beat([this] { balance(); });
}

RecordingModules::~RecordingModules() {
    cancel_.store(true);
    history_.on_beat({});
    if (recovery_.joinable()) recovery_.join();
    {
        std::lock_guard lock(stillMutex_);
        if (activeStill_) {
            std::lock_guard sl(activeStill_->mutex);
            activeStill_->stopping = true;
            activeStill_->cv.notify_all();
        }
    }
    if (stillJob_.valid()) stillJob_.wait();
}

void RecordingModules::frame_submitted(uint64_t frame, ID3D12CommandQueue* queue) {
    std::shared_ptr<PendingStill> job;
    {
        std::lock_guard lock(stillMutex_);
        if (activeStill_ && activeStill_->frame == frame) job = activeStill_;
    }
    if (!job) return;
    std::lock_guard sl(job->mutex);
    job->submittedQueue = queue;
    job->submitted = true;
    job->cv.notify_all();
}

void RecordingModules::frame_retired(uint64_t frame, bool success) {
    std::shared_ptr<PendingStill> job;
    {
        std::lock_guard lock(stillMutex_);
        if (activeStill_ && activeStill_->frame == frame) job = activeStill_;
    }
    if (!job) return;
    std::lock_guard sl(job->mutex);
    job->retired = true;
    job->retiredOk = success;
    job->cv.notify_all();
}

bool RecordingModules::request_still_capture(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE color,
                                             ui::Snapshot& model) {
    if (!still_capture_available()) return false;
    if (stillJob_.valid()) {
        if (stillJob_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            model.status = "Still save already in progress.";
            return false;
        }
        try { stillEvents_.push_back(stillJob_.get()); }
        catch (...) { stillEvents_.push_back({false, {}, 0, 0, "Still capture failed."}); }
    }
    auto* list = static_cast<ID3D12GraphicsCommandList*>(p.command_list);
    auto* buffer = static_cast<ID3D12Resource*>(p.back_buffer);
    auto* queue = static_cast<ID3D12CommandQueue*>(p.queue);
    if (!list || !buffer || !queue) {
        model.status = "No back buffer or direct queue available for still capture.";
        return false;
    }
    auto job = std::make_shared<PendingStill>();
    job->frame = p.frame;
    job->stillsDir = directory_.parent_path() / L"stills";
    job->grade = model.exportGrade;
    if (model.sceneReplayActive) {
        job->labelName = "Scene3D";
        for (const auto& c : model.clips) {
            if (c.id == model.activeClip && !c.name.empty()) {
                job->labelName = fs::u8path(c.name).stem().u8string() + "-3D";
                break;
            }
        }
        job->cues = model.cues;
        job->sourceUs = static_cast<uint64_t>(std::max<long long>(0, std::llround(model.playheadSeconds * 1e6)));
    } else {
        job->labelName = "FrozenShot";
    }
    job->queue = queue;
    try {
        job->capture.record(list, buffer, color);
    } catch (const std::exception& e) {
        model.status = e.what();
        return false;
    }
    {
        std::lock_guard lock(stillMutex_);
        activeStill_ = job;
    }
    try {
        stillJob_ = std::async(std::launch::async, [this, job]() -> StillCaptureEvent {
            struct Clear {
                RecordingModules* self;
                std::shared_ptr<PendingStill> target;
                ~Clear() {
                    std::lock_guard lock(self->stillMutex_);
                    if (self->activeStill_ == target) self->activeStill_.reset();
                }
            } clear{this, job};
            bool retired = false, retiredOk = false, submitted = false, stopping = false;
            ID3D12CommandQueue* submittedQueue = nullptr;
            {
                std::unique_lock sl(job->mutex);
                job->cv.wait_for(sl, std::chrono::seconds(5), [&] {
                    return job->retired || job->submitted || job->stopping;
                });
                retired = job->retired;
                retiredOk = job->retiredOk;
                submitted = job->submitted;
                stopping = job->stopping;
                submittedQueue = job->submittedQueue;
            }
            if (stopping || (!retired && !submitted)) {
                job->capture.retainPendingCopy();
                return {false, {}, 0, 0, "Still capture timed out waiting for GPU submission."};
            }
            if (retired && !retiredOk) {
                job->capture.retainPendingCopy();
                return {false, {}, 0, 0, "Still capture frame did not retire cleanly."};
            }
            try {
                auto* waitQueue = submittedQueue ? submittedQueue : job->queue.Get();
                job->capture.wait(waitQueue);
                std::vector<uint8_t> rgba;
                job->capture.copyPixels(rgba, false);
                if (job->capture.bgra()) {
                    for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                        std::swap(rgba[i], rgba[i + 2]);
                }
                for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
                // Before titles and colours: a look would paint the black sides.
                const unsigned width = exporting::cropSideBars(rgba, job->capture.width(), job->capture.height());
                const auto rest = stills::grade_picture(rgba, job->grade);
                if (!job->cues.empty()) {
                    stills::compose_cues(rgba, width, job->capture.height(),
                                         job->cues, job->sourceUs, nullptr);
                }
                stills::Result res;
                std::string err;
                if (!stills::save_rgba_still(job->stillsDir, job->labelName, rgba,
                        width, job->capture.height(), rest, res, err)) {
                    return {false, {}, 0, 0, std::move(err)};
                }
                return {true, std::move(res.path), res.width, res.height, {}};
            } catch (const std::exception& e) {
                job->capture.retainPendingCopy();
                return {false, {}, 0, 0, e.what()};
            }
        });
    } catch (...) {
        job->capture.retainPendingCopy();
        std::lock_guard lock(stillMutex_);
        if (activeStill_ == job) activeStill_.reset();
        model.status = "Could not start still capture worker.";
        return false;
    }
    model.status = "Saving still...";
    return true;
}

std::vector<Modules::StillCaptureEvent> RecordingModules::take_still_capture_events() {
    std::vector<StillCaptureEvent> out;
    out.swap(stillEvents_);
    return out;
}

bool RecordingModules::capture(uint8_t* dst, size_t capacity, size_t& used) {
    const auto session = epoch_ ? epoch_() : 0;
    if (!session) return false;
    if (sceneCapture_) {
        tracks::Frame frame;
        if (sceneCapture_->latest(session, frame))
            return tracks::encode_v4(frame, dst, capacity, used);
    }
    if (view_) return view_->local_session_epoch == session &&
                      tracks::ReaderTrackSource(*view_).capture(dst, capacity, used);
    // Media-only hosts have a presentation clock but no coherent entity lease.
    tracks::Frame frame;
    frame.generation = session;
    return (pictures_ || audio::host_capture().enabled()) && tracks::encode(frame, dst, capacity, used);
}

namespace {
struct RawSample final : SceneSample {
    std::vector<uint8_t> bytes;
    bool read(tracks::Frame&) const override { return false; }
    const std::vector<uint8_t>* raw() const noexcept override { return &bytes; }
};
}

std::shared_ptr<const SceneSample> RecordingModules::sample() {
    const auto session = epoch_ ? epoch_() : 0;
    if (!session) return {};
    if (sceneCapture_) {
        if (auto scene = sceneCapture_->latest_sample(session)) {
            sceneSeen_.store(true, std::memory_order_relaxed);
            return scene;
        }
    }
    // Sources without a scene deliver a few bytes; they are read here, while they are valid.
    try {
        if (scratch_.empty()) scratch_.resize(1u << 20);
        size_t used = 0;
        if (!capture(scratch_.data(), scratch_.size(), used) || !used) return {};
        auto raw = std::make_shared<RawSample>();
        raw->bytes.assign(scratch_.begin(), scratch_.begin() + ptrdiff_t(used));
        raw->epoch = session;
        return raw;
    } catch (const std::bad_alloc&) { return {}; }
}

void RecordingModules::post(SaveEvent event) {
    std::lock_guard lock(postMutex_);
    posted_.push_back(std::move(event));
}
void RecordingModules::collect_events(ui::Snapshot& state) {
    std::unique_lock lock(postMutex_, std::try_to_lock);
    if (!lock) return; // next frame
    for (auto& event : posted_) {
        state.status = event.status;
        saveEvents_.push_back(std::move(event));
        noteDue_ = true;
    }
    posted_.clear();
}

void RecordingModules::snapshot(ui::Snapshot& state) {
    saveEvents_.clear();
    if (stillJob_.valid() && stillJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try { stillEvents_.push_back(stillJob_.get()); }
        catch (...) { stillEvents_.push_back({false, {}, 0, 0, "Still capture failed."}); }
    }
    for (auto& job : pending_)
        if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) job = {};
    takes_.erase(std::remove_if(takes_.begin(), takes_.end(), [](auto& t) { return t->finished() && t->stopping(); }), takes_.end());
    collect_events(state);
}

std::vector<Modules::SaveEvent> RecordingModules::take_save_events() {
    std::vector<SaveEvent> events;
    events.swap(saveEvents_);
    return events;
}

void RecordingModules::flush_saves(ui::Snapshot& state) {
    for (auto& job : pending_)
        if (job.valid() && job.wait_for(std::chrono::seconds(10)) == std::future_status::ready) job = {};
    const auto limit = GetTickCount64() + 10000;
    for (auto& t : takes_)
        while (t->stopping() && !t->finished() && GetTickCount64() < limit) Sleep(5);
    collect_events(state);
}

// The rolling record. Commit only starts a thread; everything is gathered there.
class RecordingModules::RollingSink final : public ClipSink {
    RecordingModules& owner_;
    uint64_t origin_{}, end_{};
public:
    explicit RollingSink(RecordingModules& owner) : owner_(owner) {}
    bool collects() const override { return true; }
    bool begin() override { return true; }
    void set_origin(uint64_t us) override { origin_ = us; }
    void set_end(uint64_t us) override { end_ = us; }
    bool append(uint64_t, const uint8_t*, size_t) override { return true; }
    bool commit() override { return owner_.save_window(origin_, end_); }
    void abort() noexcept override {}
};
class RecordingModules::TakeSink final : public ClipSink {
    RecordingModules& owner_;
    take::Take* take_ = nullptr;
    uint64_t end_{};
public:
    explicit TakeSink(RecordingModules& owner) : owner_(owner) {}
    bool collects() const override { return true; }
    bool begin() override try {
        take::Sources from;
        from.scene = &owner_.history_;
        from.pictures = owner_.pictures_;
        from.sound = &audio::host_capture();
        from.epoch = owner_.epoch_;
        from.now_us = [clock = &owner_.nowUs_] { return clock->load(std::memory_order_relaxed); };
        auto take = std::make_unique<take::Take>(owner_.directory_, std::move(from), owner_.take_limits(),
            [owner = &owner_](const std::string& status, const fs::path& path) { owner->post({status, path}); });
        take_ = take.get();
        owner_.takes_.push_back(std::move(take));
        return true;
    } catch (...) { return false; }
    void set_origin(uint64_t us) override { if (take_) take_->start(us); }
    void set_end(uint64_t us) override { end_ = us; }
    bool failed() const override { return take_ && take_->troubled(); }
    bool append(uint64_t, const uint8_t*, size_t) override { return true; }
    bool commit() override {
        if (!take_) return false;
        std::exchange(take_, nullptr)->stop(end_);
        return true;
    }
    void abort() noexcept override { if (take_) std::exchange(take_, nullptr)->abandon(); }
};

std::unique_ptr<ClipSink> RecordingModules::new_clip() {
    if (!epoch_ || !epoch_() || directory_.empty()) return {};
    return std::make_unique<RollingSink>(*this);
}
std::unique_ptr<ClipSink> RecordingModules::new_manual_clip() {
    // One take may run while the one before it is still being written out.
    if (!epoch_ || !epoch_() || directory_.empty() || takes_.size() >= 3) return {};
    return std::make_unique<TakeSink>(*this);
}

bool RecordingModules::save_window(uint64_t origin, uint64_t end) {
    const auto session = epoch_ ? epoch_() : 0;
    auto slot = std::find_if(pending_.begin(), pending_.end(), [](auto& job){ return !job.valid(); });
    if (slot == pending_.end() || !session) return false;
    try {
        *slot = std::async(std::launch::async, [this, session, origin, end] {
            SaveEvent event;
            try { event = write_window(session, origin, end); }
            catch (...) { event.status = "Clip save failed."; }
            try { post(std::move(event)); } catch (...) {}
        });
        return true;
    } catch (...) { return false; }
}

Modules::SaveEvent RecordingModules::write_window(uint64_t session, uint64_t origin, uint64_t end) {
    constexpr auto changed = "Clip discarded after session change.";
    // Gather at normal priority: the rings keep moving, and their locks are shared.
    history_.flush(2000);
    const auto blocks = history_.window(origin, end);
    if (epoch_() != session) return {changed, {}};
    if (blocks.empty()) return {"No recorded frames.", {}};
    origin = blocks.front()->first_us;
    // While the game is paused or loading there is nothing to see; end where it stopped.
    if (blocks.back()->is_scene() && end > blocks.back()->last_us + 1000000) end = blocks.back()->last_us;
    if (pictures_) pictures_->wait_submitted(session);
    const auto pictures = pictures_ ? pictures_->snapshot(origin, end) : picture::Clip{};
    auto& heard = audio::host_capture();
    const auto reach = uint64_t(heard.seconds()) * 1000000;
    const auto sound_from = end - origin > reach ? end - reach : origin;
    const auto sound = heard.snapshot(sound_from * 1000, end * 1000, true);
    if (epoch_() != session) return {changed, {}};

    take::Part part;
    part.origin_us = origin;
    part.end_us = end;
    bool scene = false;
    for (const auto& b : blocks) {
        part.blocks.push_back(b.get());
        scene = scene || b->is_scene();
    }
    part.pictures = pictures.writer();
    if (!sound.stereo.empty())
        part.sound.push_back({take::sound_frame(sound_from), sound.stereo.data(), sound.stereo.size() / 2});
    if (!view_ && !scene && !pictures.frames() && sound.stereo.empty()) return {"No completed media samples.", {}};

    take::Background quiet;
    const auto path = take::new_clip_path(directory_);
    std::string error;
    if (path.empty() || !take::save_part(path, part, error))
        return {"Clip save failed. " + (error.empty() ? std::string("Folder not writable.") : error), {}};
    if (epoch_() != session) {
        std::error_code ec;
        fs::remove(path, ec);
        return {changed, {}};
    }
    take::write_thumbnail(path, pictures);
    return {"Clip saved.", path};
}

unsigned automatic_buffer_megabytes(uint64_t physical) noexcept {
    const auto gb = physical >> 30; // Windows reports a little less than what is fitted
    return gb < 11 ? 128 : gb < 20 ? 256 : 400;
}
void RecordingModules::configure_recording(unsigned seconds, unsigned megabytes) {
    seconds_.store(seconds);
    megabytes_.store(megabytes);
}
void RecordingModules::recording_clock(uint64_t now_us, bool rolling, bool manual) {
    nowUs_.store(now_us, std::memory_order_relaxed);
    if (rolling_.load(std::memory_order_relaxed) != rolling) rolling_.store(rolling);
    // A take that was just stopped still needs its last seconds from the rings.
    for (const auto& t : takes_) manual = manual || !t->collected();
    if (manual_.load(std::memory_order_relaxed) != manual) manual_.store(manual);
}
void RecordingModules::balance() noexcept {
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (!GlobalMemoryStatusEx(&memory)) return;
    // Short of memory: the recording gives way before the game has to swap. It comes
    // back one step at a time, once there has been room for a while.
    const auto free = std::min(memory.ullAvailPhys, memory.ullAvailPageFile) >> 20;
    const auto now = GetTickCount64();
    const unsigned wanted = free < 800 ? 2 : free < 1600 ? 1 : 0;
    const auto have = squeeze_.load();
    if (wanted > have) {
        squeeze_.store(wanted);
        squeezedAt_.store(now);
    } else if (wanted < have && free > (have == 2 ? 1800u : 2600u) && now - squeezedAt_.load() > 20000) {
        squeeze_.store(have - 1);
        squeezedAt_.store(now);
    }
    const auto squeeze = squeeze_.load();
    const bool rolling = rolling_.load(), manual = manual_.load();
    if (!rolling && !manual) {
        if (pictures_) pictures_->release();
        history_.release();
        return;
    }
    // A take only needs what its writer has not fetched yet.
    const uint64_t seconds = std::max<uint64_t>(rolling ? seconds_.load() : 0, manual ? 30 : 1);
    const auto set = megabytes_.load();
    size_t total = size_t(set ? std::clamp(set, 64u, 440u) : automatic_buffer_megabytes(memory.ullTotalPhys)) << 20;
    total = std::max<size_t>(total >> squeeze, 48u << 20);
    // Sound is small and never thinned.
    const auto sound = std::max(60u, unsigned(std::min<uint64_t>(seconds + 5, 600)));
    audio::host_capture().set_seconds(sound);
    const size_t heard = size_t(sound) * audio::rate * 4;
    total = total > heard + (32u << 20) ? total - heard : 32u << 20;
    const bool scene = sceneSeen_.load();
    const size_t scenes = scene ? total * 45 / 100 : 4u << 20;
    history_.set_limits(seconds * 1000000, scenes);
    static constexpr uint64_t spacing[3] = {0, 66667, 133333};
    if (pictures_) pictures_->set_limits(seconds * 1000000 + 3000000, total - scenes,
        std::max<uint64_t>(spacing[squeeze], manual ? 16667 : 33333));
}
bool RecordingModules::recording_news() {
    const auto detail = history_.stats().detail;
    const auto squeeze = squeeze_.load();
    if (!noteDue_ && detail == notedDetail_ && squeeze == notedSqueeze_) return false;
    noteDue_ = false;
    notedDetail_ = detail;
    notedSqueeze_ = squeeze;
    return true;
}
std::string RecordingModules::recording_stats() {
    const auto s = history_.stats();
    const auto pictures = pictures_ ? pictures_->stats() : picture::Track::Stats{};
    std::ostringstream out;
    out << "held_s=" << s.held_us / 1000000 << " scene_mb=" << (s.bytes >> 20) << " scene_limit_mb=" << (s.limit >> 20)
        << " samples=" << s.accepted << " samples_lost=" << s.dropped << " samples_thinned=" << s.thinned
        << " pictures=" << pictures.pictures << " pictures_mb=" << (pictures.bytes >> 20)
        << " pictures_thinned=" << pictures.thinned << " pictures_lost=" << pictures.missed
        << " detail_step=" << s.detail << " memory_step=" << squeeze_.load();
    return out.str();
}take::Limits RecordingModules::take_limits() const {
    take::Limits limits;
    limits.projects = directory_.parent_path() / L"projects";
    return limits;
}
void RecordingModules::recover_takes() {
    if (directory_.empty() || recovery_.joinable()) return;
    try {
        recovery_ = std::thread([this] {
            take::Background quiet;
            struct Call { RecordingModules* self; } call{this};
            // A damaged file must cost nothing but itself.
            safety::invoke_seh([](void* p) {
                auto* self = static_cast<Call*>(p)->self;
                try {
                    take::recover(self->directory_, self->take_limits(),
                        [self](const std::string& status, const fs::path& path) { self->post({status, path}); },
                        &self->cancel_);
                } catch (...) {}
            }, &call);
        });
    } catch (...) {}
}
}