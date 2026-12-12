// SPDX-License-Identifier: GPL-3.0-only
#include "replay/gallery.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <limits>
#include <mutex>
#include <system_error>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace replay::gallery {
namespace fs = std::filesystem;
namespace {
std::mutex publication;
std::atomic<unsigned long long> counter{};
std::wstring suffix() { return std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(counter++); }
bool fail(std::string &error, const std::string &message) {
    error = message;
    return false;
}
bool ext(const fs::path &p, const wchar_t *ending) { return _wcsicmp(p.extension().c_str(), ending) == 0; }
bool regular(const fs::path &path) { return fs::is_regular_file(fs::symlink_status(path)); }
fs::path thumbnail(fs::path clip) { return clip.replace_extension(L".bmp"); }
fs::path favourite_marker(fs::path clip) { return clip += L".favourite"; }
bool supported(const fs::path &p) { return ext(p, L".vclip") || ext(p, L".vproj"); }
bool move(const fs::path &from, const fs::path &to, DWORD flags, std::string &error) {
    if (MoveFileExW(from.c_str(), to.c_str(), flags))
        return true;
    return fail(error, std::system_category().message(GetLastError()));
}
bool relocate(const fs::path &from, const fs::path &to, std::string &error) {
    std::lock_guard<std::mutex> lock(publication);
    if (!supported(from) || !regular(from))
        return fail(error, "Expected a clip or project file");
    std::vector<std::pair<fs::path, fs::path>> sidecars;
    if (ext(from, L".vclip")) {
        for (const auto sidecar : {thumbnail, favourite_marker}) {
            const auto source = sidecar(from), dest = sidecar(to);
            if (fs::exists(fs::symlink_status(dest)))
                return fail(error, "Destination clip metadata already exists");
            if (regular(source))
                sidecars.emplace_back(source, dest);
        }
    }
    size_t moved = 0;
    while (moved < sidecars.size() && move(sidecars[moved].first, sidecars[moved].second, 0, error))
        ++moved;
    if (moved == sidecars.size() && move(from, to, 0, error))
        return true;
    while (moved > 0) {
        const auto &side = sidecars[--moved];
        std::string recovery;
        if (!move(side.second, side.first, 0, recovery))
            error += ". Metadata rollback failed: " + recovery;
    }
    return false;
}
constexpr size_t header = 54, stride = thumb_width * 3, image_bytes = stride * thumb_height;
void put(std::uint8_t *p, std::uint32_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i)
        p[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::array<std::uint8_t, header> bmp_header() {
    std::array<std::uint8_t, header> h{};
    h[0] = 'B';
    h[1] = 'M';
    put(&h[2], header + image_bytes, 4);
    put(&h[10], header, 4);
    put(&h[14], 40, 4);
    put(&h[18], thumb_width, 4);
    put(&h[22], thumb_height, 4);
    put(&h[26], 1, 2);
    put(&h[28], 24, 2);
    put(&h[34], image_bytes, 4);
    return h;
}
} // namespace
bool list(const fs::path &dir, Kind kind, std::vector<Entry> &entries, std::string &error) try {
    std::lock_guard<std::mutex> lock(publication);
    std::vector<Entry> found;
    if (fs::exists(dir))
        for (const auto &item : fs::directory_iterator(dir)) {
            const auto &p = item.path();
            if (!ext(p, kind == Kind::clip ? L".vclip" : L".vproj") || !regular(p))
                continue;
            found.push_back(
                {p, item.last_write_time(), item.file_size(), kind == Kind::clip && regular(thumbnail(p)),
                 kind == Kind::clip && regular(favourite_marker(p))});
        }
    std::sort(found.begin(), found.end(), [](const Entry &a, const Entry &b) {
        if (a.modified != b.modified)
            return a.modified > b.modified;
        return a.file < b.file;
    });
    entries.swap(found);
    error.clear();
    return true;
} catch (const fs::filesystem_error &e) {
    return fail(error, e.what());
}

bool set_favourite(const fs::path &clip, bool enabled, std::string &error) try {
    std::lock_guard<std::mutex> lock(publication);
    if (!ext(clip, L".vclip") || !regular(clip))
        return fail(error, "Expected an existing clip");
    const auto marker = favourite_marker(clip);
    const auto status = fs::symlink_status(marker);
    if (fs::exists(status) && !fs::is_regular_file(status))
        return fail(error, "Invalid favourite marker");
    if (enabled && !fs::exists(status)) {
        HANDLE handle = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return fail(error, std::system_category().message(GetLastError()));
        CloseHandle(handle);
    } else if (!enabled && fs::exists(status)) {
        fs::remove(marker);
    }
    error.clear();
    return true;
} catch (const fs::filesystem_error &e) {
    return fail(error, e.what());
}

bool archive(const fs::path &file, fs::path &folder, std::string &error) try {
    if (!supported(file) || !regular(file))
        return fail(error, "Expected a clip or project file");
    const auto trash = file.parent_path() / L".trash";
    fs::create_directories(trash);
    fs::path target;
    do {
        target = trash / suffix();
    } while (!fs::create_directory(target));
    if (!relocate(file, target / file.filename(), error)) {
        std::error_code ignored;
        fs::remove(target, ignored);
        return false;
    }
    folder = target;
    error.clear();
    return true;
} catch (const fs::filesystem_error &e) {
    return fail(error, e.what());
}

bool restore(const fs::path &folder, const fs::path &original, std::string &error) try {
    if (folder.parent_path() != original.parent_path() / L".trash")
        return fail(error, "Wrong archive directory");
    if (!relocate(folder / original.filename(), original, error))
        return false;
    std::error_code ignored;
    fs::remove(folder, ignored);
    error.clear();
    return true;
} catch (const fs::filesystem_error &e) {
    return fail(error, e.what());
}

bool write_thumbnail(const fs::path &clip, const std::uint8_t *pixels, std::size_t bytes, unsigned w,
                     unsigned h, std::size_t pitch, bool bgra, std::string &error) try {
    const auto row = std::uint64_t(w) * 4;
    if (!pixels || !w || !h || row > pitch || bytes < row || (bytes - row) / pitch < h - 1)
        return fail(error, "Invalid thumbnail source dimensions");
    if (!ext(clip, L".vclip") || !regular(clip))
        return fail(error, "Missing clip");
    const auto fit_w = unsigned(std::max<std::uint64_t>(
        1, std::min<std::uint64_t>(thumb_width, std::uint64_t(w) * thumb_height / h)));
    const auto fit_h = unsigned(std::max<std::uint64_t>(
        1, std::min<std::uint64_t>(thumb_height, std::uint64_t(h) * thumb_width / w)));
    std::vector<std::uint8_t> bgr(image_bytes);
    for (unsigned y = 0; y < fit_h; ++y) {
        const auto *src = pixels + (std::uint64_t(y) * h / fit_h) * pitch;
        auto *dst = bgr.data() + (thumb_height - 1 - (thumb_height - fit_h) / 2 - y) * stride +
                    3 * ((thumb_width - fit_w) / 2);
        for (unsigned x = 0; x < fit_w; ++x) {
            const auto *color = src + (std::uint64_t(x) * w / fit_w) * 4;
            *dst++ = color[bgra ? 0 : 2];
            *dst++ = color[1];
            *dst++ = color[bgra ? 2 : 0];
        }
    }
    const auto dest = thumbnail(clip);
    auto temp = dest;
    temp += L".tmp-" + suffix();
    auto head = bmp_header();
    std::ofstream out(temp, std::ios::binary);
    out.write(reinterpret_cast<const char *>(head.data()), head.size());
    out.write(reinterpret_cast<const char *>(bgr.data()), bgr.size());
    out.close();
    std::lock_guard<std::mutex> lock(publication);
    if (!out)
        error = "Writing thumbnail failed";
    else if (!regular(clip))
        error = "Missing clip";
    else if (move(temp, dest, MOVEFILE_REPLACE_EXISTING, error)) {
        error.clear();
        return true;
    }
    std::error_code ignored;
    fs::remove(temp, ignored);
    return false;
} catch (const fs::filesystem_error &e) {
    return fail(error, e.what());
}

bool read_thumbnail(const fs::path &clip, std::vector<std::uint8_t> &rgba, std::string &error) {
    if (!ext(clip, L".vclip"))
        return fail(error, "Expected a clip path");
    std::ifstream in(thumbnail(clip), std::ios::binary);
    auto head = bmp_header(), actual = head;
    if (!in.read(reinterpret_cast<char *>(actual.data()), actual.size()) || actual != head)
        return fail(error, "Missing or invalid gallery thumbnail");
    std::vector<std::uint8_t> result(thumb_width * thumb_height * 4);
    std::array<std::uint8_t, stride> row{};
    for (unsigned y = thumb_height; y > 0; --y) {
        if (!in.read(reinterpret_cast<char *>(row.data()), row.size()))
            return fail(error, "Truncated thumbnail");
        auto *dst = result.data() + (y - 1) * thumb_width * 4;
        for (unsigned x = 0; x < thumb_width; ++x) {
            *dst++ = row[3 * x + 2];
            *dst++ = row[3 * x + 1];
            *dst++ = row[3 * x];
            *dst++ = 255;
        }
    }
    rgba.swap(result);
    error.clear();
    return true;
}
const ThumbnailCache::Pixels* ThumbnailCache::find(const fs::path &clip) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->clip == clip) {
            entries_.splice(entries_.begin(), entries_, it);
            return &it->pixels;
        }
    }
    return nullptr;
}

bool ThumbnailCache::preload(const fs::path &clip, std::string &error) {
    if (find(clip)) {
        error.clear();
        return true;
    }
    Pixels pixels;
    if (!read_thumbnail(clip, pixels, error)) return false;
    entries_.push_front({clip, std::move(pixels)});
    if (entries_.size() > capacity) entries_.pop_back();
    return true;
}

void ThumbnailCache::invalidate(const fs::path &clip) {
    entries_.remove_if([&](const Cached &entry) { return entry.clip == clip; });
}
} // namespace replay::gallery
