// SPDX-License-Identifier: GPL-3.0-only
#include "replay/fault_guard.hpp"
#include "export_worker.hpp"
#include <stdexcept>
#include "overlay/host_overlay.h"
#include "export/encoder_process.hpp"

namespace replay::controller {
using exporting::Phase;

ExportWorker::ExportWorker() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    if (!wake_) throw std::runtime_error("Cannot create export worker event");
    try { thread_ = std::thread([this] { safety::guard([this] { run(); }); }); }
    catch (...) { CloseHandle(wake_); throw; }
}

ExportWorker::~ExportWorker() {
    stop_.store(true);
    cancel();
    thread_.join();
    CloseHandle(wake_);
}

bool ExportWorker::start(ExportPlan plan) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    // The end of a film is told a moment before the worker lets go.
    for (int i = 0; !lock && i < 20; ++i) { Sleep(1); (void)lock.try_lock(); }
    if (!lock || plan_ || job_) return false;
    cancel_.store(false);
    ending_.store(false);
    { std::lock_guard reason(jobLifetime_); reason_.clear(); }
    {
        std::lock_guard shown(progressLock_);
        progress_.reset();
        outputPath_ = plan.settings.output;
    }
    plan_ = std::move(plan);
    SetEvent(wake_);
    return true;
}

void ExportWorker::record(const XiaohuPresent& p, uint64_t index) {
    auto* buffer = static_cast<ID3D12Resource*>(p.back_buffer);
    if (!buffer) return;
    record(p, index, color::legacySpace(buffer->GetDesc().Format));
}

void ExportWorker::record(const XiaohuPresent& p, uint64_t index, DXGI_COLOR_SPACE_TYPE space) {
    if (!p.queue || !p.back_buffer || cancel_.load() || ending_.load()) return;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !job_ || copy_.load() != Copy::empty) return;
    auto* source = static_cast<ID3D12Resource*>(p.back_buffer);
    safety::guard([&] {
        current_frame_ = overlay::host_frame(p, space);
        composed_ = false;
        if (!job_->record(index, current_frame_.commands, source, space)) {
            // The game submits these commands all the same, and nobody tells us when.
            if (composed_) unconfirmed_ = true;
            SetEvent(wake_);
            return;
        }
        unconfirmed_ = false; // the fence behind this frame covers the ones before
        source_ = source;
        queue_ = static_cast<ID3D12CommandQueue*>(p.queue);
        expected_queue_.store(queue_.Get());
        frame_.store(p.frame);
        copy_.store(Copy::recorded);
    });
}

void ExportWorker::submitted(uint64_t frame, ID3D12CommandQueue* queue) noexcept {
    if (!queue || queue != expected_queue_.load()) return;
    retired(frame, true);
}
void ExportWorker::retired(uint64_t frame, bool success) noexcept {
    if (copy_.load() != Copy::recorded || frame != frame_.load()) return;
    auto expected = Copy::recorded;
    if (copy_.compare_exchange_strong(expected, success ? Copy::submitted : Copy::failed)) SetEvent(wake_);
}

void ExportWorker::cancel() noexcept {
    {
        std::lock_guard lock(jobLifetime_);
        cancel_.store(true);
        if (job_) job_->requestCancel();
    }
    SetEvent(wake_);
}

void ExportWorker::stop(std::string reason) noexcept {
    {
        std::lock_guard lock(jobLifetime_);
        if (ending_.load() || cancel_.load()) return;
        // Short of memory the words are lost, not the game: nothing may leave here.
        safety::attempt([&] { reason_ = reason; });
        if (job_) safety::attempt([&] { job_->requestStop(std::move(reason)); });
        ending_.store(true);
    }
    SetEvent(wake_);
}

void ExportWorker::replaceJob(std::unique_ptr<exporting::Session> replacement) {
    std::lock_guard lock(jobLifetime_);
    // Asked to end while the session was still being made.
    if (replacement && ending_.load() && !cancel_.load()) replacement->requestStop(reason_);
    job_.swap(replacement);
}

bool ExportWorker::progress(exporting::Progress& out, std::filesystem::path* output) {
    std::lock_guard lock(progressLock_);
    if (!progress_) return false;
    out = *progress_;
    if (output) *output = out.file.empty() ? outputPath_ : out.file;
    return true;
}

void ExportWorker::publish(exporting::Progress progress) {
    std::lock_guard lock(progressLock_);
    progress_ = std::move(progress);
}

void ExportWorker::run() {
    DWORD delay = INFINITE;
    for (;;) {
        WaitForSingleObject(wake_, delay);
        std::lock_guard lock(mutex_);
        if (!stop_.load()) safety::guard([&] { delay = process(); });
        if (stop_.load() || safety::disabled.load()) {
            if (job_) job_->abandon();
            // The game cannot resize its window while anybody holds its picture.
            source_.Reset();
            queue_.Reset();
            expected_queue_.store(nullptr);
            copy_.store(Copy::empty);
            return;
        }
    }
}

DWORD ExportWorker::process() {
    DWORD delay = INFINITE;
    try {
        if (plan_) {
            std::string reason;
            bool ending;
            { std::lock_guard lock(jobLifetime_); reason = reason_; ending = ending_.load(); }
            if (ending && !cancel_.load()) publish({Phase::Failed, 0, 0, reason});
            else if (!cancel_.load()) {
                auto& settings = plan_->settings;
                if (plan_->createOutputDirectory && !exporting::makeDirectories(settings.output.parent_path()))
                    throw std::runtime_error("Windows refused to create the export folder " +
                        settings.output.parent_path().u8string() + ". Choose another folder.");
                    const auto fps = exporting::presets.at(static_cast<size_t>(plan_->preset)).fps;
                    if (fps && (settings.fpsNumerator != fps * settings.subSamples || settings.fpsDenominator != 1))
                        throw std::invalid_argument("Export callbacks require the selected output frame rate");
                exporting::applyPreset(settings, plan_->preset);
                { std::lock_guard shown(progressLock_); outputPath_ = settings.output; }
                if (!plan_->composition.text.empty() || !plan_->composition.transitions.empty() || plan_->beforeTitles) {
                    if (!compositor_) compositor_.emplace();
                    auto before = std::move(settings.compose);
                    settings.compose = [this, before = std::move(before), edits = std::move(plan_->composition),
                        incoming = std::move(plan_->incoming), first = std::move(plan_->beforeTitles),
                        pictureAspect = plan_->pictureAspect, bars = exporting::barAspect(settings.letterbox),
                        filmAspect = settings.outputWidth && settings.outputHeight
                            ? double(settings.outputWidth) / settings.outputHeight : 0., num = settings.fpsNumerator,
                        den = settings.fpsDenominator](uint64_t i, auto* list, auto* source) mutable -> HRESULT {
                        if (before) {
                            const auto result = before(i, list, source);
                            if (FAILED(result)) return result;
                        }
                        if (first) {
                            const auto result = first(current_frame_);
                            if (FAILED(result)) return result;
                        }
                        const auto size = source->GetDesc();
                        edits.visible = overlay::visible_part(double(size.Width), size.Height, pictureAspect, filmAspect, bars);
                        const double us = double(i) * den * 1000000.0 / num;
                        if (us >= double(UINT64_MAX)) return E_INVALIDARG;
                        const auto result = overlay::compose(*compositor_, current_frame_, edits,
                            static_cast<uint64_t>(us), incoming ? incoming(i) : overlay::IncomingPicture{});
                        composed_ = result != S_FALSE && result != E_PENDING;
                        return result;
                    };
                }
                reading_pictures_ = bool(settings.openPictures);
                replaceJob(std::make_unique<exporting::Session>(
                    std::move(settings), std::move(plan_->clock)));
            } else publish({Phase::Cancelled, 0, 0, {}});
            plan_.reset();
        }
        if (job_) {
            // A stop with a reason is the session's own business: its next drain or poll
            // keeps the part so far, and a film that is only being finished goes on.
            if (cancel_.load()) job_->cancel();
            const auto copy = copy_.load();
            if (copy == Copy::submitted || copy == Copy::failed) {
                // The capture holds the buffer until its copy is done. Encoding can
                // take seconds, and the game cannot resize while we hold it here.
                source_.Reset();
                job_->drain(queue_.Get(), copy == Copy::submitted);
                queue_.Reset();
                expected_queue_.store(nullptr);
                copy_.store(Copy::empty);
            }
            job_->poll();
            const auto now = job_->progress();
            // The end is told below, once the job is gone and the next one may start.
            if (now.phase == Phase::Capturing || now.phase == Phase::Encoding) publish(now);
            switch (now.phase) {
            case Phase::Capturing:
                if (reading_pictures_ || (job_ && job_->wantsPictureFrame())) delay = 0;
                break;
            case Phase::Encoding: delay = 50; break;
            default:
                replaceJob(nullptr);
                // About 100 MB on the card. After a frame refused with titles in it the
                // card may still need them: they stay for the next film.
                if (!unconfirmed_) compositor_.reset();
                publish(now);
                break;
            }
        }
    } catch (const std::exception& e) {
        plan_.reset();
        if (copy_.load() == Copy::empty) replaceJob(nullptr);
        publish({Phase::Failed, 0, 0, e.what()});
    }
    return delay;
}
}
