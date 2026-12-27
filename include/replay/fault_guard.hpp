// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <type_traits>
#include <windows.h>

namespace replay::safety {
// ABI v1 has no unregister. Published callbacks stay callable, including
// after their owner drops its loader reference. Never reset this latch.
inline std::atomic<bool> disabled{false};

// Why it was set, for the log: the first cause only. The last byte stays zero.
inline char cause[160]{};
inline std::atomic<bool> causeTaken{false};

inline void disable(const char* why) noexcept {
    if (!causeTaken.exchange(true)) std::strncpy(cause, why, sizeof(cause) - 1);
    disabled.store(true, std::memory_order_release);
}

// In a catch block.
inline void disable_by_exception() noexcept {
    try { throw; }
    catch (const std::exception& e) { disable(e.what()); }
    catch (...) { disable("an exception without words"); }
}

#if defined(_MSC_VER)
struct Trap { unsigned long code{}; const void* address{}; };
inline thread_local Trap trap{};

inline void disable_by_trap() noexcept {
    HMODULE module{};
    char file[MAX_PATH]{}, text[sizeof(cause)]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<const wchar_t*>(trap.address), &module))
        GetModuleFileNameA(module, file, MAX_PATH - 1);
    const char* name = std::strrchr(file, 92); // the last backslash
    std::snprintf(text, sizeof(text), "fault %08lx at %.60s+0x%llx", trap.code, name ? name + 1 : "?",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(trap.address) - reinterpret_cast<uintptr_t>(module)));
    disable(text);
}

inline int filter(const EXCEPTION_POINTERS* seen) noexcept {
    switch (seen->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        trap = {seen->ExceptionRecord->ExceptionCode, seen->ExceptionRecord->ExceptionAddress};
        return EXCEPTION_EXECUTE_HANDLER;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

// An opaque call keeps MSVC from folding away the exceptional return path
// under /EHsc, even when the guarded callable is noexcept.
__declspec(noinline) inline bool invoke_seh(void (*call)(void*), void* context) {
    __try { call(context); }
    __except(filter(GetExceptionInformation())) { return false; }
    return true;
}
#endif

// Keep C++ exception handling in a separate frame from the MSVC SEH thunk.
template<class F> void invoke_cpp(F& fn) noexcept {
    try { fn(); }
    catch (...) { disable_by_exception(); }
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
        disable_by_trap();
#else
    invoke_cpp(fn);
#endif
}
}
