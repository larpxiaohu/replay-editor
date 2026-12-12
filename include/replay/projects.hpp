// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/clip_format.hpp"
#include <cstddef>

namespace replay::projects {
using format::Project;
struct Position {
    std::size_t index;
    std::uint64_t clip_ms;
};
constexpr std::size_t max_clips = 512;
constexpr std::uint64_t min_trim_ms = 66, max_duration_ms = 30 * 60 * 1000;

// Editing and navigation take a valid, loaded project. Edits preserve opaque
// tracks verbatim. Their timestamps are in the source clip's time domain.
std::uint64_t start_ms(const Project &, std::size_t index); // clips.size() gives total
bool locate(const Project &, std::uint64_t project_ms, Position &out);
// Immutable snapshot of a valid project. Rebuild after edits to its sequence or trims.
class SeekIndex {
public:
    explicit SeekIndex(const Project &project);
    bool locate(std::uint64_t project_ms, Position &out) const noexcept;
private:
    struct Span { std::uint64_t end, source_in; };
    std::vector<Span> spans_;
};

bool insert(Project &, std::size_t at, const std::filesystem::path &leaf, std::uint64_t raw_ms,
            std::string &error);
bool duplicate(Project &, std::size_t at, std::string &error);
bool erase(Project &, std::size_t at, std::string &error);
bool move(Project &, std::size_t from, std::size_t to, std::string &error);
bool trim(Project &, std::size_t at, std::uint64_t in_ms, std::uint64_t out_ms, std::string &error);
bool split(Project &, std::size_t at, std::uint64_t clip_ms, std::string &error);
} // namespace replay::projects
