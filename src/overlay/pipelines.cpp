// SPDX-License-Identifier: GPL-3.0-only
#include "pipelines.h"
#include "composite.h"
#include "../../include/replay/fault_guard.hpp"
#include "imgui.h"
#include "backends/imgui_impl_dx12.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace replay::overlay {
namespace {
using Clock = std::chrono::steady_clock;
using Shared = std::shared_ptr<const Kit>;

struct Entry {
    ComPtr<ID3D12Device> device;
    DXGI_FORMAT format{};
    DXGI_COLOR_SPACE_TYPE color{};
    std::shared_future<Shared> made;
    Clock::time_point asked{};
};
constexpr auto retry_after = std::chrono::seconds(5);

std::mutex entries_mutex;
std::vector<Entry>& entries() {
    // Never destroyed: a thread may still be making one as the process ends.
    static auto& list = *new std::vector<Entry>;
    return list;
}

HRESULT make(ID3D12Device* device, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color, Kit& out) {
    // The interface goes to a linear layer, or to an scRGB picture itself.
    if (!ImGui_ImplDX12_MakePipeline(device, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_UNKNOWN,
            DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &out.uiRoot, &out.uiPipeline)) return E_FAIL;
    if (color == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) return S_OK;
    return Composite::make_pipeline(device, format, color, &out.blendRoot, &out.blendPipeline);
}

std::shared_future<Shared> begin(ID3D12Device* raw, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color) {
    auto promise = std::make_shared<std::promise<Shared>>();
    auto future = promise->get_future().share();
    ComPtr<ID3D12Device> device = raw;
    // Made here, not on the thread: short of memory it is this picture that goes without,
    // while an exception that leaves the thread would end the game.
    auto result = std::make_shared<Kit>();
    auto work = [promise, result, device, format, color] {
        const auto start = Clock::now();
        safety::guard([&] {
            if (auto hook = before_pipelines.load()) hook();
            result->result = make(device.Get(), format, color, *result);
        });
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        log_line("ReplayEditor overlay: pipelines %s in %lld ms, off the present (format %d, color space %d)",
                 SUCCEEDED(result->result) ? "ready" : "FAILED", static_cast<long long>(ms),
                 static_cast<int>(format), static_cast<int>(color));
        promise->set_value(result);
    };
    try {
        std::thread(work).detach();
    } catch (...) {
        promise->set_value(result);
    }
    return future;
}

std::shared_future<Shared> find(ID3D12Device* device, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color) {
    std::lock_guard lock(entries_mutex);
    auto& list = entries();
    // Another device means the old one is gone with all that was made on it.
    list.erase(std::remove_if(list.begin(), list.end(),
        [&](const Entry& e) { return e.device.Get() != device; }), list.end());
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->format != format || it->color != color) continue;
        const bool ready = it->made.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        if (!ready || SUCCEEDED(it->made.get()->result) || Clock::now() - it->asked < retry_after) return it->made;
        list.erase(it);
        break;
    }
    list.push_back({device, format, color, begin(device, format, color), Clock::now()});
    return list.back().made;
}
}

void log_line(const char* format, ...) noexcept {
    const auto sink = log_sink.load();
    if (!sink) return;
    char text[400];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (length > 0) sink(text, static_cast<size_t>((std::min)(length, static_cast<int>(sizeof(text)) - 1)));
}

Shared kit(ID3D12Device* device, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color) {
    if (!device) return {};
    const auto made = find(device, format, color);
    return made.wait_for(std::chrono::seconds(0)) == std::future_status::ready ? made.get() : Shared{};
}

Shared kit_now(ID3D12Device* device, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color) {
    return device ? find(device, format, color).get() : Shared{};
}
}
