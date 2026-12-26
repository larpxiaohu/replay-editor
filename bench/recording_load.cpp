// SPDX-License-Identifier: GPL-3.0-only
// What recording costs while playing, with made-up scenes: time on the game's threads,
// processor time of the worker, memory, how far back the record reaches, and what one
// save does. Run it on a quiet PC: recording_bench [seconds]
#include "recorder/take.hpp"
#include "recording_fixture.hpp"
#include "replay/v4_scene_host.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <psapi.h>

using namespace replay;
using Clock = std::chrono::steady_clock;
namespace {
std::uint64_t epoch() { return 1; }
double us(Clock::time_point a) { return std::chrono::duration<double, std::micro>(Clock::now() - a).count(); }
struct Source final : EntitySource {
    scene::SceneCaptureBuffer buffer;
    tracks::SceneHistory record;
    bool capture(std::uint8_t*, std::size_t, std::size_t&) override { return false; }
    SampleHistory* history() override { return &record; }
    std::shared_ptr<const SceneSample> sample() override { return buffer.latest_sample(1); }
};
void line(const char* name, std::vector<double> v) {
    double sum = 0;
    for (auto x : v) sum += x;
    std::sort(v.begin(), v.end());
    std::printf("  %-26s mean %7.1f  p50 %7.1f  p99 %7.1f  max %7.1f us\n", name, sum / double(v.size()),
                v[v.size() / 2], v[v.size() * 99 / 100], v.back());
}
double cpu_ms() {
    FILETIME a, b, k, u;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    auto n = [](FILETIME f) { return double((std::uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
    return n(k) + n(u);
}
double thread_ms() {
    FILETIME a, b, k, u;
    GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u);
    auto n = [](FILETIME f) { return double((std::uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
    return n(k) + n(u);
}
double private_mb() {
    PROCESS_MEMORY_COUNTERS_EX m{sizeof(m)};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m));
    return double(m.PrivateUsage) / 1048576.0;
}
void run(const char* name, bench::SceneFixture fx, unsigned seconds, std::size_t limit) {
    std::printf("%s: %zu actors, %zu joints, limit %zu MB, %u s at 30 samples a second\n", name, fx.entities.size(),
                fx.bones.size(), limit >> 20, seconds);
    Source s;
    s.record.set_limits(60000000, limit);
    Recorder rec(64u << 20, 1u << 20, epoch);
    std::vector<double> ingest, tick;
    std::uint64_t now = 1000000;
    const double before = private_mb(), cpu = cpu_ms(), own = thread_ms();
    // Ten times as fast as play, in the same rhythm, so the worker sleeps in between.
    for (unsigned i = 0; i < seconds * 30; ++i, now += 33334) {
        auto& snap = fx.at(1, i + 1, now);
        auto a = Clock::now();
        s.buffer.ingest(snap);
        ingest.push_back(us(a));
        a = Clock::now();
        rec.tick(now, s);
        tick.push_back(us(a));
        std::this_thread::sleep_for(std::chrono::microseconds(3300));
    }
    s.record.flush(20000);
    const auto st = s.record.stats();
    line("ingest (script thread)", ingest);
    line("tick (present thread)", tick);
    std::printf("  worker %.2f ms per recorded second (%.1f %% of one core)\n",
                ((cpu_ms() - cpu) - (thread_ms() - own)) / seconds, ((cpu_ms() - cpu) - (thread_ms() - own)) / seconds / 10);
    std::printf("  holds %.1f s in %.1f MB, detail step %u, samples lost %llu, process +%.1f MB\n", st.held_us / 1e6,
                st.bytes / 1048576.0, st.detail, (unsigned long long)st.dropped, private_mb() - before);
    struct Sink final : ClipSink {
        bool collects() const override { return true; }
        bool begin() override { return true; }
        bool append(std::uint64_t, const std::uint8_t*, std::size_t) override { return true; }
        bool commit() override { return true; }
        void abort() noexcept override {}
    } sink;
    auto a = Clock::now();
    rec.save_recent(now, sink);
    std::printf("  save: %.1f us on the present thread, ", us(a));
    a = Clock::now();
    const auto blocks = s.record.window(0, now);
    take::Part part;
    part.origin_us = blocks.front()->first_us;
    part.end_us = now;
    for (auto& b : blocks) part.blocks.push_back(b.get());
    const auto file = std::filesystem::temp_directory_path() / "recording-bench.vclip";
    std::error_code ec;
    std::filesystem::remove(file, ec);
    std::string error;
    const bool ok = take::save_part(file, part, error);
    std::printf("%.0f ms on the save thread (%s, %.1f MB)\n", us(a) / 1000, ok ? "ok" : error.c_str(),
                double(std::filesystem::file_size(file, ec)) / 1048576.0);
    std::filesystem::remove(file, ec);
}
}
int main(int argc, char** argv) {
    const unsigned seconds = argc > 1 ? unsigned(std::max(10, std::atoi(argv[1]))) : 90;
    run("street", bench::street(), seconds, 110u << 20);
    run("crowd", bench::crowd(), seconds, 110u << 20);
    run("crowd, 16 GB PC short of memory", bench::crowd(), seconds, 50u << 20);
}
