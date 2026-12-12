// SPDX-License-Identifier: GPL-3.0-only
#include "replay/recorder.hpp"
#include <algorithm>
#include <cassert>
#include <vector>

using namespace replay;
std::uint64_t epoch = 0;
unsigned queries = 0;
std::uint64_t query_epoch() { ++queries; return epoch; }
struct Source final : EntitySource {
    unsigned char calls = 0;
    bool go_online = false;
    bool capture(std::uint8_t* dst, std::size_t cap, std::size_t& size) override {
        assert(cap >= 5);
        if (go_online) epoch = 0;
        size = 5;
        std::fill_n(dst, size, ++calls);
        return true;
    }
};
struct Log { int begins=0, commits=0, aborts=0; std::vector<unsigned> bytes; std::vector<std::uint64_t> times; };
struct Sink final : ClipSink {
    Log& log;
    bool switch_on_append = false;
    explicit Sink(Log& value) : log(value) {}
    bool begin() override { ++log.begins; return true; }
    bool append(std::uint64_t us, const std::uint8_t* p, std::size_t n) override {
        assert(n == 5 && std::all_of(p, p+n, [p](auto b){return b == p[0];}));
        if (switch_on_append) ++epoch;
        log.bytes.push_back(*p);
        log.times.push_back(us);
        return true;
    }
    bool commit() override { ++log.commits; return true; }
    void abort() noexcept override { ++log.aborts; }
};
int main() {
    Recorder rec(17, 5, query_epoch);
    Source src;
    Log ring, manual;
    Sink recent(ring);
    assert(rec.tick(0, src) == RecordResult::idle && !src.calls);
    ++epoch;
    assert(rec.toggle_manual(std::make_unique<Sink>(manual)) == RecordResult::ok);
    for (unsigned i=0; i<4; ++i) {
        assert(rec.tick(i*40000, src) == RecordResult::ok);
        assert(rec.tick(i*40000+100, src) == RecordResult::idle);
    }
    assert(rec.toggle_manual() == RecordResult::ok && manual.commits == 1);
    assert((manual.times == std::vector<std::uint64_t>{0,40000,80000,120000}));
    assert(rec.save_recent(120000, recent) == RecordResult::ok);
    assert((ring.bytes == std::vector<unsigned>{3,4}));
    assert((ring.times == std::vector<std::uint64_t>{0,40000}));
    assert(rec.save_recent(60120001, recent) == RecordResult::empty);
    rec.set_rolling(false);
    const auto idle_queries = queries;
    assert(rec.tick(60120002, src) == RecordResult::idle && src.calls == 4);
    assert(queries == idle_queries);
    assert(rec.toggle_manual(std::make_unique<Sink>(manual)) == RecordResult::ok);
    assert(rec.tick(60120003, src) == RecordResult::ok && src.calls == 5);
    epoch = 0;
    assert(rec.save_recent(60120004,recent) == RecordResult::denied && manual.aborts == 1);
    ++epoch;
    assert(rec.save_recent(60120005,recent) == RecordResult::empty);
    rec.set_rolling(true);
    assert(rec.tick(0, src) == RecordResult::ok);
    ++epoch;
    assert(rec.save_recent(1, recent) == RecordResult::empty);
    src.go_online = true;
    assert(rec.tick(2, src) == RecordResult::denied);
    epoch = 5;
    assert(rec.save_recent(3, recent) == RecordResult::empty);
    src.go_online = false;
    assert(rec.tick(4, src) == RecordResult::ok);
    Log interrupted;
    Sink pending(interrupted);
    pending.switch_on_append = true;
    assert(rec.save_recent(5, pending) == RecordResult::denied);
    assert(interrupted.aborts == 1 && interrupted.commits == 0);
    rec.set_window_seconds(2);
    assert(rec.tick(100000, src)==RecordResult::ok);
    assert(rec.save_recent(2100001,recent)==RecordResult::empty);
    Recorder missing(17, 5, nullptr);
    assert(!missing.active() && missing.toggle_manual() == RecordResult::denied);
}
