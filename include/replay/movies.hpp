// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace replay::movies {

enum class Kind { movie, png_sequence };
enum class SortOrder { newest, name, longest, largest };

inline constexpr unsigned preview_max_width = 480;
inline constexpr unsigned preview_max_height = 270;
// The picture of the player on the page of finished films.
inline constexpr unsigned player_max_width = 1280;
inline constexpr unsigned player_max_height = 720;

struct Frame {
    unsigned width{};
    unsigned height{};
    std::vector<std::uint8_t> rgba;
};

struct Entry {
    std::filesystem::path path;
    std::string name;
    Kind kind{Kind::movie};
    std::filesystem::file_time_type modified{};
    std::string date_text;
    std::uintmax_t bytes{};
    double duration_seconds{};
    unsigned width{};
    unsigned height{};
    unsigned frame_count{};
    bool playable{};
    std::string unplayable_reason;
};

bool is_movie_extension(const std::filesystem::path& path);
bool decoder_available();

// Scan the export directory for finished movies and PNG sequences.
// Missing directory produces an empty list and returns true.
// Entries are returned newest-first by default.
bool list(const std::filesystem::path& dir, std::vector<Entry>& entries, std::string& error,
          bool probe_media = true, unsigned sequence_fps = 60);

void sort(std::vector<Entry>& entries, SortOrder order);

// Probe duration, dimensions, playability, and an optional scaled RGBA thumbnail.
bool probe(const std::filesystem::path& path, Entry& entry, Frame* thumbnail = nullptr,
           unsigned sequence_fps = 60);

// Delete a finished movie file or PNG sequence directory inside export_dir.
bool remove(const std::filesystem::path& export_dir, const std::filesystem::path& target,
            std::string& error);

// Where films go: Videos\GTA VI of the player. A data root that is not the player's own
// (tests, a second installation) keeps them in its exports folder. An override wins.
std::filesystem::path exports_directory(const std::filesystem::path& data_root);
void set_exports_override(const std::filesystem::path& directory);

// Open the folder of a film with the film selected. Only for a click of the player: the
// Explorer window takes the focus. REPLAY_EDITOR_NO_SHELL=1 leaves every window closed.
bool show_in_folder(const std::filesystem::path& file, std::string& error);

// Open the export folder in Windows Explorer (creates it if absent).
bool open_folder(const std::filesystem::path& dir, std::string& error);

// Lossless RGBA8 PNG encoding and decoding via Windows Imaging Component.
bool write_png(const std::filesystem::path& path, const std::uint8_t* rgba, unsigned width,
               unsigned height, std::string& error);
bool read_png(const std::filesystem::path& path, Frame& out, std::string& error);

// Scale an RGBA8 frame to fit within max_width x max_height preserving aspect ratio.
Frame scale_fit(const Frame& src, unsigned max_width, unsigned max_height);

// Letterboxed 36x20 miniature preview in ImGui ABGR32 layout (R in low byte).
void make_mini_preview(const Frame& src, std::uint32_t* dst, int dst_width, int dst_height);

// Sequential / seekable in-editor preview decoder for finished movies and PNG sequences.
class Player {
public:
    Player();
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    bool open(const std::filesystem::path& path, std::string& error, unsigned sequence_fps = 60);
    void close();
    bool is_open() const;
    const std::filesystem::path& path() const;
    double duration_seconds() const;
    double fps() const;
    unsigned source_width() const;
    unsigned source_height() const;

    // Decode the frame at or just before target_seconds into out (scaled to preview bounds).
    // Returns true if a frame is available (sets frame_changed when out was updated).
    bool read_at(double target_seconds, Frame& out, bool& frame_changed, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace replay::movies
