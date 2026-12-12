// SPDX-License-Identifier: GPL-3.0-only
#include "replay/fault_guard.hpp"
#include "export_worker.hpp"
#include <stdexcept>
#include "overlay/host_overlay.h"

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
    if (!lock || plan_ || job_) return false;
    cancel_.store(false);
    progress_.reset();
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
    if (!p.queue || !p.back_buffer || cancel_.load()) return;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !job_ || copy_.load() != Copy::empty) return;
    auto* source = static_cast<ID3D12Resource*>(p.back_buffer);
    safety::guard([&] {
        current_frame_ = overlay::host_frame(p, space);
        if (!job_->record(index, current_frame_.commands, source, space)) {
            SetEvent(wake_);
            return;
        }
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

void ExportWorker::replaceJob(std::unique_ptr<exporting::Session> replacement) {
    std::lock_guard lock(jobLifetime_);
    job_.swap(replacement);
}

bool ExportWorker::progress(exporting::Progress& out) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !progress_) return false;
    out = *progress_;
    return true;
}

void ExportWorker::run() {
    DWORD delay = INFINITE;
    for (;;) {
        WaitForSingleObject(wake_, delay);
        std::lock_guard lock(mutex_);
        if (!stop_.load()) safety::guard([&] { delay = process(); });
        if (stop_.load() || safety::disabled.load()) {
            if (job_) job_->abandon();
            return;
        }
    }
}

DWORD ExportWorker::process() {
    DWORD delay = INFINITE;
    try {
        if (plan_) {
            if (!cancel_.load()) {
                auto& settings = plan_->settings;
                if (plan_->createOutputDirectory) std::filesystem::create_directories(settings.output.parent_path());
                    const auto fps = exporting::presets.at(static_cast<size_t>(plan_->preset)).fps;
                    if (fps && (settings.fpsNumerator != fps || settings.fpsDenominator != 1))
                        throw std::invalid_argument("Export callbacks require the selected output frame rate");
                exporting::applyPreset(settings, plan_->preset);
                if (!plan_->composition.text.empty() || !plan_->composition.transitions.empty()) {
                    auto before = std::move(settings.compose);
                    settings.compose = [this, before = std::move(before), edits = std::move(plan_->composition),
                        incoming = std::move(plan_->incoming), num = settings.fpsNumerator,
                        den = settings.fpsDenominator](uint64_t i, auto* list, auto* source) -> HRESULT {
                        if (before) {
                            const auto result = before(i, list, source);
                            if (FAILED(result)) return result;
                        }
                        const double us = double(i) * den * 1000000.0 / num;
                        if (us >= double(UINT64_MAX)) return E_INVALIDARG;
                        return overlay::compose(compositor_, current_frame_, edits, static_cast<uint64_t>(us),
                            incoming ? incoming(i) : overlay::IncomingPicture{});
                    };
                }
                reading_pictures_ = bool(settings.openPictures);
                replaceJob(std::make_unique<exporting::Session>(
                    std::move(settings), std::move(plan_->clock)));
            } else progress_ = exporting::Progress{Phase::Cancelled, 0, 0, {}};
            plan_.reset();
        }
        if (job_) {
            if (cancel_.load()) job_->cancel();
            const auto copy = copy_.load();
            if (copy == Copy::submitted || copy == Copy::failed) {
                job_->drain(queue_.Get(), copy == Copy::submitted);
                source_.Reset();
                queue_.Reset();
                expected_queue_.store(nullptr);
                copy_.store(Copy::empty);
            }
            job_->poll();
            progress_ = job_->progress();
            switch (progress_->phase) {
            case Phase::Capturing: if (reading_pictures_) delay = 0; break;
            case Phase::Encoding: delay = 50; break;
            default: replaceJob(nullptr); break;
            }
        }
    } catch (const std::exception& e) {
        plan_.reset();
        progress_ = exporting::Progress{Phase::Failed, 0, 0, e.what()};
        if (copy_.load() == Copy::empty) replaceJob(nullptr);
    }
    return delay;
}
}
