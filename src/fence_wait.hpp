// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include "../include/replay/fault_guard.hpp"

namespace replay {
// Export worker and teardown only. A queued wait on another fence can stall
// the device indefinitely. On timeout retain the event for a late GPU signal.
inline HRESULT wait_for_fence(ID3D12Fence* fence, UINT64 value) {
    if (!value) return S_OK;
    const auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed >= value) return S_OK;
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return HRESULT_FROM_WIN32(GetLastError());
    const auto hr = fence->SetEventOnCompletion(value, event);
    if (SUCCEEDED(hr) && WaitForSingleObject(event, 5000) != WAIT_OBJECT_0) {
        safety::disable();
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    CloseHandle(event);
    if (FAILED(hr)) return hr;
    return fence->GetCompletedValue() == UINT64_MAX ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
}
}
