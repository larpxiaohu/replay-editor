// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <filesystem>
#include <list>
#include <string>
#include <vector>

namespace replay::gallery {
enum class Kind { clip, project };
struct Entry {
    std::filesystem::path file;
    std::filesystem::file_time_type modified;
    std::uintmax_t bytes;
    bool has_thumbnail;
    bool favourite{};
};

// Pass the configured clip or project directory. Results are newest first.
// A missing directory is an empty gallery. On other errors the old list survives.
bool list(const std::filesystem::path &dir, Kind kind, std::vector<Entry> &entries, std::string &error);

bool set_favourite(const std::filesystem::path &clip, bool enabled, std::string &error);

// Archive without replacing files. Pass the returned folder to restore.
// Project references continue to use the original filename after restoration.
bool archive(const std::filesystem::path &file, std::filesystem::path &folder, std::string &error);
bool restore(const std::filesystem::path &folder, const std::filesystem::path &original, std::string &error);

constexpr unsigned thumb_width = 480, thumb_height = 270;
// CPU readback: top-down SDR RGBA8/BGRA8, pitch in bytes. Fits with letterboxing.
bool write_thumbnail(const std::filesystem::path &clip, const std::uint8_t *pixels, std::size_t bytes,
                     unsigned width, unsigned height, std::size_t pitch, bool bgra, std::string &error);
bool read_thumbnail(const std::filesystem::path &clip, std::vector<std::uint8_t> &rgba, std::string &error);
// Single-owner CPU thumbnail cache. Preload outside draw, then use find() while
// scrubbing. Invalidate on sidecar replacement, removal or gallery refresh.
// Borrowed pixels survive until their entry is evicted or invalidated.
class ThumbnailCache {
public:
    static constexpr std::size_t capacity = 16; // 7.91 MiB of resident RGBA8
    using Pixels = std::vector<std::uint8_t>;
    const Pixels* find(const std::filesystem::path &clip);
    bool preload(const std::filesystem::path &clip, std::string &error);
    void invalidate(const std::filesystem::path &clip);
    void clear() noexcept { entries_.clear(); }
private:
    struct Cached { std::filesystem::path clip; Pixels pixels; };
    std::list<Cached> entries_; // MRU first
};
} // namespace replay::gallery
