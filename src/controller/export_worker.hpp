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
    std::function<HRESULT(const overlay::Frame&)> beforeTitles; // on the Present thread
    double pictureAspect{}; // of the title's picture inside the window, 0: all of it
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
    // End for a reason the player did not choose. Keeps the film so far and says why.
    void stop(std::string reason) noexcept;
    bool progress(exporting::Progress& out, std::filesystem::path* output = nullptr);
private:
    enum class Copy { empty, recorded, submitted, failed };
    void run();
    void replaceJob(std::unique_ptr<exporting::Session>);
    std::mutex jobLifetime_;
    DWORD process();
    bool reading_pictures_{};
    HANDLE wake_;
    overlay::Frame current_frame_{};
    std::optional<overlay::Overlay> compositor_;
    // Titles were drawn into this frame's commands; and such a frame was then refused.
    bool composed_{}, unconfirmed_{};
    std::mutex mutex_;
    std::optional<ExportPlan> plan_;
    std::unique_ptr<exporting::Session> job_;
    // Of its own, because the worker holds mutex_ through every frame of a picture film and
    // the progress window and the stop reasons would starve behind it.
    std::mutex progressLock_;
    std::optional<exporting::Progress> progress_;
    void publish(exporting::Progress);
    std::filesystem::path outputPath_;
    std::string reason_;
    Microsoft::WRL::ComPtr<ID3D12Resource> source_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    std::atomic<uint64_t> frame_{0};
    std::atomic<ID3D12CommandQueue*> expected_queue_{nullptr};
    std::atomic<Copy> copy_{Copy::empty};
    std::atomic<bool> stop_{false}, cancel_{false}, ending_{false};
    std::thread thread_;
};
}
