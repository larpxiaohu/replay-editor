// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <type_traits>
#include <windows.h>

namespace replay::safety {
// ABI v1 has no unregister. Published callbacks stay callable, including
// after their owner drops its loader reference. Never reset this latch.
inline std::atomic<bool> disabled{false};

inline void disable() noexcept {
    disabled.store(true, std::memory_order_release);
}

#if defined(_MSC_VER)
inline int filter(unsigned long code) noexcept {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        return EXCEPTION_EXECUTE_HANDLER;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

// An opaque call keeps MSVC from folding away the exceptional return path
// under /EHsc, even when the guarded callable is noexcept.
__declspec(noinline) inline bool invoke_seh(void (*call)(void*), void* context) {
    __try { call(context); }
    __except(filter(GetExceptionCode())) { return false; }
    return true;
}
#endif

// Keep C++ exception handling in a separate frame from the MSVC SEH thunk.
template<class F> void invoke_cpp(F& fn) noexcept {
    try { fn(); }
    catch (...) { disable(); }
}

// Run one step whether or not the latch is set, and report instead of latching.
// Used to hand the game back after a fault and around the editor's own threads.
template<class F> bool attempt(F&& fn) noexcept {
    struct Call { std::remove_reference_t<F>* fn; bool ok; } call{&fn, false};
    void (*run)(void*) = [](void* ptr) {
        auto& c = *static_cast<Call*>(ptr);
        try { (*c.fn)(); c.ok = true; } catch (...) {}
    };
#if defined(_MSC_VER)
    return invoke_seh(run, &call) && call.ok;
#else
    run(&call);
    return call.ok;
#endif
}

template<class F> void guard(F&& fn) noexcept {
    if (disabled.load(std::memory_order_acquire)) return;
#if defined(_MSC_VER)
    using Callable = std::remove_reference_t<F>;
    if (!invoke_seh([](void* ptr) { invoke_cpp(*static_cast<Callable*>(ptr)); }, &fn))
        disable();
#else
    invoke_cpp(fn);
#endif
}
}
