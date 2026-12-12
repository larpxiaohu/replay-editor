// SPDX-License-Identifier: GPL-3.0-only
#include "replay/projects.hpp"
#include <algorithm>

namespace replay::projects {
namespace {
bool reject(std::string &error, const char *reason) {
    error = reason;
    return false;
}
bool valid_index(const Project &p, std::size_t at, std::string &error) {
    error.clear();
    return at < p.clips.size() || reject(error, "No clip at that index");
}
bool room(const Project &p, std::uint64_t added, std::string &error) {
    if (p.clips.size() >= max_clips)
        return reject(error, "Project clip limit reached");
    const auto total = start_ms(p, p.clips.size());
    return (total <= max_duration_ms && added <= max_duration_ms - total) ||
           reject(error, "Project duration limit reached");
}
} // namespace
std::uint64_t start_ms(const Project &p, std::size_t index) {
    std::uint64_t t = 0;
    for (std::size_t i = 0; i < std::min(index, p.clips.size()); ++i)
        t += p.clips[i].out_ms - p.clips[i].in_ms;
    return t;
}
bool locate(const Project &p, std::uint64_t t, Position &out) {
    for (std::size_t i = 0; i < p.clips.size(); ++i) {
        const auto &c = p.clips[i];
        const auto length = c.out_ms - c.in_ms;
        if (t < length || i + 1 == p.clips.size()) {
            out = {i, c.in_ms + std::min(t, length)};
            return true;
        }
        t -= length;
    }
    return false;
}
SeekIndex::SeekIndex(const Project &project) {
    spans_.reserve(project.clips.size());
    std::uint64_t end = 0;
    for (const auto &clip : project.clips) {
        end += clip.out_ms - clip.in_ms;
        spans_.push_back({end, clip.in_ms});
    }
}

bool SeekIndex::locate(std::uint64_t t, Position &out) const noexcept {
    if (spans_.empty()) return false;
    t = std::min(t, spans_.back().end);
    auto it = std::upper_bound(spans_.begin(), spans_.end(), t,
        [](std::uint64_t value, const Span &span) { return value < span.end; });
    if (it == spans_.end()) --it;
    const auto start = it == spans_.begin() ? 0 : (it - 1)->end;
    out = {static_cast<std::size_t>(it - spans_.begin()), it->source_in + (t - start)};
    return true;
}

bool insert(Project &p, std::size_t at, const std::filesystem::path &leaf, std::uint64_t raw,
            std::string &error) {
    error.clear();
    if (raw < min_trim_ms)
        return reject(error, "Clip is too short");
    if (!room(p, raw, error))
        return false;
    format::ProjectClip c{leaf.u8string(), raw, 0, raw, {}};
    format::Bytes validation;
    if (!format::fits_additional_entry(p, c, error) || !format::encode(Project{"Gallery", {c}}, validation, error))
        return false;
    p.clips.insert(p.clips.begin() + std::min(at, p.clips.size()), std::move(c));
    return true;
}
bool duplicate(Project &p, std::size_t at, std::string &error) {
    if (!valid_index(p, at, error))
        return false;
    const auto &c = p.clips[at];
    if (!room(p, c.out_ms - c.in_ms, error) || !format::fits_additional_entry(p, c, error))
        return false;
    auto copy = c;
    p.clips.insert(p.clips.begin() + at + 1, std::move(copy));
    return true;
}
bool erase(Project &p, std::size_t at, std::string &error) {
    if (!valid_index(p, at, error))
        return false;
    p.clips.erase(p.clips.begin() + at);
    return true;
}
bool move(Project &p, std::size_t from, std::size_t to, std::string &error) {
    if (!valid_index(p, from, error) || !valid_index(p, to, error))
        return false;
    auto begin = p.clips.begin();
    if (from < to)
        std::rotate(begin + from, begin + from + 1, begin + to + 1);
    else if (from > to)
        std::rotate(begin + to, begin + from, begin + from + 1);
    return true;
}
bool trim(Project &p, std::size_t at, std::uint64_t in, std::uint64_t out, std::string &error) {
    if (!valid_index(p, at, error))
        return false;
    auto &c = p.clips[at];
    if (out > c.raw_duration_ms || out <= in || out - in < min_trim_ms)
        return reject(error, "Invalid clip trim");
    const auto others = start_ms(p, p.clips.size()) - (c.out_ms - c.in_ms);
    if (others > max_duration_ms || out - in > max_duration_ms - others)
        return reject(error, "Project duration limit reached");
    c.in_ms = in;
    c.out_ms = out;
    return true;
}
bool split(Project &p, std::size_t at, std::uint64_t cut, std::string &error) {
    if (!valid_index(p, at, error) || !room(p, 0, error))
        return false;
    const auto &c = p.clips[at];
    if (cut <= c.in_ms || cut >= c.out_ms || cut - c.in_ms < min_trim_ms || c.out_ms - cut < min_trim_ms)
        return reject(error, "Both sides of split need two frames");
    if (!format::fits_additional_entry(p, c, error))
        return false;
    auto next = c;
    next.in_ms = cut;
    p.clips.insert(p.clips.begin() + at + 1, std::move(next));
    p.clips[at].out_ms = cut;
    return true;
}
} // namespace replay::projects
