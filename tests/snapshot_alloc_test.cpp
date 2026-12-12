// SPDX-License-Identifier: GPL-3.0-only
#include "replay/snapshot_file_sink.hpp"
#include <cassert>
#include <cstdlib>
#include <new>

namespace { bool fail_next = false; }
void* operator new(std::size_t size) {
    if (fail_next) {
        fail_next = false;
        throw std::bad_alloc();
    }
    if (auto* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
    auto sink = replay::make_snapshot_file_sink("failed.vclip", 8192);
    fail_next = true;
    assert(!sink->begin());
    assert(sink->begin());
    std::uint8_t data[4096]{};
    assert(sink->append(0, data, 1));
    fail_next = true;
    assert(!sink->append(33333, data, sizeof data));
    assert(!fail_next && !sink->commit());
    sink->abort();
    assert(sink->begin() && sink->append(0, data, sizeof data));
}
