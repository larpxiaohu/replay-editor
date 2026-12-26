// SPDX-License-Identifier: GPL-3.0-only
#include "take.hpp"
#include "replay/fault_guard.hpp"
#include "replay/gallery.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace replay::take {
namespace {
constexpr auto wave_tag = format::fourcc('W','A','V','E');
constexpr auto snap_tag = format::fourcc('S','N','A','P');
constexpr auto record_magic = format::fourcc('V','T','K','1');
enum Kind : std::uint32_t { scene = 1, snap, picture_frame, picture_hold, pcm, commit };

// Journal record header, followed by `bytes` of payload. a and b are absolute times
// (pcm: first frame and frame count). The check covers the header and the payload.
struct Record {
    std::uint32_t magic, kind;
    std::uint64_t a, b, bytes, check;
};
static_assert(sizeof(Record) == 40);
static_assert(sizeof(format::AssetEntry) == 32 && sizeof(tracks::BoneLayout) == 24);

// Takes whole words, since the journal carries megabytes a second. The result does
// not depend on how the bytes were cut into pieces.
class Check {
    std::uint64_t value_ = 14695981039346656037ull, word_ = 0;
    unsigned filled_ = 0;
    void mix(std::uint64_t word) {
        value_ = (value_ ^ word) * 1099511628211ull;
        value_ ^= value_ >> 29;
    }
public:
    void add(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        while (size) {
            if (!filled_ && size >= 8) {
                std::uint64_t word;
                std::memcpy(&word, p, 8);
                mix(word);
                p += 8;
                size -= 8;
                continue;
            }
            word_ |= std::uint64_t(*p++) << (8 * filled_);
            --size;
            if (++filled_ == 8) { mix(word_); word_ = 0; filled_ = 0; }
        }
    }
    std::uint64_t value() {
        if (filled_) mix(word_ ^ (std::uint64_t(filled_) << 56));
        return value_;
    }
};
struct Piece { const void* data; std::size_t size; };

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE value) : h(value) {}
    Handle(Handle&& o) noexcept : h(std::exchange(o.h, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& o) noexcept { close(); h = std::exchange(o.h, INVALID_HANDLE_VALUE); return *this; }
    ~Handle() { close(); }
    void close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};

class JournalFile {
    Handle file_;
    format::Bytes buffer_;
    std::uint64_t written_ = 0;
public:
    fs::path path;
    bool create(const fs::path& p) {
        path = p;
        buffer_.reserve(1u << 20);
        // Others may read. Nobody may take it over while this game lives.
        file_ = Handle(CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
        return bool(file_);
    }
    std::uint64_t size() const { return written_ + buffer_.size(); }
    bool flush() {
        std::size_t at = 0;
        while (at < buffer_.size()) {
            DWORD n = 0;
            if (!WriteFile(file_.h, buffer_.data() + at, DWORD(buffer_.size() - at), &n, nullptr) || !n) return false;
            at += n;
            written_ += n;
        }
        buffer_.clear();
        return true;
    }
    bool settle() { return flush() && FlushFileBuffers(file_.h) != FALSE; }
    void close() { file_.close(); }
    bool put(Kind kind, std::uint64_t a, std::uint64_t b, std::initializer_list<Piece> pieces) {
        Record r{record_magic, kind, a, b, 0, 0};
        for (const auto& p : pieces) r.bytes += p.size;
        Check check;
        check.add(&r, offsetof(Record, check));
        for (const auto& p : pieces) check.add(p.data, p.size);
        r.check = check.value();
        const auto add = [&](const void* data, std::size_t size) {
            const auto* p = static_cast<const std::uint8_t*>(data);
            while (size) {
                const auto n = std::min<std::size_t>(size, (1u << 20) - buffer_.size());
                buffer_.insert(buffer_.end(), p, p + n);
                p += n;
                size -= n;
                if (buffer_.size() == 1u << 20 && !flush()) return false;
            }
            return true;
        };
        if (!add(&r, sizeof(r))) return false;
        for (const auto& p : pieces) if (!add(p.data, p.size)) return false;
        return true;
    }
};

// A finished journal, read through a mapping so that a long take needs no memory.
class MappedFile {
    Handle file_;
    HANDLE mapping_{};
public:
    fs::path path;
    const std::uint8_t* data{};
    std::uint64_t size{};
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    ~MappedFile() { release(); }
    void release() {
        if (data) UnmapViewOfFile(data);
        if (mapping_) CloseHandle(mapping_);
        data = nullptr;
        mapping_ = nullptr;
        file_.close();
    }
    bool open(const fs::path& p) {
        path = p;
        file_ = Handle(CreateFileW(p.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
        LARGE_INTEGER n{};
        if (!file_ || !GetFileSizeEx(file_.h, &n)) return false;
        size = std::uint64_t(n.QuadPart);
        if (!size) return true;
        mapping_ = CreateFileMappingW(file_.h, nullptr, PAGE_READONLY, 0, 0, nullptr);
        data = mapping_ ? static_cast<const std::uint8_t*>(MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0)) : nullptr;
        return data != nullptr;
    }
    void remove() {
        release();
        DeleteFileW(path.c_str());
    }
};

struct PictureInfo { std::uint32_t width, height, flags; }; // flags: 1 h264, 2 hdr
struct SceneHead { std::uint64_t generation; std::uint32_t world, frames, assets, layouts, times, unused; };
struct SnapHead { std::uint32_t world, frames; };

struct IndexedPicture { std::uint64_t time, last; PictureInfo info; const std::uint8_t* data; std::size_t bytes; std::size_t file; };
struct IndexedBlock { tracks::HistoryBlock block; const std::uint8_t* snap{}; std::size_t snap_bytes{}; std::size_t file; };
struct IndexedSound { SoundPiece piece; std::size_t file; };
struct Index {
    std::vector<std::unique_ptr<MappedFile>> files;
    std::vector<IndexedBlock> blocks;
    std::vector<IndexedPicture> pictures;
    std::vector<IndexedSound> sound;
    std::uint64_t begin = UINT64_MAX, end = 0;
    std::uint64_t done = 0; // clips up to here exist already
};

// Only what stands before a commit record counts; anything after the last one was
// being written when the game went away.
void index_file(Index& index, std::size_t number) {
    const auto& file = *index.files[number];
    std::vector<IndexedBlock> blocks;
    std::vector<IndexedPicture> pictures;
    std::vector<IndexedSound> sound;
    std::uint64_t hold = 0;
    bool held = false;
    for (std::uint64_t at = 0; file.size - at >= sizeof(Record);) {
        Record r;
        std::memcpy(&r, file.data + at, sizeof(r));
        const auto* body = file.data + at + sizeof(r);
        if (r.magic != record_magic || r.bytes > file.size - at - sizeof(r)) break;
        Check check;
        check.add(&r, offsetof(Record, check));
        check.add(body, std::size_t(r.bytes));
        if (check.value() != r.check) break;
        at += sizeof(r) + r.bytes;
        const auto bytes = std::size_t(r.bytes);
        switch (r.kind) {
        case scene: {
            SceneHead h;
            if (bytes < sizeof(h)) return;
            std::memcpy(&h, body, sizeof(h));
            const std::size_t fixed = sizeof(h) + std::size_t(h.assets) * sizeof(format::AssetEntry) +
                std::size_t(h.layouts) * sizeof(tracks::BoneLayout) + (std::size_t(h.times) * 4 + 7) / 8 * 8;
            if (h.assets > 65536 || h.layouts > 65536 || h.times > 65536 || fixed >= bytes) return;
            IndexedBlock b;
            auto& s = b.block.scene;
            s.generation = h.generation;
            s.frames = b.block.frames = h.frames;
            b.block.world = h.world;
            s.first_us = b.block.first_us = r.a;
            s.last_us = b.block.last_us = r.b;
            const auto* p = body + sizeof(h);
            auto take = [&](auto& list, std::size_t n) {
                list.resize(n);
                if (n) std::memcpy(list.data(), p, n * sizeof(list[0]));
                p += n * sizeof(list[0]);
            };
            take(s.assets, h.assets);
            take(s.layouts, h.layouts);
            take(s.time_offsets, h.times);
            s.mapped = body + fixed;
            s.mapped_bytes = bytes - fixed;
            b.file = number;
            blocks.push_back(std::move(b));
            break;
        }
        case snap: {
            SnapHead h;
            if (bytes < sizeof(h)) return;
            std::memcpy(&h, body, sizeof(h));
            IndexedBlock b;
            b.block.world = h.world;
            b.block.frames = h.frames;
            b.block.first_us = r.a;
            b.block.last_us = r.b;
            b.snap = body + sizeof(h);
            b.snap_bytes = bytes - sizeof(h);
            b.file = number;
            blocks.push_back(std::move(b));
            break;
        }
        case picture_frame: {
            PictureInfo info;
            if (bytes < 16) return;
            std::memcpy(&info, body, sizeof(info));
            std::uint32_t size;
            std::memcpy(&size, body + 12, 4);
            if (size > bytes - 16) return;
            pictures.push_back({r.a, r.b, info, body + 16, size, number});
            break;
        }
        case picture_hold:
            if (!pictures.empty()) pictures.back().last = std::max(pictures.back().last, r.b);
            else { hold = r.b; held = true; }
            break;
        case pcm:
            if (bytes != r.b * 4) return;
            sound.push_back({{r.a, reinterpret_cast<const std::int16_t*>(body), r.b}, number});
            break;
        case commit:
            if (held && !index.pictures.empty()) index.pictures.back().last = std::max(index.pictures.back().last, hold);
            held = false;
            index.begin = std::min(index.begin, r.a);
            index.end = std::max(index.end, r.b);
            std::move(blocks.begin(), blocks.end(), std::back_inserter(index.blocks));
            index.pictures.insert(index.pictures.end(), pictures.begin(), pictures.end());
            index.sound.insert(index.sound.end(), sound.begin(), sound.end());
            blocks.clear();
            pictures.clear();
            sound.clear();
            break;

        default: break;
        }
    }
}

std::uint64_t now_stamp() { return std::uint64_t(std::chrono::system_clock::now().time_since_epoch().count()); }

struct Made { fs::path path; std::uint64_t ms; };
// One row in the project list plays and exports the whole take. Projects end at 30 minutes.
void write_projects(const std::vector<Made>& clips, const fs::path& directory) {
    if (directory.empty() || clips.size() < 2) return;
    std::error_code ec;
    fs::create_directories(directory, ec);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char name[64];
    snprintf(name, sizeof(name), "Take %04u-%02u-%02u %02u.%02u.%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    for (std::size_t at = 0, number = 1; at < clips.size(); ++number) {
        format::Project project;
        project.name = number > 1 ? std::string(name) + " - " + std::to_string(number) : name;
        for (std::uint64_t total = 0; at < clips.size() && project.clips.size() < 512; ++at) {
            const auto ms = std::min<std::uint64_t>(clips[at].ms, 1800000);
            if (total + ms > 1800000) break;
            total += ms;
            project.clips.push_back({clips[at].path.filename().u8string(), clips[at].ms, 0, ms, {}});
        }
        std::string ignored;
        format::create_project(directory / fs::u8path(project.name + format::project_extension), project, ignored);
    }
}

// Cut a finished journal into clips. Returns the number made; false in ok leaves the journals.
unsigned make_clips(Index& index, const fs::path& directory, const Limits& limits, const Report& report,
                    const char* good, const std::atomic<bool>* cancel, bool& ok) {
    ok = true;
    if (index.begin >= index.end) return 0;
    auto by_time = [](const auto& a, const auto& b) { return a.time < b.time; };
    std::stable_sort(index.pictures.begin(), index.pictures.end(), by_time);
    unsigned made = 0;
    std::vector<Made> clips;
    auto from = std::max(index.begin, index.done);
    std::size_t first_block = 0, first_picture = 0, first_sound = 0;
    while (from < index.end) {
        if (cancel && cancel->load()) { ok = false; return made; }
        while (first_block < index.blocks.size() && index.blocks[first_block].block.first_us < from) ++first_block;
        while (first_picture + 1 < index.pictures.size() && index.pictures[first_picture + 1].time <= from) ++first_picture;
        // Walk forward until the part is long or large enough, or the picture size
        // changes. Parts begin with a scene block, which starts with a complete sample.
        // A long pause (menu, desktop) is left out: the part ends before it, the next begins after it.
        constexpr std::uint64_t pause_us = 10000000;
        std::uint64_t to = index.end, bytes = 0, seen = 0, resume = 0;
        std::size_t block = first_block, pic = first_picture;
        bool cut = false;
        const auto* shape = first_picture < index.pictures.size() ? &index.pictures[first_picture].info : nullptr;
        auto advance = [&](std::uint64_t limit) {
            for (; pic < index.pictures.size() && index.pictures[pic].time < limit; ++pic) {
                const auto& p = index.pictures[pic];
                if (std::memcmp(&p.info, shape, sizeof(*shape)) && p.time > from) {
                    to = p.time;
                    cut = true;
                    return;
                }
                bytes += p.bytes;
            }
        };
        const bool has_blocks = first_block < index.blocks.size();
        if (has_blocks) {
            for (; block < index.blocks.size() && !cut; ++block) {
                const auto& b = index.blocks[block].block;
                if (seen && b.first_us > seen + pause_us) {
                    to = seen + 1; // the last sample still belongs to it
                    resume = b.first_us;
                    cut = true;
                    break;
                }
                advance(b.first_us);
                if (cut) break;
                // Sources without a scene go by the picture clock and know no pause.
                if (b.is_scene()) seen = b.last_us;
                const auto length = b.first_us - std::min(b.first_us, from);
                const auto total = bytes + length * 192 / 1000;
                // No crumbs: a short rest stays with the part before it.
                const bool crumb = index.end - b.first_us < limits.part_us / 4 && total < limits.part_bytes / 4 * 5;
                if (b.first_us > from && !crumb && (length >= limits.part_us || total >= limits.part_bytes)) {
                    to = b.first_us;
                    cut = true;
                    break;
                }
                bytes += b.scene.size() + index.blocks[block].snap_bytes;
            }
            if (!cut && seen && index.end > seen + pause_us) {
                to = seen + 1;
                resume = index.end;
                cut = true;
            }
            if (!cut) advance(index.end);
        } else {
            for (auto t = from; t < index.end && !cut; t += 1000000) {
                advance(t);
                if (!cut && t > from && (t - from >= limits.part_us || bytes >= limits.part_bytes)) { to = t; cut = true; }
            }
            if (!cut) advance(index.end);
        }

        Part part;
        part.origin_us = from;
        part.end_us = to;
        std::vector<tracks::HistoryBlock> snaps; // SNAP bytes are small and rare
        snaps.reserve(index.blocks.size() - std::min(first_block, index.blocks.size()));
        for (std::size_t i = first_block; i < index.blocks.size() && index.blocks[i].block.first_us < to; ++i) {
            const auto& b = index.blocks[i];
            if (b.snap) {
                snaps.push_back(b.block);
                snaps.back().snap.assign(b.snap, b.snap + b.snap_bytes);
                part.blocks.push_back(&snaps.back());
            } else part.blocks.push_back(&b.block);
        }
        if (shape) {
            part.pictures.width = shape->width;
            part.pictures.height = shape->height;
            part.pictures.h264 = shape->flags & 1;
            part.pictures.hdr = shape->flags & 2;
            for (std::size_t i = first_picture; i < index.pictures.size() && index.pictures[i].time < to; ++i) {
                const auto& p = index.pictures[i];
                if (p.last <= from || std::memcmp(&p.info, shape, sizeof(*shape))) continue;
                const auto start = std::max(p.time, from) - from;
                if (!part.pictures.pieces.empty() && start <= part.pictures.pieces.back().time) continue;
                part.pictures.pieces.push_back({start, std::min(p.last, to) - from, p.data, p.bytes});
            }
        }
        while (first_sound < index.sound.size() &&
               index.sound[first_sound].piece.start + index.sound[first_sound].piece.frames <= sound_frame(from)) ++first_sound;
        for (auto i = first_sound; i < index.sound.size() && index.sound[i].piece.start < sound_frame(to); ++i)
            part.sound.push_back(index.sound[i].piece);

        std::string error;
        const auto path = new_clip_path(directory);
        if (path.empty() || !save_part(path, part, error)) {
            report("Clip save failed. " + (error.empty() ? std::string("Folder not writable.") : error), {});
            ok = false;
            return made;
        }
        // A handful of pictures is enough to find one worth showing.
        const auto& pieces = part.pictures.pieces;
        if (!pieces.empty()) {
            std::vector<picture::PictureFrame> frames;
            const std::size_t count = std::min<std::size_t>(pieces.size(), 6);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& p = pieces[(i * pieces.size() + pieces.size() / 3) / count % pieces.size()];
                frames.push_back({p.time, std::make_shared<const std::vector<std::uint8_t>>(p.data, p.data + p.bytes)});
            }
            std::sort(frames.begin(), frames.end(), by_time);
            write_thumbnail(path, picture::Clip::assemble(part.pictures.width, part.pictures.height, part.pictures.h264,
                                                          part.pictures.hdr, to - from, std::move(frames)));
        }
        ++made;
        clips.push_back({path, part.duration_ms});
        report(good, path);
        to = std::max(to, resume);
        from = to;
        index.done = to;
        // Files whose whole content is in clips now make room for the next one.
        std::vector<bool> needed(index.files.size(), false);
        for (const auto& b : index.blocks) if (b.block.first_us >= to) needed[b.file] = true;
        for (const auto& p : index.pictures) if (p.last > to) needed[p.file] = true;
        for (const auto& s : index.sound) if (s.piece.start + s.piece.frames > sound_frame(to)) needed[s.file] = true;
        bool marked = false;
        for (std::size_t i = index.files.size(); i-- > 0;) {
            if (needed[i] && !marked && to < index.end) {
                // Note in the last file still needed how far the clips go, in case this stops here.
                marked = true;
                Handle h(CreateFileW((index.files[i]->path.wstring() + L".done").c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                DWORD n = 0;
                if (h) WriteFile(h.h, &to, sizeof(to), &n, nullptr);
            }
            if (!needed[i] && index.files[i]->data) index.files[i]->remove();
        }
    }
    write_projects(clips, limits.projects);
    return made;
}

fs::path journal_path(const fs::path& directory, std::uint64_t stamp, unsigned number) {
    wchar_t tail[32];
    swprintf_s(tail, L"-%04u.vtake", number);
    return directory / (L"Take-" + std::to_wstring(stamp) + L"-" + std::to_wstring(GetCurrentProcessId()) + tail);
}
void discard(const std::vector<fs::path>& files) {
    for (const auto& f : files) {
        DeleteFileW(f.c_str());
        DeleteFileW((f.wstring() + L".done").c_str());
    }
}
bool load_index(Index& index, const std::vector<fs::path>& files, unsigned patience) {
    for (const auto& f : files) {
        auto file = std::make_unique<MappedFile>();
        // A virus scanner may hold a file that was just closed.
        for (unsigned tries = 0; !file->open(f); ++tries) {
            if (tries >= patience) return false;
            file->release();
            Sleep(250);
        }
        index.files.push_back(std::move(file));
        if (index.files.back()->size) index_file(index, index.files.size() - 1);
        Handle h(CreateFileW((f.wstring() + L".done").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        std::uint64_t to = 0;
        DWORD n = 0;
        if (h && ReadFile(h.h, &to, sizeof(to), &n, nullptr) && n == sizeof(to)) index.done = std::max(index.done, to);
    }
    return true;
}
} // namespace

std::uint64_t sound_frame(std::uint64_t us) {
    return us / 1000000 * audio::rate + (us % 1000000 * audio::rate + 500000) / 1000000;
}

fs::path new_clip_path(const fs::path& directory) {
    static std::atomic<std::uint64_t> sequence{0};
    std::error_code ec;
    fs::create_directories(directory, ec);
    for (int i = 0; i < 100; ++i) {
        const auto path = directory / (L"Clip-" + std::to_wstring(now_stamp()) + L"-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(sequence++) + L".vclip");
        if (!fs::exists(path, ec)) return ec ? fs::path{} : path;
    }
    return {};
}

void write_thumbnail(const fs::path& clip, const picture::Clip& pictures) {
    std::vector<std::uint8_t> rgba;
    unsigned w = 0, h = 0;
    std::string ignored;
    if (pictures.frames() && pictures.select_thumbnail(rgba, w, h))
        gallery::write_thumbnail(clip, rgba.data(), rgba.size(), w, h, std::size_t(w) * 4, false, ignored);
}

bool save_part(const fs::path& destination, Part& part, std::string& error) try {
    if (part.end_us < part.origin_us) { error = "Nothing recorded."; return false; }
    const auto span = part.end_us - part.origin_us;
    std::vector<format::StreamTrack> tracks;
    std::vector<format::AssetEntry> assets;
    std::size_t used = 4096;

    std::vector<const tracks::SceneBlock*> scenes;
    std::vector<const tracks::HistoryBlock*> snaps;
    for (const auto* b : part.blocks) {
        if (b->is_scene()) scenes.push_back(&b->scene);
        else snaps.push_back(b);
    }
    std::uint64_t last = 0;
    if (!scenes.empty()) {
        auto head = std::make_shared<format::Bytes>();
        if (!tracks::scene_track_head(scenes, part.origin_us, *head, assets)) {
            error = "Scene could not be put together.";
            return false;
        }
        std::uint64_t bytes = head->size();
        for (const auto* s : scenes) bytes += s->size();
        const auto origin = part.origin_us;
        tracks.push_back({tracks::scene_track_tag, tracks::scene_track_version, bytes,
            [head, scenes, origin](const format::StreamTrack::Sink& sink) {
                if (!sink(head->data(), head->size())) return false;
                format::Bytes block;
                for (const auto* s : scenes) {
                    tracks::rebase_scene_block(*s, origin, block);
                    if (!sink(block.data(), block.size())) return false;
                }
                return true;
            }});
        used += std::size_t(bytes) + assets.size() * 28;
        last = scenes.back()->last_us;
    } else if (!snaps.empty()) {
        auto payload = std::make_shared<format::Bytes>();
        for (const auto* b : snaps) {
            const auto from = payload->size();
            payload->insert(payload->end(), b->snap.begin(), b->snap.end());
            for (std::size_t at = from; payload->size() - at >= 12;) {
                std::uint64_t t;
                std::uint32_t size;
                std::memcpy(&t, payload->data() + at, 8);
                std::memcpy(&size, payload->data() + at + 8, 4);
                t = t > part.origin_us ? t - part.origin_us : 0;
                std::memcpy(payload->data() + at, &t, 8);
                if (size > payload->size() - at - 12) break;
                at += 12 + size;
            }
        }
        const auto bytes = payload->size();
        tracks.push_back({snap_tag, 1, bytes, [payload](const format::StreamTrack::Sink& sink) {
            return sink(payload->data(), payload->size());
        }});
        used += bytes;
        last = snaps.back()->last_us;
    }

    const auto begin = sound_frame(part.origin_us), end = sound_frame(part.end_us);
    const bool heard = span <= std::uint64_t(audio::max_clip_seconds) * 1000000 && std::any_of(part.sound.begin(), part.sound.end(),
        [&](const SoundPiece& s) { return s.start < end && s.start + s.frames > begin; });
    const std::uint64_t pcm_bytes = heard ? (end - begin) * 4 : 0;
    if (pcm_bytes) used += std::size_t(pcm_bytes) + 58;

    part.pictures.duration = span;
    if (used < part.max_bytes && part.pictures.plan(part.max_bytes - used)) {
        const auto* pictures = &part.pictures;
        tracks.push_back({picture::Clip::tag, pictures->version, pictures->bytes,
            [pictures](const format::StreamTrack::Sink& sink) { return pictures->write(sink); }});
    }
    if (pcm_bytes) {
        const auto* sound = &part.sound;
        tracks.push_back({wave_tag, 1, pcm_bytes + 44, [=](const format::StreamTrack::Sink& sink) {
            const auto head = audio::Clip::wave_header(std::uint32_t(pcm_bytes));
            if (!sink(head.data(), head.size())) return false;
            static constexpr std::uint8_t silence[4096]{};
            auto quiet = [&](std::uint64_t frames) {
                for (auto n = frames * 4; n;) {
                    const auto piece = std::min<std::uint64_t>(n, sizeof(silence));
                    if (!sink(silence, std::size_t(piece))) return false;
                    n -= piece;
                }
                return true;
            };
            auto at = begin;
            for (const auto& s : *sound) {
                const auto from = std::max(s.start, at), to = std::min(s.start + s.frames, end);
                if (from >= to) continue;
                if (!quiet(from - at) ||
                    !sink(reinterpret_cast<const std::uint8_t*>(s.stereo + (from - s.start) * 2), std::size_t((to - from) * 4)))
                    return false;
                at = to;
            }
            return quiet(end - at);
        }});
    }
    if (tracks.empty()) { error = "No recorded frames."; return false; }
    const auto length = std::max(span, last > part.origin_us ? last - part.origin_us : 0);
    part.duration_ms = std::max<std::uint64_t>(1, (length + 999) / 1000);
    return format::save_stream(destination, part.duration_ms, tracks, assets, error);
} catch (const std::exception& e) {
    error = e.what();
    return false;
}

Take::Take(fs::path directory, Sources sources, Limits limits, Report report)
    : directory_(std::move(directory)), sources_(std::move(sources)), limits_(limits), report_(std::move(report)),
      wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    if (!wake_) throw std::runtime_error("Create take event");
    try { thread_ = std::thread([this] { run(); }); }
    catch (...) { CloseHandle(wake_); throw; }
}
Take::~Take() {
    if (end_.load() == UINT64_MAX) abandon();
    if (thread_.joinable()) thread_.join();
    CloseHandle(wake_);
}
void Take::start(std::uint64_t origin) noexcept { origin_.store(origin); }
void Take::stop(std::uint64_t end) noexcept { end_.store(end); SetEvent(wake_); }
void Take::abandon() noexcept { abandon_.store(true); end_.store(0); SetEvent(wake_); }

void Take::run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"Replay take writer");
    {
        Background quiet;
        struct Call { Take* self; std::string error; } call{this, {}};
        // A fault in here costs this take, not the editor.
        if (!safety::invoke_seh([](void* p) {
                auto& c = *static_cast<Call*>(p);
                try { c.self->work(); }
                catch (const std::exception& e) { c.error = e.what(); }
            }, &call)) call.error = "Unexpected fault.";
        if (!call.error.empty()) {
            trouble_.store(true);
            try { report_("Clip save failed. " + call.error, {}); } catch (...) {}
        }
    }
    finished_.store(true);
}

void Take::work() {
    std::error_code ec;
    fs::create_directories(directory_, ec);
    const auto stamp = now_stamp();
    std::vector<fs::path> files;
    std::unique_ptr<JournalFile> file;
    std::string trouble;
    std::uint64_t from = 0, block_from = 0;
    const void* last_picture = nullptr;
    std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> keep; // so the address above stays unique
    const auto session = sources_.epoch ? sources_.epoch() : 0;

    auto next_file = [&] {
        if (file) {
            if (!file->settle()) return false;
            file->close();
        }
        file = std::make_unique<JournalFile>();
        const auto path = journal_path(directory_, stamp, unsigned(files.size()));
        if (!file->create(path)) return false;
        files.push_back(path);
        return true;
    };
    auto segment = [&](std::uint64_t to, bool final) {
        tracks::HistoryWindow blocks;
        picture::Clip pictures;
        audio::Clip sound;
        {
            Normal quick; // the rings' locks are shared with threads the game waits for
            if (final && sources_.scene) sources_.scene->flush(2000);
            if (sources_.scene) blocks = sources_.scene->since(block_from ? block_from : origin_.load() - 1);
            if (sources_.pictures) {
                sources_.pictures->wait_submitted(session, final ? 3000 : 500);
                pictures = sources_.pictures->snapshot(from, to);
            }
            if (sources_.sound && to > from) sound = sources_.sound->snapshot(from * 1000, to * 1000, true);
        }
        // The rings answer with nothing when the session changed.
        if (sources_.epoch && sources_.epoch() != session) { abandon_.store(true); return true; }
        if (limits_.before_write) limits_.before_write();
        bool ok = true;
        for (const auto& b : blocks) {
            if (final && b->first_us > to) break;
            if (b->is_scene()) {
                const auto& s = b->scene;
                const SceneHead h{s.generation, b->world, s.frames, std::uint32_t(s.assets.size()),
                                  std::uint32_t(s.layouts.size()), std::uint32_t(s.time_offsets.size()), 0};
                std::vector<std::uint32_t> times = s.time_offsets;
                if (times.size() % 2) times.push_back(0);
                ok = ok && file->put(scene, b->first_us, b->last_us, {{&h, sizeof(h)},
                    {s.assets.data(), s.assets.size() * sizeof(format::AssetEntry)},
                    {s.layouts.data(), s.layouts.size() * sizeof(tracks::BoneLayout)},
                    {times.data(), times.size() * 4}, {s.data.data(), s.data.size()}});
            } else {
                const SnapHead h{b->world, b->frames};
                ok = ok && file->put(snap, b->first_us, b->last_us, {{&h, sizeof(h)}, {b->snap.data(), b->snap.size()}});
            }
            block_from = b->first_us;
        }
        const std::uint32_t flags = (pictures.h264() ? 1u : 0u) | (pictures.hdr() ? 2u : 0u);
        const auto& frames = pictures.raw_frames();
        for (std::size_t i = 0; i < frames.size() && ok; ++i) {
            const auto& f = frames[i];
            const auto last = from + std::min(f.last, to - from);
            // The picture that was still up when the last segment ended leads this one.
            if (!i && f.blocks.get() == last_picture) {
                ok = file->put(picture_hold, from, last, {});
                continue;
            }

            const std::uint32_t head[4]{pictures.width(), pictures.height(), flags, std::uint32_t(f.blocks->size())};
            ok = file->put(picture_frame, from + f.time, last, {{head, sizeof(head)},
                {f.blocks->data(), f.blocks->size()}});
        }
        if (!frames.empty()) {
            keep.assign(1, frames.back().blocks);
            last_picture = frames.back().blocks.get();
        }
        if (!sound.stereo.empty())
            ok = ok && file->put(pcm, sound_frame(from), sound.stereo.size() / 2, {{sound.stereo.data(), sound.stereo.size() * 2}});
        ok = ok && file->put(commit, from, to, {}) && file->settle();
        from = to;
        return ok;
    };

    std::uint64_t wait_ms = 100;
    while (!abandon_.load()) {
        WaitForSingleObject(wake_, DWORD(wait_ms));
        const auto origin = origin_.load();
        if (abandon_.load()) break;
        const auto end = end_.load();
        if (origin == UINT64_MAX) {
            if (end != UINT64_MAX) return; // stopped before the first sample
            continue;
        }
        if (!from) from = origin;
        const bool final = end != UINT64_MAX;
        // Sound and pictures arrive a little after their moment; leave them the time.
        const auto now = sources_.now_us ? sources_.now_us() : 0;
        const auto to = final ? std::max(end, from) : now > 500000 ? now - 500000 : 0;
        if (!trouble.empty() && !final) continue;
        if (!final && to < from + limits_.segment_us) continue;
        if (trouble.empty()) {
            ULARGE_INTEGER free{};
            if (GetDiskFreeSpaceExW(directory_.c_str(), &free, nullptr, nullptr) && free.QuadPart < limits_.spare_bytes)
                trouble = "Drive full. The take ends here.";
            else if ((!file || file->size() >= limits_.file_bytes) && !next_file())
                trouble = "The take could not be written.";
            else if ([&] {
                // With every core busy a background thread hardly runs, and what the rings
                // let go before it is written is lost.
                std::optional<Normal> hurry;
                if (final || to - from > 2 * limits_.segment_us) hurry.emplace();
                return !segment(to, final);
            }()) {
                if (abandon_.load()) break;
                trouble = "The take could not be written any further.";
            }
            if (!trouble.empty()) {
                report_(trouble, {});
                trouble_.store(true);
            }
        }
        if (final) break;
    }
    collected_.store(true);
    if (file) { file->settle(); file->close(); }
    if (abandon_.load()) { discard(files); return; }
    if (files.empty()) return;

    Index index;
    bool ok = load_index(index, files, 40);
    if (ok) {
        const auto end = end_.load();
        // A stop at a load lies before what was already written.
        index.end = std::min(index.end, std::max(end, index.begin));
        const auto made = make_clips(index, directory_, limits_, report_, "Clip saved.", nullptr, ok);
        if (ok && !made) report_("No recorded frames.", {});
    }
    index.files.clear();
    if (ok) discard(files); // Otherwise the next start tries again.
}

unsigned recover(const fs::path& directory, const Limits& limits, const Report& report, const std::atomic<bool>* cancel) {
    std::map<std::wstring, std::vector<fs::path>> takes;
    std::vector<fs::path> stages;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), last; !ec && it != last; it.increment(ec)) {
        const auto name = it->path().filename().wstring();
        if (it->path().extension() == L".vtake" && name.rfind(L"Take-", 0) == 0) {
            const auto cut = name.rfind(L'-');
            takes[name.substr(0, cut)].push_back(it->path());
        } else if (name.size() > 11 && name.compare(name.size() - 11, 11, L".vtake.done") == 0) {
            std::error_code gone;
            auto journal = it->path();
            if (!fs::exists(journal.replace_extension(), gone)) stages.push_back(it->path());
        } else if (name.rfind(L"Clip-", 0) == 0 && name.find(L".vclip.") != std::wstring::npos) {
            stages.push_back(it->path());
        }
    }
    // Clip-<time>-<process>-<number>.vclip.tmp-... of a process that is gone.
    for (const auto& p : stages) {
        const auto name = p.filename().wstring();
        if (p.extension() == L".done") { fs::remove(p, ec); continue; }
        const auto a = name.find(L'-', 5);
        if (a == std::wstring::npos) continue;
        const auto owner = std::wcstoul(name.c_str() + a + 1, nullptr, 10);
        if (!owner || owner == GetCurrentProcessId()) continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner)) {
            DWORD code = 0;
            const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
            CloseHandle(h);
            if (alive) continue;
        } else if (GetLastError() == ERROR_ACCESS_DENIED) continue;
        if (name.find(L".vclip.tmp-") != std::wstring::npos) fs::remove(p, ec);
        else if (name.size() > 6 && name.compare(name.size() - 6, 6, L".stage") == 0) {
            fs::remove(p / L"clip", ec);
            fs::remove(p, ec); // only when nothing else is inside
        }
    }
    unsigned made = 0;
    for (auto& [name, files] : takes) {
        if (cancel && cancel->load()) break;
        std::sort(files.begin(), files.end());
        Index index;
        if (!load_index(index, files, 0)) continue; // in use, or not readable now
        bool ok = false;
        made += make_clips(index, directory, limits, report, "Recovered a take the game did not finish.", cancel, ok);
        index.files.clear();
        if (ok) discard(files);
    }
    return made;
}
} // namespace replay::take
