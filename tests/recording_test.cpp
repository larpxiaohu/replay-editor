// SPDX-License-Identifier: GPL-3.0-only
// The rolling record, long takes, loads, crashes, short memory and slow drives,
// with made-up scenes in the host's own layout. No window, no graphics card.
#include "recorder/take.hpp"
#include "recording_fixture.hpp"
#include "replay/v4_scene_host.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

using namespace replay;
namespace fs = std::filesystem;
namespace {
std::atomic<std::uint64_t> session{1};
std::uint64_t epoch() { return session; }
constexpr std::uint64_t step = 33334;

struct Source final : EntitySource {
    scene::SceneCaptureBuffer buffer;
    tracks::SceneHistory record;
    bool capture(std::uint8_t*, std::size_t, std::size_t&) override { return false; }
    SampleHistory* history() override { return &record; }
    std::shared_ptr<const SceneSample> sample() override { return buffer.latest_sample(session); }
    void settle() { while (record.backlog()) Sleep(1); }
};
struct Folder {
    fs::path path;
    explicit Folder(const char* name) : path(fs::current_path() / (std::string("rec-") + name + "-" + std::to_string(GetCurrentProcessId()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Folder() { std::error_code ec; fs::remove_all(path, ec); }
    std::vector<fs::path> clips() const {
        std::vector<fs::path> out;
        for (auto& e : fs::directory_iterator(path)) if (e.path().extension() == L".vclip") out.push_back(e.path());
        std::sort(out.begin(), out.end());
        return out;
    }
    unsigned others() const {
        unsigned n = 0;
        for (auto& e : fs::directory_iterator(path)) n += e.path().extension() != L".vclip" && e.path().extension() != L".bmp";
        return n;
    }
};
format::Clip load(const fs::path& p) {
    format::Clip c;
    std::string error;
    if (!format::load(p, c, error)) std::printf("load %s: %s\n", p.u8string().c_str(), error.c_str());
    assert(error.empty());
    return c;
}
tracks::SceneTrack scene_of(const format::Clip& c) {
    tracks::SceneTrack t;
    assert(tracks::SceneTrack::parse(c, t));
    return t;
}
std::vector<tracks::TimedFrame> all_frames(const tracks::SceneTrack& t) {
    std::vector<tracks::TimedFrame> out, block;
    for (std::size_t b = 0; b < t.block_count(); ++b) {
        block.clear();
        assert(t.decode_block(b, block));
        for (auto& f : block) out.push_back(std::move(f));
    }
    return out;
}
struct Told {
    std::mutex mutex;
    std::vector<std::pair<std::string, fs::path>> list;
    take::Report report() {
        return [this](const std::string& s, const fs::path& p) { std::lock_guard l(mutex); list.push_back({s, p}); };
    }
    std::size_t count(const std::string& s) {
        std::lock_guard l(mutex);
        return std::size_t(std::count_if(list.begin(), list.end(), [&](auto& e) { return e.first == s; }));
    }
};
// A writer that only notes what the recorder tells it.
struct Notes { std::uint64_t origin{}, end{}; int commits{}, aborts{}; bool fail{}; };
struct NoteSink final : ClipSink {
    Notes& n;
    explicit NoteSink(Notes& v) : n(v) {}
    bool collects() const override { return true; }
    bool failed() const override { return n.fail; }
    bool begin() override { return true; }
    void set_origin(std::uint64_t t) override { n.origin = t; }
    void set_end(std::uint64_t t) override { n.end = t; }
    bool append(std::uint64_t, const std::uint8_t*, std::size_t) override { assert(false); return false; }
    bool commit() override { ++n.commits; return true; }
    void abort() noexcept override { ++n.aborts; }
};

// A clip made from finished blocks says the same as one built from all samples at once.
void blocks_make_the_same_clip() {
    Folder dir("same");
    auto fx = bench::street();
    Source s;
    s.record.set_limits(60000000, 200u << 20);
    std::vector<tracks::TimedFrame> direct;
    std::uint64_t t = 5000000;
    for (unsigned i = 0; i < 200; ++i, t += step) {
        s.buffer.ingest(fx.at(1, i + 1, t));
        auto sample = s.buffer.latest_sample(1);
        tracks::Frame f;
        assert(sample && sample->player() && sample->read(f));
        direct.push_back({t - 5000000, f});
        while (s.record.backlog() > 8) Sleep(1);
        assert(s.record.offer(t, sample));
    }
    assert(s.record.flush(10000));
    const auto blocks = s.record.window(0, t);
    assert(blocks.size() >= 3 && blocks.front()->first_us == 5000000);
    take::Part part;
    part.origin_us = blocks.front()->first_us;
    part.end_us = t;
    for (auto& b : blocks) part.blocks.push_back(b.get());
    std::string error;
    assert(take::save_part(dir.path / "a.vclip", part, error));
    const auto clip = load(dir.path / "a.vclip");
    const auto track = scene_of(clip);
    const auto got = all_frames(track);
    assert(got.size() == direct.size() && track.frame_count() == 200 && clip.assets.size() == 136);

    format::Track reference;
    std::vector<format::AssetEntry> assets;
    assert(tracks::build_scene_track(direct, reference, assets));
    tracks::SceneTrack old;
    assert(tracks::SceneTrack::parse_payload(reference.payload, old));
    const auto want = all_frames(old);
    for (std::size_t i = 0; i < got.size(); ++i) {
        assert(got[i].time_us == want[i].time_us && got[i].frame.tick_id == want[i].frame.tick_id);
        const auto &a = *got[i].frame.characters, &b = *want[i].frame.characters;
        assert(a.size() == b.size() && a.size() == 40);
        for (std::size_t c = 0; c < a.size(); ++c) {
            const auto other = std::find_if(b.begin(), b.end(), [&](auto& e) { return e.stable_id == a[c].stable_id; });
            assert(other != b.end() && a[c].transform.position == other->transform.position);
            assert(a[c].qts_bones.size() == other->qts_bones.size());
            for (std::size_t j = 0; j < a[c].qts_bones.size(); ++j)
                for (int k = 0; k < 4; ++k)
                    assert(std::abs(a[c].qts_bones[j].quat[k] - other->qts_bones[j].quat[k]) < 0.01f);
        }
    }
    // Seeking lands on the same sample as playing.
    tracks::Frame at;
    assert(track.sample_at(got[150].time_us, at) && at.tick_id == got[150].frame.tick_id);
}

// Too much for the memory limit: detail goes, the length and the player stay.
void short_memory_costs_detail_first() {
    auto fx = bench::crowd();
    Source s;
    constexpr std::size_t limit = 60u << 20;
    s.record.set_limits(60000000, limit);
    std::uint64_t t = 1000000;
    std::size_t most = 0;
    for (unsigned i = 0; i < 30 * 90; ++i, t += step) {
        s.buffer.ingest(fx.at(1, i + 1, t));
        while (s.record.backlog() > 4) Sleep(1);
        s.record.offer(t, s.buffer.latest_sample(1));
        most = std::max(most, s.record.stats().bytes);
    }
    assert(s.record.flush(20000));
    const auto stats = s.record.stats();
    std::printf("short memory: step %u, holds %.1f s in %.1f MB, highest %.1f MB, thinned %llu\n", stats.detail,
                stats.held_us / 1e6, stats.bytes / 1048576.0, most / 1048576.0, (unsigned long long)stats.thinned);
    assert(stats.detail >= 1 && most < limit + (16u << 20) && stats.dropped == 0);
    assert(stats.held_us > 45000000);
    const auto blocks = s.record.window(t - 4000000, t);
    tracks::SceneTrack track;
    std::vector<const tracks::SceneBlock*> scenes;
    for (auto& b : blocks) scenes.push_back(&b->scene);
    format::Bytes payload, block;
    std::vector<format::AssetEntry> assets;
    assert(tracks::scene_track_head(scenes, blocks.front()->first_us, payload, assets));
    for (auto* b : scenes) {
        tracks::rebase_scene_block(*b, blocks.front()->first_us, block);
        payload.insert(payload.end(), block.begin(), block.end());
    }
    assert(tracks::SceneTrack::parse_payload(payload, track));
    for (auto& f : all_frames(track)) {
        const auto& people = *f.frame.characters;
        const auto player = std::find_if(people.begin(), people.end(), [](auto& c) { return c.entity_flags & 1; });
        assert(player != people.end() && player->qts_bones.size() == 817 && people.size() == 80);
    }
}

void detail_steps_keep_the_player() {
    auto fx = bench::street();
    scene::SceneCaptureBuffer buffer;
    buffer.ingest(fx.at(1, 1, 1000));
    auto rigs = [&](tracks::Detail d) {
        tracks::Frame f;
        assert(buffer.latest(1, f));
        tracks::reduce_detail(f, d);
        std::size_t n = 0;
        for (auto& c : *f.characters) {
            n += !c.qts_bones.empty();
            if (c.entity_flags & 1) assert(c.qts_bones.size() == 817);
        }
        assert(f.characters->size() == 40 && f.vehicles->size() == 48);
        return n;
    };
    assert(rigs(tracks::Detail::full) == 24 && rigs(tracks::Detail::half_rate) == 24);
    assert(rigs(tracks::Detail::near_only) == 9 && rigs(tracks::Detail::minimum) == 4);
}

// Between two samples: no weather that never was, no joints under a foreign layout.
void in_between_makes_nothing_up() {
    tracks::Frame a, b, out;
    a.generation = b.generation = 1;
    a.has_v2_scene = b.has_v2_scene = true;
    a.weather_from = 1; a.weather_to = 2; a.weather_blend = 1.f;
    b.weather_from = 2; b.weather_to = 3; b.weather_blend = 0.f;
    tracks::Character c;
    c.stable_id = 5;
    c.model_hash = 6;
    for (unsigned i = 0; i < 3; ++i) c.transform.axes[i][i] = 1.f;
    a.characters.emplace().push_back(c);
    c.qts_bones.resize(4);
    c.bone_layout_id = 77;
    b.characters.emplace().push_back(c);
    assert(tracks::interpolate_frames(a, b, .25f, 33333, out));
    assert(out.weather_from == 1 && out.weather_to == 2 && out.weather_blend == 1.f);
    assert(out.characters->front().qts_bones.empty() && !out.characters->front().bone_layout_id);
    assert(tracks::interpolate_frames(a, b, .75f, 33333, out));
    assert(out.weather_from == 2 && out.weather_to == 3 && out.weather_blend == 0.f);
    assert(out.characters->front().qts_bones.size() == 4 && out.characters->front().bone_layout_id == 77);
    b.weather_from = 1; b.weather_to = 2;
    assert(tracks::interpolate_frames(a, b, .25f, 33333, out) && std::abs(out.weather_blend - .75f) < 1e-5f);
}

// A damaged clip is refused, not played with wild times.
void samples_out_of_order_are_refused() {
    auto fx = bench::street();
    scene::SceneCaptureBuffer buffer;
    tracks::SceneBlockBuilder builder;
    for (unsigned i = 0; i < 3; ++i) {
        tracks::Frame f;
        buffer.ingest(fx.at(1, i + 1, 1000000 + i * step));
        assert(buffer.latest(1, f) && builder.add(1000000 + i * step, f));
    }
    tracks::SceneBlock block;
    assert(builder.finish(block) && block.time_offsets.size() == 3);
    auto readable = [&] {
        format::Bytes payload, body;
        std::vector<format::AssetEntry> assets;
        assert(tracks::scene_track_head({&block}, 0, payload, assets));
        tracks::rebase_scene_block(block, 0, body);
        payload.insert(payload.end(), body.begin(), body.end());
        tracks::SceneTrack track;
        std::vector<tracks::TimedFrame> frames;
        assert(tracks::SceneTrack::parse_payload(payload, track));
        return track.decode_block(0, frames);
    };
    assert(readable());
    const std::uint64_t early = 5;
    std::memcpy(block.data.data() + block.time_offsets[2], &early, 8);
    assert(!readable());
}

// The host calls everybody without a script handle a driver.
void everybody_gets_a_seat_of_their_own() {
    bench::SceneFixture fx(6, 2, 0, {});
    fx.at(1, 1, 1000);
    auto& car = fx.entities[6];
    auto sit = [&](unsigned who, float side, float ahead, int seat) {
        auto& e = fx.entities[who];
        e.parent_id = car.stable_id;
        e.seat_or_slot = seat;
        // The car looks along the world's x axis; its right hand is minus y.
        e.transform.pos[0] = car.transform.pos[0] + ahead;
        e.transform.pos[1] = car.transform.pos[1] - side;
        e.transform.pos[2] = car.transform.pos[2];
    };
    car.transform = {{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {200, 90, 10}};
    sit(0, .4f, .3f, -1);
    sit(1, -.4f, .3f, -1);  // the driver
    sit(2, .4f, -.7f, -1);
    sit(3, -.4f, -.7f, -1);
    auto& alone = fx.entities[4];
    alone.parent_id = fx.entities[7].stable_id;
    alone.seat_or_slot = -1;
    scene::SceneCaptureBuffer buffer;
    buffer.ingest(fx.snap);
    tracks::Frame f;
    assert(buffer.latest(1, f));
    auto seat = [&](unsigned who) {
        for (auto& c : *f.characters) if (c.stable_id == fx.entities[who].stable_id) return c.seat_or_slot;
        return 99;
    };
    assert(seat(1) == -1 && seat(0) == 0 && seat(3) == 1 && seat(2) == 2);
    assert(seat(4) == -1 && seat(5) == -3);
    // A seat the game named itself is not given away.
    fx.entities[2].seat_or_slot = 2;
    fx.entities[3].seat_or_slot = -1;
    buffer.ingest(fx.snap);
    assert(buffer.latest(1, f) && seat(2) == 2 && seat(3) == 1 && seat(1) == -1 && seat(0) == 0);
}

// The worker cannot follow at all: samples are lost, the caller never waits.
void full_queue_never_waits() {
    auto fx = bench::crowd();
    Source s;
    s.record.set_limits(60000000, 64u << 20);
    s.buffer.ingest(fx.at(1, 1, 1000));
    const auto sample = s.buffer.latest_sample(1);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    s.record.offer(1, sample); // starts the worker
    double worst = 0;
    std::vector<double> all;
    for (unsigned i = 1; i < 2000; ++i) {
        QueryPerformanceCounter(&a);
        s.record.offer(1 + i * step, sample);
        QueryPerformanceCounter(&b);
        all.push_back(double(b.QuadPart - a.QuadPart) * 1e6 / double(f.QuadPart));
    }
    std::sort(all.begin(), all.end());
    worst = all[all.size() * 99 / 100];
    const auto stats = s.record.stats();
    std::printf("full queue: lost %llu of 2000, p99 %.2f us\n", (unsigned long long)stats.dropped, worst);
    assert(stats.dropped > 1000 && worst < 200);
    assert(s.record.flush(20000));
}

void loads_pauses_and_switches() {
    auto fx = bench::street();
    Source s;
    s.record.set_limits(60000000, 200u << 20);
    Recorder rec(64u << 20, 1u << 20, epoch);
    std::uint64_t t = 1000000, tick = 0;
    auto run = [&](double seconds, RecordResult want = RecordResult::ok) {
        for (auto end = t + std::uint64_t(seconds * 1e6); t < end; t += step) {
            s.buffer.ingest(fx.at(1, ++tick, t));
            while (s.record.backlog() > 8) Sleep(1);
            const auto r = rec.tick(t, s);
            if (r != want) { std::printf("tick %d\n", int(r)); assert(false); }
        }
    };
    auto stand_still = [&](double seconds) { // the host delivers nothing new
        for (auto end = t + std::uint64_t(seconds * 1e6); t < end; t += 16667)
            assert(rec.tick(t, s) == RecordResult::idle);
    };
    run(6);
    Notes take;
    assert(rec.toggle_manual(std::make_unique<NoteSink>(take)) == RecordResult::ok);
    const auto start = t;
    run(3);
    assert(take.origin == start);
    // Pause menu: the same street comes back, the take goes on.
    stand_still(20);
    run(2);
    assert(rec.manual_active() && !take.commits);
    // Character switch: another one is the player now, in the same world.
    fx.entities[0].entity_flags = 0;
    fx.entities[5].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
    run(2);
    assert(rec.manual_active());
    // A cutscene brings new people without a break in the samples.
    fx.id_base += 1000;
    run(2);
    assert(rec.manual_active());
    // A load: nothing for three seconds, then nobody of before.
    const auto before = t - step;
    stand_still(3);
    fx.id_base += 0x5000;
    s.buffer.ingest(fx.at(1, ++tick, t));
    assert(rec.tick(t, s) == RecordResult::world_changed);
    assert(!rec.manual_active() && take.commits == 1 && !take.aborts && take.end == before);
    t += step;
    // Right after a load a save still means the moment before it.
    run(2);
    assert(s.record.flush(10000));
    auto blocks = s.record.window(0, t);
    assert(!blocks.empty() && blocks.back()->last_us == before);
    // Later it means the new world only.
    run(6);
    assert(s.record.flush(10000));
    blocks = s.record.window(0, t);
    assert(!blocks.empty() && blocks.front()->first_us > before && blocks.back()->last_us == t - step);

    // A load during which the host goes on sampling a world without a player.
    Notes second;
    assert(rec.toggle_manual(std::make_unique<NoteSink>(second)) == RecordResult::ok);
    run(2);
    const auto last_seen = t - step;
    fx.entities[5].entity_flags = 0;
    run(0.9, RecordResult::idle);
    bool stopped = false;
    for (int i = 0; i < 12 && !stopped; ++i, t += step) {
        s.buffer.ingest(fx.at(1, ++tick, t));
        stopped = rec.tick(t, s) == RecordResult::world_changed;
    }
    assert(stopped && second.commits == 1 && second.end == last_seen);

    // The drive filled up: the recorder commits what the writer has.
    fx.entities[5].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
    Notes third;
    assert(rec.toggle_manual(std::make_unique<NoteSink>(third)) == RecordResult::ok);
    run(1);
    third.fail = true;
    assert(rec.tick(t, s) == RecordResult::idle && !rec.manual_active() && third.commits == 1);
    t += step;

    // Switched off, nothing is asked and nothing is kept.
    rec.set_rolling(false);
    assert(rec.tick(t, s) == RecordResult::idle && !rec.active());
}

// As it is for everybody who has not switched the buffer on: takes far apart.
void every_take_begins_afresh() {
    auto fx = bench::street();
    Source s;
    Recorder rec(64u << 20, 1u << 20, epoch);
    rec.set_rolling(false);
    std::uint64_t t = 1000000, tick = 0;
    auto once = [&] {
        s.buffer.ingest(fx.at(1, ++tick, t));
        s.settle();
        const auto r = rec.tick(t, s);
        t += step;
        return r;
    };
    auto start = [&](Notes& n) { assert(rec.toggle_manual(std::make_unique<NoteSink>(n)) == RecordResult::ok); };
    Notes first, second, third, fourth;
    start(first);
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    assert(rec.toggle_manual({}, t) == RecordResult::ok && first.commits == 1);
    // Ten minutes later in another street: nobody of before is there.
    for (int i = 0; i < 5; ++i) assert(once() == RecordResult::idle);
    t += 600000000;
    fx.id_base += 0x5000;
    start(second);
    const auto there = t;
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    assert(rec.manual_active() && second.origin == there && !second.aborts);
    // A load ends it, and the one after that is whole again.
    t += 3000000;
    fx.id_base += 0x5000;
    assert(once() == RecordResult::world_changed && !rec.manual_active() && second.commits == 1);
    start(third);
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    assert(rec.toggle_manual({}, t) == RecordResult::ok && third.commits == 1 && !third.aborts);

    // Pressed on the loading screen: the take waits for the player.
    fx.entities[0].entity_flags = 0;
    start(fourth);
    for (int i = 0; i < 60; ++i) assert(once() == RecordResult::idle);
    assert(rec.manual_active() && !fourth.commits && !fourth.aborts);
    fx.entities[0].entity_flags = XIAOHU_ENTITY_IS_LOCAL_PLAYER;
    fx.id_base += 0x5000;
    const auto awake = t;
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    assert(rec.toggle_manual({}, t) == RecordResult::ok && fourth.origin == awake && fourth.commits == 1);

    // The same with the buffer on, begun while the old world was the last one seen.
    Notes fifth;
    rec.set_rolling(true);
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    start(fifth);
    t += 3000000;
    fx.id_base += 0x5000;
    const auto anew = t;
    for (int i = 0; i < 40; ++i) assert(once() == RecordResult::ok);
    assert(rec.manual_active() && fifth.origin == anew && !fifth.aborts);
}

struct TakeRun {
    bench::SceneFixture fx = bench::SceneFixture(10, 10, 5, {817, 150, 150});
    Source source;
    audio::Capture sound{60, epoch};
    std::atomic<std::uint64_t> now{0};
    Told told;
    std::uint64_t t = 10000000, tick = 0;
    TakeRun() {
        source.record.set_limits(30000000, 64u << 20);
        sound.set_local_session(true);
    }
    take::Sources sources() {
        take::Sources s;
        s.scene = &source.record;
        s.sound = &sound;
        s.epoch = epoch;
        s.now_us = [this] { return now.load(); };
        return s;
    }
    // speed: how many recorded seconds pass per real second
    void play(double seconds, double speed) {
        std::vector<std::int16_t> pcm(1600 * 2);
        const auto began = GetTickCount64();
        const auto first = t;
        for (const auto end = t + std::uint64_t(seconds * 1e6); t < end; t += step) {
            while (source.record.backlog() > 20) Sleep(1); // time runs faster here than in play
            source.buffer.ingest(fx.at(session, ++tick, t));
            source.record.offer(t, source.buffer.latest_sample(session));
            for (std::size_t i = 0; i < pcm.size(); ++i) pcm[i] = std::int16_t(1000 + tick % 100);
            while (!sound.append({pcm.data(), 1601, 48000, 2, audio::Encoding::s16, t * 1000}) && session) Sleep(0);
            now = t;
            while (double(GetTickCount64() - began) * speed < double(t - first) / 1000.0) Sleep(1);
        }
    }
};
// Clips of one take follow each other without a hole and hold what was played.
void check_parts(const std::vector<fs::path>& clips, std::uint64_t length_us, bool whole = true) {
    std::uint64_t total = 0, ticks = 0, last_tick = 0;
    for (auto& p : clips) {
        const auto c = load(p);
        total += c.duration_ms;
        const auto frames = all_frames(scene_of(c));
        assert(frames.front().time_us < 70000);
        for (auto& f : frames) {
            assert(f.frame.tick_id > last_tick && (!whole || !last_tick || f.frame.tick_id == last_tick + 1));
            last_tick = f.frame.tick_id;
            ++ticks;
        }
        const auto wave = std::find_if(c.tracks.begin(), c.tracks.end(), [](auto& x) { return x.tag == format::fourcc('W','A','V','E'); });
        assert(wave != c.tracks.end());
        std::istringstream in(std::string(wave->payload.begin(), wave->payload.end()), std::ios::binary);
        audio::Clip pcm;
        assert(audio::Clip::read_wave(in, pcm));
        assert(std::llabs((long long)(pcm.stereo.size() / 96) - (long long)c.duration_ms) <= 1);
        if (whole) {
            const auto silent = std::count(pcm.stereo.begin(), pcm.stereo.end(), std::int16_t(0));
            assert(silent < 9600); // the last samples of the last part may still be on their way
        }
    }
    std::printf("  %zu clips, %.1f of %.1f s, %llu samples\n", clips.size(), total / 1000.0, length_us / 1e6, (unsigned long long)ticks);
    assert(!whole || std::llabs((long long)total * 1000 - (long long)length_us) < 200000);
}
take::Limits small_limits() {
    take::Limits l;
    l.segment_us = 1000000;
    l.part_us = 8000000;
    l.file_bytes = 1u << 20;
    l.spare_bytes = 0;
    return l;
}

void long_take_becomes_a_row_of_clips() {
    Folder dir("long");
    Folder projects("projects");
    TakeRun run;
    auto limits = small_limits();
    limits.projects = projects.path;
    take::Take take(dir.path, run.sources(), limits, run.told.report());
    run.source.record.cut();
    take.start(run.t);
    const auto start = run.t;
    run.play(40, 15);
    take.stop(run.t);
    while (!take.finished()) Sleep(5);
    assert(run.source.record.stats().dropped == 0);
    const auto clips = dir.clips();
    assert(clips.size() >= 4 && clips.size() <= 6 && run.told.count("Clip saved.") == clips.size());
    check_parts(clips, run.t - start);
    assert(dir.others() == 0);
    // One project holds the whole take in order.
    unsigned found = 0;
    for (auto& e : fs::directory_iterator(projects.path)) {
        format::Project project;
        std::string error;
        assert(format::load(e.path(), project, error) && project.clips.size() == clips.size());
        for (std::size_t i = 0; i < clips.size(); ++i) assert(project.clips[i].file == clips[i].filename().u8string());
        ++found;
    }
    assert(found == 1);
}

// Twenty seconds in the menu are not twenty seconds of clip.
void a_long_pause_is_left_out() {
    Folder dir("pause");
    TakeRun run;
    auto limits = small_limits();
    limits.part_us = 60000000;
    take::Take take(dir.path, run.sources(), limits, run.told.report());
    take.start(run.t);
    run.play(8, 10);
    run.t += 20000000;
    run.play(8, 10);
    take.stop(run.t + 15000000); // stopped from the menu
    while (!take.finished()) Sleep(5);
    const auto clips = dir.clips();
    assert(clips.size() == 2 && dir.others() == 0);
    check_parts(clips, 16000000);
}

// Ten minutes of buffer begin inside a block, so the clip is a little longer.
void ten_minutes_keep_their_sound() {
    Folder dir("ten");
    TakeRun run;
    std::vector<std::int16_t> pcm(601 * 48000 * 2, 500);
    tracks::HistoryBlock block;
    block.first_us = block.last_us = 1000000;
    block.frames = 1;
    block.snap.assign(13, 0);
    block.snap[8] = 1;
    take::Part part;
    part.origin_us = 1000000;
    part.end_us = 602000000;
    part.blocks.push_back(&block);
    part.sound.push_back({take::sound_frame(1000000), pcm.data(), pcm.size() / 2});
    std::string error;
    assert(take::save_part(dir.path / "ten.vclip", part, error));
    const auto clip = load(dir.path / "ten.vclip");
    const auto& wave = clip.tracks.back();
    assert(clip.duration_ms == 601000 && wave.tag == format::fourcc('W','A','V','E'));
    std::istringstream in(std::string(wave.payload.begin(), wave.payload.end()), std::ios::binary);
    audio::Clip sound;
    assert(audio::Clip::read_wave(in, sound) && sound.stereo.size() == pcm.size() && sound.stereo.back() == 500);
}

// A hole of more than ten seconds would end one clip and begin the next, like a pause.
void slow_drive_loses_detail_not_the_take() {
    Folder dir("slow");
    TakeRun run;
    run.source.record.set_limits(6000000, 64u << 20);
    auto limits = small_limits();
    limits.part_us = 60000000;
    int writes = 0;
    limits.before_write = [&] { if (++writes == 2) Sleep(1100); }; // 11 recorded seconds, of which the ring keeps 6
    take::Take take(dir.path, run.sources(), limits, run.told.report());
    take.start(run.t);
    run.play(30, 10);
    take.stop(run.t);
    while (!take.finished()) Sleep(5);
    const auto clips = dir.clips();
    assert(clips.size() == 1 && !take.troubled());
    check_parts(clips, 30000000, false);
    const auto frames = all_frames(scene_of(load(clips[0])));
    assert(frames.size() > 300 && frames.back().time_us > 29000000);
}

void full_drive_ends_cleanly() {
    Folder dir("full");
    TakeRun run;
    auto limits = small_limits();
    limits.spare_bytes = UINT64_MAX / 2;
    take::Take take(dir.path, run.sources(), limits, run.told.report());
    take.start(run.t);
    run.play(6, 10);
    for (int i = 0; i < 400 && !take.troubled(); ++i) Sleep(5);
    assert(take.troubled() && run.told.count("Drive full. The take ends here.") == 1);
    take.stop(run.t);
    while (!take.finished()) Sleep(5);
    assert(dir.others() == 0);
}

void other_session_leaves_nothing() {
    Folder dir("session");
    TakeRun run;
    take::Take take(dir.path, run.sources(), small_limits(), run.told.report());
    take.start(run.t);
    run.play(6, 10);
    take.abandon();
    while (!take.finished()) Sleep(5);
    assert(dir.clips().empty() && dir.others() == 0);
}

int crash_child(const fs::path& dir) {
    auto* run = new TakeRun;
    auto limits = small_limits();
    limits.part_us = 60000000;
    auto* take = new take::Take(dir, run->sources(), limits, run->told.report());
    take->start(run->t);
    run->play(20, 10);
    TerminateProcess(GetCurrentProcess(), 77); // no destructor, no flush
    return 0;
}
void a_crash_costs_seconds() {
    Folder dir("crash");
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(self) + L"\" crash \"" + dir.path.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    assert(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    // While the game lives its journals belong to it.
    Told early;
    Sleep(1200);
    assert(take::recover(dir.path, small_limits(), early.report()) == 0);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    const auto child = pi.dwProcessId;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    assert(code == 77 && dir.clips().empty() && dir.others() > 0);
    // Half a record at the end, and a save that was cut off.
    std::vector<fs::path> journals;
    for (auto& e : fs::directory_iterator(dir.path)) if (e.path().extension() == L".vtake") journals.push_back(e.path());
    std::sort(journals.begin(), journals.end());
    { std::ofstream(journals.back(), std::ios::app | std::ios::binary) << "VTK1 half a record"; }
    { std::ofstream(dir.path / ("Clip-1-" + std::to_string(child) + "-0.vclip.tmp-" + std::to_string(child))) << "x"; }
    auto limits = small_limits();
    limits.part_us = 60000000;
    Told told;
    const auto made = take::recover(dir.path, limits, told.report());
    const auto clips = dir.clips();
    assert(made == 1 && clips.size() == 1 && told.count("Recovered a take the game did not finish.") == 1);
    const auto clip = load(clips[0]);
    std::printf("crash after 20 s: %.1f s recovered\n", clip.duration_ms / 1000.0);
    assert(clip.duration_ms > 14000 && clip.duration_ms < 21000 && !all_frames(scene_of(clip)).empty());
    assert(dir.others() == 0);
    assert(take::recover(dir.path, limits, told.report()) == 0);
}

void old_pictures_are_thinned_first() {
    struct Frame {
        std::uint64_t time;
        std::shared_ptr<const std::vector<std::uint8_t>> blocks;
        std::shared_ptr<int> stop;
    };
    std::deque<Frame> list;
    const auto data = std::make_shared<const std::vector<std::uint8_t>>(50000);
    const auto run = std::make_shared<int>();
    std::size_t bytes = 0;
    for (std::uint64_t t = 0; t < 60000000; t += 33333) { list.push_back({t, data, run}); bytes += 50000; }
    const auto all = list.size();
    std::size_t part = bytes;
    auto some = list;
    picture::thin_pictures(some, part, bytes * 7 / 10, 60000000);
    assert(part <= bytes * 7 / 10 && part == some.size() * 50000 && some.front().time == 0);
    // The recent half is untouched, the older one has half its pictures.
    const auto recent = [&](auto& l, std::uint64_t from) {
        return std::count_if(l.begin(), l.end(), [&](auto& f) { return f.time >= from; });
    };
    assert(recent(some, 40000000) == recent(list, 40000000));
    picture::thin_pictures(list, bytes, 1, 60000000);
    std::uint64_t longest = 0;
    for (std::size_t i = 1; i < list.size(); ++i) longest = std::max(longest, list[i].time - list[i - 1].time);
    std::printf("pictures: %zu -> %zu, longest hold %.2f s\n", all, list.size(), longest / 1e6);
    assert(longest <= 1100000 && recent(list, 55100000) >= 145);
}

void sound_ring_grows_and_keeps() {
    audio::Capture c(1, epoch);
    c.set_local_session(true);
    std::vector<std::int16_t> pcm(9600);
    for (unsigned i = 0; i < 30; ++i) {
        for (auto& v : pcm) v = std::int16_t(i + 1);
        assert(c.append({pcm.data(), 4800, 48000, 2, audio::Encoding::s16, i * 100000000ull}));
        if (i == 14) { c.set_seconds(5); assert(c.seconds() == 5); }
    }
    const auto got = c.snapshot(500000000, 3000000000);
    assert(got.stereo.size() == 240000);
    for (std::size_t i = 0; i < got.stereo.size(); ++i) assert(got.stereo[i] == std::int16_t(i / 9600 + 6));

    // A long silence is only noted. The loud second that lay there before stays unheard.
    audio::Capture little(1, epoch);
    little.set_local_session(true);
    std::fill(pcm.begin(), pcm.end(), std::int16_t(9));
    for (unsigned i = 0; i < 10; ++i) assert(little.append({pcm.data(), 4800, 48000, 2, audio::Encoding::s16, i * 100000000ull}));
    assert(little.append({pcm.data(), 4800, 48000, 2, audio::Encoding::s16, 1600000000ull}));
    const auto quiet = little.snapshot(1000000000, 1700000000);
    assert(quiet.stereo.size() == 67200);
    for (std::size_t i = 0; i < quiet.stereo.size(); ++i) assert(quiet.stereo[i] == (i < 57600 ? 0 : 9));
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); // a failure prints, it opens no window
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    if (argc > 2 && !wcscmp(argv[1], L"crash")) return crash_child(argv[2]);
    struct { const char* name; void (*run)(); } tests[] = {
        {"blocks", blocks_make_the_same_clip}, {"detail", detail_steps_keep_the_player}, {"seats", everybody_gets_a_seat_of_their_own}, {"between", in_between_makes_nothing_up},
        {"order", samples_out_of_order_are_refused},
        {"pictures", old_pictures_are_thinned_first}, {"sound", sound_ring_grows_and_keeps},
        {"queue", full_queue_never_waits}, {"loads", loads_pauses_and_switches}, {"afresh", every_take_begins_afresh},
        {"long take", long_take_becomes_a_row_of_clips}, {"pause", a_long_pause_is_left_out},
        {"ten minutes", ten_minutes_keep_their_sound}, {"slow drive", slow_drive_loses_detail_not_the_take},
        {"full drive", full_drive_ends_cleanly}, {"session", other_session_leaves_nothing},
        {"crash", a_crash_costs_seconds}, {"memory", short_memory_costs_detail_first},
    };
    for (auto& t : tests) {
        std::printf("%s\n", t.name);
        std::fflush(stdout);
        t.run();
    }
    std::puts("ok");
}
