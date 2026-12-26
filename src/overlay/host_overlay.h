// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../../include/replay/fault_guard.hpp"
#include "overlay.h"
#include "pipelines.h"
#include "../color/surface.h"
#include "xiaohu_present_v2.h"
#include <atomic>
#include <chrono>
#include <cstddef>

namespace replay::overlay {

inline Frame host_frame(const XiaohuPresent& p, DXGI_COLOR_SPACE_TYPE color) noexcept {
    const auto format = static_cast<DXGI_FORMAT>(p.format);
    return {static_cast<ID3D12Device*>(p.device), static_cast<ID3D12CommandQueue*>(p.queue),
            static_cast<ID3D12GraphicsCommandList*>(p.command_list), static_cast<ID3D12Resource*>(p.back_buffer),
            format, color, D3D12_RESOURCE_STATE_PRESENT};
}

inline Frame host_frame(const XiaohuPresent& p) noexcept {
    return host_frame(p, color::legacySpace(static_cast<DXGI_FORMAT>(p.format)));
}

// Register after any capture callbacks, outside loader lock. Keep the object
// and user data alive for the entire registered lifetime. Alternatively call
// overlay.present(host_frame(p), ui) last in a shared Present callback.
class HostOverlay {
public:
    using Prepare = Ui (*)(void*, const XiaohuPresent&, DXGI_COLOR_SPACE_TYPE&);
    using Complete = void (*)(void*, HRESULT) noexcept;
    // Runs on Present once the safety latch is set, until it returns true.
    using Fault = bool (*)(void*) noexcept;
    HostOverlay(Prepare prepare, void* user, Complete complete = nullptr, Fault fault = nullptr)
        : prepare_(prepare), user_(user), complete_(complete), fault_(fault) {}
    Overlay& renderer() { return renderer_; }

    bool attach(const XiaohuModApi& api) {
        if (!prepare_ || api.version != XIAOHU_MOD_API_VERSION ||
            api.size < offsetof(XiaohuModApi, on_present) + sizeof(api.on_present) || !api.on_present)
            return false;
        if (api.log) log_sink.store(api.log);
        HostOverlay* empty = nullptr;
        if (!registered_.compare_exchange_strong(empty, this)) return false;
        auto register_v2 = reinterpret_cast<XiaohuOnPresentV2>(
            GetProcAddress(GetModuleHandleW(nullptr), "xiaohu_on_present_v2"));
        if (register_v2 && register_v2(callback_v2)) return true;
        if (api.on_present(callback)) return true;
        registered_.store(nullptr);
        return false;
    }

    // What the host said of the frame being prepared. Null outside of prepare and on older hosts.
    const XiaohuPresentV2* present_v2() const noexcept { return v2_; }

    HRESULT last_result() const { return safety::disabled.load() ? E_FAIL : result_.load(); }
private:
    static void callback(const XiaohuPresent* p) noexcept {
        safety::guard([&] { dispatch(p, p ? color::legacySpace(static_cast<DXGI_FORMAT>(p->format)) : DXGI_COLOR_SPACE_CUSTOM); });
        after_fault();
    }
    static void callback_v2(const XiaohuPresentV2* p) noexcept {
        safety::guard([&] {
        if (!p || p->size < offsetof(XiaohuPresentV2, frame) + sizeof(p->frame)) {
            dispatch(nullptr, DXGI_COLOR_SPACE_CUSTOM);
            return;
        }
        const auto space = p->size >= offsetof(XiaohuPresentV2, color_space) + sizeof(p->color_space)
            ? static_cast<DXGI_COLOR_SPACE_TYPE>(p->color_space) : DXGI_COLOR_SPACE_CUSTOM;
        if (auto* self = registered_.load()) self->v2_ = p;
        dispatch(&p->frame, space);
        });
        if (auto* self = registered_.load()) self->v2_ = nullptr;
        after_fault();
    }
    static void after_fault() noexcept {
        if (!safety::disabled.load(std::memory_order_acquire)) return;
        auto* self = registered_.load();
        if (self && self->fault_ && !self->released_) self->released_ = self->fault_(self->user_);
    }
    static void dispatch(const XiaohuPresent* p, DXGI_COLOR_SPACE_TYPE space) noexcept {
        auto* self = registered_.load();
        if (!self) return;
        HRESULT result = E_FAIL;
        if (p) {
            safety::guard([&] {
                using Clock = std::chrono::steady_clock;
                const auto began = Clock::now();
                auto f = host_frame(*p, space);
                auto ui = self->prepare_(self->user_, *p, f.color_space);
                const auto prepared = Clock::now();
                result = self->renderer_.present(f, ui);
                self->said_slow(p->frame, prepared - began, Clock::now() - prepared);
            });
        }
        self->result_.store(result);
        if (self->complete_) self->complete_(self->user_, result);
    }
    // The host says once that a callback was slow. This says which half of it.
    void said_slow(uint64_t frame, std::chrono::nanoseconds prepare, std::chrono::nanoseconds draw) noexcept {
        constexpr auto limit = std::chrono::milliseconds(20);
        if ((prepare < limit && draw < limit) || said_ == 20) return;
        ++said_;
        log_line("ReplayEditor held the present of frame %llu: controller %.1f ms, drawing %.1f ms",
                 static_cast<unsigned long long>(frame), prepare.count() / 1e6, draw.count() / 1e6);
    }
    unsigned said_ = 0;
    inline static std::atomic<HostOverlay*> registered_{nullptr};
    Prepare prepare_;
    void* user_;
    const XiaohuPresentV2* v2_{};
    Complete complete_;
    Fault fault_;
    bool released_{false}; // Present thread only
    Overlay renderer_;
    std::atomic<HRESULT> result_{S_FALSE};
};
} // namespace replay::overlay
