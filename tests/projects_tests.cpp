// SPDX-License-Identifier: GPL-3.0-only
#include "replay/gallery.hpp"
#include "replay/projects.hpp"
#include <chrono>
#include <future>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace replay;
#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr))                                                                                         \
            throw std::runtime_error(#expr);                                                                 \
    } while (false)
int main() try {
    format::Project project{"Session", {}};
    std::string error;
    CHECK(projects::insert(project, 0, "a.vclip", 1000, error));
    CHECK(!projects::insert(project, 0, "CON.vclip", 100, error));
    CHECK(!projects::insert(project, 0, "../a.vclip", 100, error));
    CHECK(projects::insert(project, 1, "b.vclip", 200, error));
    project.clips[0].edits.push_back({1, 1, {4, 5}});
    CHECK(projects::trim(project, 0, 50, 900, error));
    CHECK(!projects::split(project, 0, 70, error));
    CHECK(projects::split(project, 0, 500, error));
    CHECK(project.clips[1].edits[0].payload[1] == 5);
    projects::Position pos{};
    CHECK(projects::locate(project, 450, pos) && pos.index == 1 && pos.clip_ms == 500);
    CHECK(projects::locate(project, 10000, pos) && pos.index == 2 && pos.clip_ms == 200);
    CHECK(projects::duplicate(project, 1, error));
    CHECK(projects::move(project, 3, 0, error) && project.clips[0].file == "b.vclip");
    CHECK(projects::erase(project, 2, error));
    CHECK(projects::start_ms(project, 3) == 1050);
    format::Project large{"Large", {}};
    CHECK(projects::insert(large, 0, "TAKE.VCLIP", 1000, error));
    CHECK(large.clips[0].file == "TAKE.VCLIP");
    large.clips[0].edits.push_back({1, 1, format::Bytes(33u << 20, 42)});
    CHECK(!projects::duplicate(large, 0, error));
    CHECK(!projects::split(large, 0, 500, error));
    CHECK(large.clips.size() == 1 && large.clips[0].out_ms == 1000);
    format::Bytes encoded;
    CHECK(format::encode(large, encoded, error));
    // Measure the ordinary encoding overhead, then fill exactly the v1 limit.
    CHECK(projects::insert(large, 1, "b.vclip", 1000, error));
    CHECK(format::encode(large, encoded, error));
    CHECK(projects::erase(large, 1, error));
    auto& payload = large.clips[0].edits[0].payload;
    payload.resize(payload.size() + (64u << 20) - encoded.size());
    CHECK(!projects::insert(large, 1, "bb.vclip", 1000, error));
    CHECK(projects::insert(large, 1, "b.vclip", 1000, error));
    CHECK(format::encode(large, encoded, error) && encoded.size() == (64u << 20));
    const auto dir =
        fs::current_path() /
        ("gallery-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(dir));
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{dir};
    const auto clip = dir / "a.vclip", saved = dir / "session.vproj";
    CHECK(format::save(clip, format::Clip{1000, {}}, error));
    CHECK(format::save(saved, project, error));
    format::Project loaded;
    CHECK(format::load(saved, loaded, error) && loaded.clips[2].edits[0].payload[0] == 4);
    std::uint8_t pixels[] = {3, 2, 1, 255, 0, 0, 0, 0, 6, 5, 4, 255};
    CHECK(!gallery::write_thumbnail(clip, pixels, 10, 1, 2, 8, true, error));
    CHECK(gallery::write_thumbnail(clip, pixels, sizeof pixels, 1, 2, 8, true, error));
    std::vector<std::uint8_t> rgba;
    CHECK(gallery::read_thumbnail(clip, rgba, error));
    CHECK(rgba[0] == 0 && rgba[240 * 4] == 1 && rgba[(269 * 480 + 240) * 4] == 4);
    std::vector<gallery::Entry> entries;
    CHECK(gallery::list(dir, gallery::Kind::clip, entries, error) && entries.size() == 1 &&
          entries[0].has_thumbnail);
    CHECK(gallery::list(dir, gallery::Kind::project, entries, error) && entries.size() == 1 &&
          entries[0].file == saved);
    gallery::ThumbnailCache cache;
    CHECK(cache.preload(clip, error) && *cache.find(clip) == rgba);
    std::vector<fs::path> cached;
    for (std::size_t i = 1; i <= gallery::ThumbnailCache::capacity; ++i) {
        const auto extra = dir / (std::to_string(i) + ".vclip");
        fs::copy_file(dir / "a.bmp", fs::path(extra).replace_extension(".bmp"));
        if (i == gallery::ThumbnailCache::capacity) CHECK(cache.find(clip));
        CHECK(cache.preload(extra, error));
        cached.push_back(extra);
    }
    CHECK(!cache.find(cached.front()) && cache.find(clip));
    CHECK(!cache.preload(dir / "missing.vclip", error) && cache.find(cached.back()));
    cache.invalidate(clip);
    CHECK(!cache.find(clip));
    cache.clear();
    CHECK(!cache.find(cached.back()));
    CHECK(!gallery::set_favourite(saved, true, error));
    CHECK(gallery::set_favourite(clip, true, error));
    CHECK(gallery::set_favourite(clip, true, error));
    CHECK(gallery::list(dir, gallery::Kind::clip, entries, error) && entries.at(0).favourite);
    fs::path archived;
    CHECK(gallery::archive(clip, archived, error));
    CHECK(!fs::exists(clip) && !fs::exists(dir / "a.bmp"));
    std::ofstream(clip) << "replacement";
    CHECK(!gallery::restore(archived, clip, error) && fs::exists(archived / "a.bmp"));
    CHECK(fs::exists(archived / "a.vclip.favourite") && !fs::exists(dir / "a.vclip.favourite"));
    fs::remove(clip);
    CHECK(gallery::restore(archived, clip, error) && gallery::read_thumbnail(clip, rgba, error));
    CHECK(gallery::list(dir, gallery::Kind::clip, entries, error) && entries.at(0).favourite);
    CHECK(gallery::set_favourite(clip, false, error));
    CHECK(gallery::set_favourite(clip, false, error));
    CHECK(gallery::list(dir, gallery::Kind::clip, entries, error) && !entries.at(0).favourite);
    for (int pass = 0; pass < 16; ++pass) {
        fs::remove(dir / "a.bmp");
        std::promise<void> start;
        auto ready = start.get_future();
        auto writing = std::async(std::launch::async, [&] {
            std::string write_error;
            ready.wait();
            return gallery::write_thumbnail(clip, pixels, sizeof pixels, 1, 2, 8, true, write_error);
        });
        start.set_value();
        CHECK(gallery::archive(clip, archived, error));
        const bool published = writing.get();
        CHECK(!fs::exists(dir / "a.bmp"));
        CHECK(fs::exists(archived / "a.bmp") == published);
        CHECK(gallery::restore(archived, clip, error));
    }
    std::cout << "gallery and project tests passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
