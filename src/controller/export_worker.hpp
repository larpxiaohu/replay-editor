// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/export.hpp"
#include "xiaohu_mod_api.h"
#include "overlay/composition.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <optional>
#include <thread>

namespace replay::controller {
struct ExportPlan {
    exporting::Settings settings;
    exporting::Clock clock;
    exporting::Preset preset{};
    bool createOutputDirectory{};
    overlay::Composition composition;
    std::function<overlay::IncomingPicture(uint64_t outputIndex)> incoming;
};

// One job and one outstanding capture. The renderer only tries the mutex.
// The submission callback publishes the matching queue acknowledgement.
// Only the worker starts the clock, drains, polls, cancels and destroys jobs.
class ExportWorker {
public:
    ExportWorker();
    ~ExportWorker(); // teardown only after the host has delivered pending submissions
    bool start(ExportPlan);
    void record(const XiaohuPresent&, uint64_t output_index);
    void record(const XiaohuPresent&, uint64_t output_index, DXGI_COLOR_SPACE_TYPE);
    void submitted(uint64_t frame, ID3D12CommandQueue*) noexcept;
    void retired(uint64_t frame, bool success) noexcept;
    void cancel() noexcept;
    bool progress(exporting::Progress& out);
private:
    enum class Copy { empty, recorded, submitted, failed };
    void run();
    void replaceJob(std::unique_ptr<exporting::Session>);
    std::mutex jobLifetime_;
    DWORD process();
    bool reading_pictures_{};
    HANDLE wake_;
    overlay::Frame current_frame_{};
    overlay::Overlay compositor_;
    std::mutex mutex_;
    std::optional<ExportPlan> plan_;
    std::unique_ptr<exporting::Session> job_;
    std::optional<exporting::Progress> progress_;
    Microsoft::WRL::ComPtr<ID3D12Resource> source_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    std::atomic<uint64_t> frame_{0};
    std::atomic<ID3D12CommandQueue*> expected_queue_{nullptr};
    std::atomic<Copy> copy_{Copy::empty};
    std::atomic<bool> stop_{false}, cancel_{false};
    std::thread thread_;
};
}
