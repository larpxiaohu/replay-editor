// SPDX-License-Identifier: GPL-3.0-only
#include "replay/shot_list.hpp"
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace replay::format {
namespace {
constexpr std::size_t project_limit = 64 * 1024 * 1024;
constexpr std::uint32_t clip_magic = fourcc('V','C','L','P');
constexpr std::uint32_t project_magic = fourcc('V','P','R','J');

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Fn>
bool checked(std::string& error, Fn fn) {
    try {
        fn();
        error.clear();
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

std::uint64_t hash(const Bytes& bytes, std::size_t size) {
    std::uint64_t value = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i)
        value = (value ^ bytes[i]) * 1099511628211ull;
    return value;
}

struct Writer {
    Bytes data;
    std::size_t limit;
    void room(std::size_t n) const {
        require(n <= limit - data.size(), "file exceeds size limit");
    }
    void number(std::uint64_t v, unsigned width) {
        room(width);
        for (unsigned i = 0; i < width; ++i, v >>= 8)
            data.push_back(static_cast<std::uint8_t>(v));
    }
    void string(const std::string& s) {
        number(s.size(), 2);
        room(s.size());
        data.insert(data.end(), s.begin(), s.end());
    }
};

struct Reader {
    const Bytes& bytes;
    std::size_t pos;
    std::size_t end;
    void need(std::uint64_t n) const {
        require(n <= end - pos, "truncated file");
    }
    std::uint64_t number(unsigned width) {
        need(width);
        std::uint64_t v = 0;
        for (unsigned i = 0; i < width; ++i)
            v |= std::uint64_t(bytes[pos++]) << (8*i);
        return v;
    }
    std::string string(unsigned limit = 255) {
        const auto n = static_cast<std::size_t>(number(2));
        require(n <= limit, "text too long");
        need(n);
        std::string s(bytes.begin()+pos, bytes.begin()+pos+n);
        pos += n;
        return s;
    }
};

void validate_text(const std::string& s) {
    require(!s.empty() && s.size() <= 255, "invalid text length");
    for (unsigned char c : s) require(c >= 32 && c != 127, "control character in name");
    require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                               static_cast<int>(s.size()), nullptr, 0) > 0, "invalid UTF-8");
}

void validate_entry(const ProjectClip& entry) {
    const auto& file = entry.file;
    validate_text(file);
    require(file.size() > 6 && std::equal(file.end()-6, file.end(), clip_extension,
            [](char c, char lower) { return (c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c) == lower; }) &&
            file.find_first_of("<>:\"/\\|?*") == std::string::npos, "invalid clip leaf name");
    auto stem = file.substr(0, file.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = char(c-'a'+'A');
    const auto suffix = stem.substr(std::min<std::size_t>(3, stem.size()));
    const bool device_number = (suffix.size()==1 && suffix[0]>='0' && suffix[0]<='9') ||
        suffix=="\xc2\xb9" || suffix=="\xc2\xb2" || suffix=="\xc2\xb3";
    require(stem!="CON" && stem!="AUX" && stem!="PRN" && stem!="NUL" &&
            stem!="CONIN$" && stem!="CONOUT$" &&
            !((stem.compare(0,3,"COM")==0 || stem.compare(0,3,"LPT")==0) && device_number),
            "reserved device name");
    require(entry.in_ms < entry.out_ms && entry.out_ms <= entry.raw_duration_ms &&
            entry.raw_duration_ms <= UINT32_MAX, "invalid project trim");
}

void track_header(std::uint32_t tag, std::uint16_t version, std::vector<std::uint32_t>& seen) {
    require(tag && version, "invalid track identifier or version");
    require(std::find(seen.begin(), seen.end(), tag) == seen.end(), "duplicate track");
    seen.push_back(tag);
}

void write_tracks(Writer& w, const std::vector<Track>& tracks) {
    require(tracks.size() <= 128, "too many tracks");
    w.number(tracks.size(), 2);
    std::vector<std::uint32_t> seen;
    for (const auto& t : tracks) {
        track_header(t.tag, t.version, seen);
        w.number(t.tag, 4);
        w.number(t.version, 2);
        w.number(t.payload.size(), 8);
        w.room(t.payload.size());
        w.data.insert(w.data.end(), t.payload.begin(), t.payload.end());
    }
}

std::vector<Track> read_tracks(Reader& r) {
    const auto count = r.number(2);
    require(count <= 128, "too many tracks");
    std::vector<Track> tracks;
    std::vector<std::uint32_t> seen;
    for (std::size_t i = 0; i < count; ++i) {
        Track t;
        t.tag = static_cast<std::uint32_t>(r.number(4));
        t.version = static_cast<std::uint16_t>(r.number(2));
        track_header(t.tag, t.version, seen);
        const auto n = r.number(8);
        r.need(n);
        const auto next = r.pos + static_cast<std::size_t>(n);
        t.payload.assign(r.bytes.begin()+r.pos, r.bytes.begin()+next);
        r.pos = next;
        tracks.push_back(std::move(t));
    }
    return tracks;
}

void header(Writer& w, std::uint32_t magic, unsigned version = 1) {
    w.number(magic, 4);
    w.number(version, 2);
}
void finish(Writer& w, Bytes& output) {
    w.number(hash(w.data, w.data.size()), 8);
    output.swap(w.data);
}
Reader open(const Bytes& b, std::uint32_t magic, std::size_t limit, unsigned* version = nullptr) {
    require(b.size() >= 14 && b.size() <= limit, "invalid file size");
    Reader r{b, 0, b.size()-8};
    require(r.number(4) == magic, "wrong file type");
    const auto v = static_cast<unsigned>(r.number(2));
    require(v == 1 || (version && v >= 2 && v <= 4), "unsupported format version");
    if (version) *version = v;
    Reader footer{b, r.end, b.size()};
    require(footer.number(8) == hash(b,r.end), "checksum mismatch");
    return r;
}

void set_total(std::uint64_t& total, const ProjectClip& e) {
    validate_entry(e);
    total += e.out_ms - e.in_ms;
    require(total <= 1800000, "project exceeds 30 minutes");
}

struct TemporaryFile {
    std::filesystem::path path;
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool created = false;
    ~TemporaryFile() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        if (created) DeleteFileW(path.c_str());
    }
};

void publish(const std::filesystem::path& dest, const Bytes& bytes,bool overwrite) {
    static std::atomic<unsigned long long> sequence{0};
    TemporaryFile tmp;
    for (unsigned i=0; i<256; ++i) {
        tmp.path = dest;
        tmp.path += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                    std::to_wstring(sequence.fetch_add(1));
        tmp.handle = CreateFileW(tmp.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
        if (tmp.handle != INVALID_HANDLE_VALUE) { tmp.created = true; break; }
        require(GetLastError()==ERROR_FILE_EXISTS, "cannot create temporary file");
    }
    require(tmp.created, "temporary filenames exhausted");
    DWORD written = 0;
    require(WriteFile(tmp.handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
            && written == bytes.size(), "incomplete file write");
    require(FlushFileBuffers(tmp.handle) != FALSE, "file flush failed");
    CloseHandle(tmp.handle);
    tmp.handle = INVALID_HANDLE_VALUE;
    require(MoveFileExW(tmp.path.c_str(), dest.c_str(), (overwrite ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH)
            != FALSE, "cannot replace destination");
    tmp.created = false;
}

template<class T>
bool save_file(const std::filesystem::path& path, const T& value, std::string& error,bool overwrite=true) {
    Bytes bytes;
    return encode(value, bytes, error) && checked(error, [&]{ publish(path,bytes,overwrite); });
}

template<class T>
bool load_file(const std::filesystem::path& path, T& value, std::size_t limit, std::string& error) {
    Bytes bytes;
    return checked(error, [&]{
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        // A file that was just saved is held for a moment by its last step, or by a virus scanner.
        for (int tries = 0; !f && tries < 15 && std::filesystem::is_regular_file(path); ++tries) {
            Sleep(20);
            f.clear();
            f.open(path, std::ios::binary | std::ios::ate);
        }
        require(bool(f), "cannot open file");
        const std::streamoff size = f.tellg();
        require(size >= 0 && static_cast<std::uint64_t>(size) <= limit, "invalid file size");
        bytes.resize(static_cast<std::size_t>(size));
        require(bool(f.seekg(0)) && bool(f.read(reinterpret_cast<char*>(bytes.data()), size)),
                "incomplete file read");
        require(f.peek() == std::char_traits<char>::eof() && !f.bad(), "file changed during read");
    }) && decode(bytes, value, error);
}
} // namespace

void validate_audio_mix(const AudioMix& m) {
    auto check = [](bool ok, const char* why) { if (!ok) throw std::invalid_argument(why); };
    auto check_path = [&](const std::string& file, const char* why) {
        check(file.size() >= 4 && file.size() <= 4096 &&
            ((file[0] >= 'A' && file[0] <= 'Z') || (file[0] >= 'a' && file[0] <= 'z')) &&
            file[1] == ':' && (file[2] == '/' || file[2] == char(92)) &&
            file.find(':',2) == std::string::npos && file.find('"') == std::string::npos &&
            std::none_of(file.begin(), file.end(), [](unsigned char c){ return c < 32; }) &&
            MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,file.data(),int(file.size()),nullptr,0) > 0,
            why);
    };
    auto check_lane = [&](const AudioLane& lane) {
        check(lane.gain_percent <= 400 && lane.fade_in_ms <= 1800000 &&
              lane.fade_out_ms <= 1800000 && lane.duck_game_percent <= 100,
              "invalid audio lane settings");
    };
    check(m.music.size() <= 16 && m.game_gain.size() <= 64 &&
          m.ambience.size() <= 16 && m.effects.size() <= 64,
          "too many audio tracks or gain keys");
    for (std::size_t i = 0; i < m.game_gain.size(); ++i) {
        auto k = m.game_gain[i];
        check(k.time_ms <= 1800000 && k.gain_percent <= 400 &&
            (!i || k.time_ms > m.game_gain[i-1].time_ms), "invalid game volume curve");
    }
    check_lane(m.score_lane);
    check_lane(m.ambience_lane);
    check_lane(m.effects_lane);
    for (const auto& t : m.music) {
        check_path(t.file, "music requires a local drive path");
        check(t.duration_ms && t.duration_ms <= 1800000 && t.start_ms <= 1800000 - t.duration_ms &&
            t.fade_in_ms <= t.duration_ms && t.fade_out_ms <= t.duration_ms - t.fade_in_ms &&
            t.gain_percent <= 400, "invalid music timing or gain");
    }
    for (const auto& a : m.ambience) {
        check_path(a.file, "ambience requires a local drive path");
        check(a.duration_ms && a.duration_ms <= 1800000 && a.start_ms <= 1800000 - a.duration_ms &&
            a.fade_in_ms <= a.duration_ms && a.fade_out_ms <= a.duration_ms - a.fade_in_ms &&
            a.loop_start_ms <= 1800000 && a.gain_percent <= 400, "invalid ambience timing or gain");
        if (a.loop_end_ms) {
            check(a.loop_end_ms > a.loop_start_ms && a.loop_end_ms <= 1800000 &&
                  a.crossfade_ms <= (a.loop_end_ms - a.loop_start_ms) / 2,
                  "invalid ambience loop points or crossfade");
        } else {
            check(a.crossfade_ms <= 60000, "invalid ambience crossfade");
        }
    }
    for (const auto& e : m.effects) {
        check_path(e.file, "effect requires a local drive path");
        check(e.start_ms <= 1800000 && e.source_ms <= 1800000 && e.gain_percent <= 400,
              "invalid effect timing or gain");
        if (e.duration_ms) {
            check(e.duration_ms <= 1800000 && e.start_ms <= 1800000 - e.duration_ms &&
                  e.fade_in_ms <= e.duration_ms && e.fade_out_ms <= e.duration_ms - e.fade_in_ms,
                  "invalid effect duration or fades");
        } else {
            check(e.fade_in_ms <= 1800000 && e.fade_out_ms <= 1800000, "invalid effect fades");
        }
    }
}

bool clip_uses_v2(const Clip& c) {
    if (!c.assets.empty()) return true;
    static constexpr auto etrk = fourcc('E','T','R','K');
    return std::any_of(c.tracks.begin(), c.tracks.end(),
        [](const Track& t) { return t.tag == etrk && t.version >= 2; });
}

bool encode(const Clip& c, Bytes& bytes, std::string& error) {
    return checked(error, [&]{
        require(c.duration_ms <= UINT32_MAX, "clip duration too large");
        require(c.assets.size() <= 65536, "too many clip assets");
        Writer w{{},clip_limit};
        const bool v2 = clip_uses_v2(c);
        header(w,clip_magic, v2 ? 2 : 1);
        w.number(c.duration_ms,8);
        write_tracks(w,c.tracks);
        if (v2) {
            std::unordered_set<std::uint64_t> seen_ids;
            w.number(c.assets.size(), 4);
            for (const auto& a : c.assets) {
                require(a.stable_id != 0 && seen_ids.insert(a.stable_id).second, "invalid or duplicate asset stable_id");
                require(a.kind >= 1 && a.kind <= 3, "invalid asset kind");
                w.number(a.stable_id, 8);
                w.number(a.model_hash, 8);
                w.number(a.kind, 4);
                w.number(a.outfit_or_flags, 4);
                w.number(a.entity_flags, 4);
            }
        }
        finish(w,bytes);
    });
}
bool fits_additional_entry(const Project& p, const ProjectClip& extra, std::string& error) {
    return checked(error, [&] {
        // v1 header, name length, clip count and checksum.
        std::size_t remaining = project_limit;
        auto consume = [&](std::size_t n) {
            require(n <= remaining, "file exceeds size limit");
            remaining -= n;
        };
        consume(6 + 2 + 2 + 8);
        consume(p.name.size());
        if (!p.tracks.empty()) {
            consume(2);
            for (const auto& t : p.tracks) consume(4 + 2 + 8 + t.payload.size());
        }
        if (p.audio.enabled() || !p.tracks.empty()) {
            consume(5 + 8 * p.audio.game_gain.size());
            for (const auto& track : p.audio.music) consume(26 + track.file.size());
            if (p.audio.has_v3_features() || !p.tracks.empty()) {
                consume(3 * 17 + 2 + 2);
                for (const auto& track : p.audio.ambience) consume(34 + track.file.size());
                for (const auto& track : p.audio.effects) consume(26 + track.file.size());
            }
        }
        auto entry = [&](const ProjectClip& c) {
            consume(2 + 3 * 8 + 2); // filename length, trims/duration, track count
            consume(c.file.size());
            for (const auto& t : c.edits) {
                consume(4 + 2 + 8); // tag, version and payload length
                consume(t.payload.size());
            }
        };
        for (const auto& c : p.clips) entry(c);
        entry(extra);
    });
}
bool encode(const Project& p, Bytes& bytes, std::string& error) {
    return checked(error, [&]{
        validate_text(p.name);
        require(p.clips.size() <= 512, "too many project clips");
        Writer w{{},project_limit};
        validate_audio_mix(p.audio);
        const unsigned version = !p.tracks.empty() ? 4u : p.audio.has_v3_features() ? 3u : (p.audio.enabled() ? 2u : 1u);
        header(w,project_magic,version);
        w.string(p.name);
        w.number(p.clips.size(),2);
        std::uint64_t total = 0;
        for (const auto& e : p.clips) {
            set_total(total,e);
            w.string(e.file);
            w.number(e.raw_duration_ms,8);
            w.number(e.in_ms,8);
            w.number(e.out_ms,8);
            write_tracks(w,e.edits);
        }
        if (version >= 2) {
            w.number(p.audio.duck_music,1);
            w.number(p.audio.game_gain.size(),2);
            for (auto point : p.audio.game_gain) {
                w.number(point.time_ms,4);
                w.number(point.gain_percent,4);
            }
            w.number(p.audio.music.size(),2);
            for (const auto& t : p.audio.music) {
                w.string(t.file);
                for (auto n : {t.start_ms,t.source_ms,t.duration_ms,t.fade_in_ms,t.fade_out_ms,t.gain_percent})
                    w.number(n,4);
            }
        }
        if (version >= 3) {
            for (const auto* lane : {&p.audio.score_lane, &p.audio.ambience_lane, &p.audio.effects_lane}) {
                const unsigned flags = (lane->mute ? 1u : 0u) | (lane->solo ? 2u : 0u);
                w.number(flags, 1);
                for (auto n : {lane->gain_percent, lane->fade_in_ms, lane->fade_out_ms, lane->duck_game_percent})
                    w.number(n, 4);
            }
            w.number(p.audio.ambience.size(), 2);
            for (const auto& a : p.audio.ambience) {
                w.string(a.file);
                for (auto n : {a.start_ms, a.duration_ms, a.loop_start_ms, a.loop_end_ms,
                               a.crossfade_ms, a.fade_in_ms, a.fade_out_ms, a.gain_percent})
                    w.number(n, 4);
            }
            w.number(p.audio.effects.size(), 2);
            for (const auto& e : p.audio.effects) {
                w.string(e.file);
                for (auto n : {e.start_ms, e.source_ms, e.duration_ms, e.fade_in_ms, e.fade_out_ms, e.gain_percent})
                    w.number(n, 4);
            }
        }
        if (version >= 4) write_tracks(w, p.tracks);
        finish(w,bytes);
    });
}
bool decode(const Bytes& bytes, Clip& out, std::string& error) {
    return checked(error, [&]{
        unsigned version = 1;
        auto r = open(bytes,clip_magic,clip_limit,&version);
        require(version == 1 || version == 2, "unsupported format version");
        Clip c;
        c.duration_ms = r.number(8);
        require(c.duration_ms <= UINT32_MAX, "clip duration too large");
        c.tracks = read_tracks(r);
        if (version == 2) {
            const auto count = r.number(4);
            require(count <= 65536, "too many clip assets");
            r.need(count * 28);
            c.assets.reserve(static_cast<std::size_t>(count));
            std::unordered_set<std::uint64_t> seen_ids;
            for (std::uint64_t i = 0; i < count; ++i) {
                AssetEntry a;
                a.stable_id = r.number(8);
                a.model_hash = r.number(8);
                a.kind = static_cast<std::uint32_t>(r.number(4));
                a.outfit_or_flags = static_cast<std::uint32_t>(r.number(4));
                a.entity_flags = static_cast<std::uint32_t>(r.number(4));
                require(a.stable_id != 0 && seen_ids.insert(a.stable_id).second, "invalid or duplicate asset stable_id");
                require(a.kind >= 1 && a.kind <= 3, "invalid asset kind");
                c.assets.push_back(a);
            }
        }
        require(r.pos==r.end, "trailing clip data");
        out = std::move(c);
    });
}
bool decode(const Bytes& bytes, Project& out, std::string& error) {
    return checked(error, [&]{
        unsigned version;
        auto r = open(bytes,project_magic,project_limit,&version);
        Project p;
        p.name = r.string();
        validate_text(p.name);
        const auto count = r.number(2);
        require(count <= 512, "too many project clips");
        std::uint64_t total = 0;
        for (std::size_t i=0; i<count; ++i) {
            ProjectClip e;
            e.file = r.string();
            e.raw_duration_ms = r.number(8);
            e.in_ms = r.number(8);
            e.out_ms = r.number(8);
            set_total(total,e);
            e.edits = read_tracks(r);
            p.clips.push_back(std::move(e));
        }
        if (version >= 2) {
            auto value = [&] { return static_cast<std::uint32_t>(r.number(4)); };
            auto duck = r.number(1);
            require(duck <= 1, "invalid ducking flag");
            p.audio.duck_music = duck != 0;
            auto points = r.number(2);
            require(points <= 64, "too many volume keys");
            while (points--) p.audio.game_gain.push_back({value(),value()});
            auto tracks = r.number(2);
            require(tracks <= 16, "too many music tracks");
            while (tracks--) p.audio.music.push_back({r.string(4096),value(),value(),value(),value(),value(),value()});
            if (version >= 3) {
                for (auto* lane : {&p.audio.score_lane, &p.audio.ambience_lane, &p.audio.effects_lane}) {
                    const auto flags = r.number(1);
                    require(flags <= 3, "invalid audio lane flags");
                    lane->mute = (flags & 1u) != 0;
                    lane->solo = (flags & 2u) != 0;
                    lane->gain_percent = value();
                    lane->fade_in_ms = value();
                    lane->fade_out_ms = value();
                    lane->duck_game_percent = value();
                }
                auto ambCount = r.number(2);
                require(ambCount <= 16, "too many ambience tracks");
                while (ambCount--) {
                    AmbienceTrack a;
                    a.file = r.string(4096);
                    a.start_ms = value();
                    a.duration_ms = value();
                    a.loop_start_ms = value();
                    a.loop_end_ms = value();
                    a.crossfade_ms = value();
                    a.fade_in_ms = value();
                    a.fade_out_ms = value();
                    a.gain_percent = value();
                    p.audio.ambience.push_back(std::move(a));
                }
                auto fxCount = r.number(2);
                require(fxCount <= 64, "too many effect tracks");
                while (fxCount--) {
                    EffectTrack e;
                    e.file = r.string(4096);
                    e.start_ms = value();
                    e.source_ms = value();
                    e.duration_ms = value();
                    e.fade_in_ms = value();
                    e.fade_out_ms = value();
                    e.gain_percent = value();
                    p.audio.effects.push_back(std::move(e));
                }
            }
            validate_audio_mix(p.audio);
        }
        if (version >= 4) p.tracks = read_tracks(r);
        require(r.pos==r.end, "trailing project data");
        out = std::move(p);
    });
}
bool save(const std::filesystem::path& p, const Clip& c, std::string& e) { return save_file(p,c,e); }
bool save(const std::filesystem::path& p, const Project& v, std::string& e) { return save_file(p,v,e); }
bool create_project(const std::filesystem::path& p,const Project& v,std::string& e) { return save_file(p,v,e,false); }
bool save_stream(const std::filesystem::path& dest, std::uint64_t duration_ms, const std::vector<StreamTrack>& tracks,
                 const std::vector<AssetEntry>& assets, std::string& error) {
    return checked(error, [&]{
        require(duration_ms <= UINT32_MAX, "clip duration too large");
        require(assets.size() <= 65536 && tracks.size() <= 128, "too many tracks or assets");
        Clip shape;
        shape.assets = assets;
        for (const auto& t : tracks) shape.tracks.push_back({t.tag, t.version, {}});
        const bool v2 = clip_uses_v2(shape);

        TemporaryFile tmp;
        tmp.path = dest;
        tmp.path += L".tmp-" + std::to_wstring(GetCurrentProcessId());
        tmp.handle = CreateFileW(tmp.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        require(tmp.handle != INVALID_HANDLE_VALUE, "cannot create temporary file");
        tmp.created = true;

        std::uint64_t value = 14695981039346656037ull, total = 0;
        Bytes buffer;
        buffer.reserve(1u << 20);
        auto flush = [&] {
            DWORD written = 0;
            require(buffer.empty() || (WriteFile(tmp.handle, buffer.data(), static_cast<DWORD>(buffer.size()), &written, nullptr)
                    && written == buffer.size()), "incomplete file write");
            buffer.clear();
        };
        auto put = [&](const std::uint8_t* data, std::size_t size) {
            require(size <= clip_limit - 8 && total + size <= clip_limit - 8, "file exceeds size limit");
            total += size;
            while (size) {
                const auto n = std::min<std::size_t>(size, (1u << 20) - buffer.size());
                for (std::size_t i = 0; i < n; ++i) value = (value ^ data[i]) * 1099511628211ull;
                buffer.insert(buffer.end(), data, data + n);
                if (buffer.size() == 1u << 20) flush();
                data += n;
                size -= n;
            }
        };
        auto small = [&](auto fill) {
            Writer w{{}, clip_limit};
            fill(w);
            put(w.data.data(), w.data.size());
        };
        small([&](Writer& w) {
            header(w, clip_magic, v2 ? 2 : 1);
            w.number(duration_ms, 8);
            w.number(tracks.size(), 2);
        });
        std::vector<std::uint32_t> seen;
        for (const auto& t : tracks) {
            track_header(t.tag, t.version, seen);
            small([&](Writer& w) {
                w.number(t.tag, 4);
                w.number(t.version, 2);
                w.number(t.bytes, 8);
            });
            const auto start = total;
            require(t.produce([&](const std::uint8_t* data, std::size_t size) { put(data, size); return true; }),
                    "track could not be written");
            require(total - start == t.bytes, "track size changed while writing");
        }
        if (v2) small([&](Writer& w) {
            std::unordered_set<std::uint64_t> seen_ids;
            w.number(assets.size(), 4);
            for (const auto& a : assets) {
                require(a.stable_id != 0 && seen_ids.insert(a.stable_id).second, "invalid or duplicate asset stable_id");
                require(a.kind >= 1 && a.kind <= 3, "invalid asset kind");
                w.number(a.stable_id, 8);
                w.number(a.model_hash, 8);
                w.number(a.kind, 4);
                w.number(a.outfit_or_flags, 4);
                w.number(a.entity_flags, 4);
            }
        });
        const auto checksum = value;
        flush();
        for (unsigned i = 0; i < 8; ++i) buffer.push_back(static_cast<std::uint8_t>(checksum >> (8 * i)));
        flush();
        require(FlushFileBuffers(tmp.handle) != FALSE, "file flush failed");
        CloseHandle(tmp.handle);
        tmp.handle = INVALID_HANDLE_VALUE;
        require(MoveFileExW(tmp.path.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE, "cannot publish clip");
        tmp.created = false;
    });
}
bool load(const std::filesystem::path& p, Clip& c, std::string& e) { return load_file(p,c,clip_limit,e); }
bool load(const std::filesystem::path& p, Project& v, std::string& e) { return load_file(p,v,project_limit,e); }
namespace {
namespace ui = replay_editor::ui;
constexpr std::size_t marker_limit = 65535;

struct MarkerWriter {
    Writer& writer;
    std::uint64_t integer(std::uint64_t value, unsigned width) {
        writer.number(value, width);
        return value;
    }
};
struct MarkerReader {
    Reader& reader;
    std::uint64_t integer(std::uint64_t, unsigned width) { return reader.number(width); }
};

// Use the same field order and validation on both sides of the wire.
template<class Archive, class Float>
void real(Archive& ar, Float& value) {
    using Bits = std::conditional_t<sizeof(Float) == 4, std::uint32_t, std::uint64_t>;
    static_assert(sizeof(Float) == sizeof(Bits) && std::numeric_limits<Float>::is_iec559);
    Bits bits;
    std::memcpy(&bits, &value, sizeof(bits));
    bits = static_cast<Bits>(ar.integer(bits, sizeof(bits)));
    std::memcpy(&value, &bits, sizeof(bits));
    require(std::isfinite(value), "non-finite marker setting");
}
template<class Archive, class Enum>
void choice(Archive& ar, Enum& value, Enum last) {
    const auto code = ar.integer(static_cast<std::uint64_t>(value), 1);
    require(code <= static_cast<std::uint64_t>(last), "invalid marker option");
    value = static_cast<Enum>(code);
}
template<class Archive>
void settings(Archive& ar, ui::SplineSettings& spline) {
    choice(ar, spline.profile, ui::SplineProfile::perSegment);
    real(ar, spline.curveShape);
    real(ar, spline.easeIn);
    real(ar, spline.easeOut);
    real(ar, spline.weight);
}
template<class Archive>
void record(Archive& ar, ui::Marker& m, ui::Blend lastBlend = ui::Blend::dolly) {
    m.id = ar.integer(m.id, 8);
    real(ar, m.seconds);
    choice(ar, m.camera, ui::Camera::attached);
    choice(ar, m.blend, lastBlend);
    const auto flags = ar.integer(unsigned(m.boundary) | (unsigned(m.spline.has_value()) << 1), 1);
    require(flags <= 3, "invalid marker flags");
    m.boundary = (flags & 1) != 0;
    real(ar, m.speedPercent);
    real(ar, m.fieldOfView);
    real(ar, m.focusMeters);
    real(ar, m.blurPercent);
    real(ar, m.shakePercent);
    for (auto& v : m.position) real(ar, v);
    for (auto& v : m.rotationDegrees) real(ar, v);
    real(ar, m.presetDistanceMeters);
    for (auto* binding : {&m.attach, &m.lookAt}) {
        binding->entity = ar.integer(binding->entity, 8);
        binding->bone = ar.integer(binding->bone, 8);
    }
    if (flags & 2) {
        if (!m.spline) m.spline.emplace();
        settings(ar, *m.spline);
    }
}
// CMRK v3 appends one of these to every marker.
template<class Archive>
void film(Archive& ar, ui::Marker& m) {
    enum : unsigned { present=1, constant=2, realTime=4, zoom=8, ramp=16, clear=32, all=63 };
    auto k = m.film.value_or(ui::FilmKey{});
    const auto flags = ar.integer(unsigned(m.film.has_value())*present | unsigned(k.constantSpeed)*constant |
        unsigned(k.realTime)*realTime | unsigned(k.dollyZoom)*zoom | unsigned(k.rampSpeed)*ramp |
        unsigned(k.keepClear)*clear, 1);
    require(flags <= all, "invalid film key flags");
    if (!(flags & present)) { m.film.reset(); return; }
    k.constantSpeed = (flags & constant) != 0;
    k.realTime = (flags & realTime) != 0;
    k.dollyZoom = (flags & zoom) != 0;
    k.rampSpeed = (flags & ramp) != 0;
    k.keepClear = (flags & clear) != 0;
    choice(ar, k.handles, ui::HandleMode::broken);
    choice(ar, k.turn, ui::FollowTurn::none);
    real(ar, k.slow);
    for (auto& v : k.handleIn) real(ar, v);
    for (auto& v : k.handleOut) real(ar, v);
    for (auto* v : {&k.followSmooth, &k.aimLead, &k.aimLag, &k.aimHeight}) real(ar, *v);
    k.focusOn.entity = ar.integer(k.focusOn.entity, 8);
    k.focusOn.bone = ar.integer(k.focusOn.bone, 8);
    m.film = k;
}
auto marker_track(const std::vector<Track>& edits) {
    return std::find_if(edits.begin(), edits.end(), [](const Track& t){ return t.tag == marker_tag; });
}
struct MarkerSequence {
    double previous = 0;
    std::unordered_set<ui::Id> ids;
    void accept(const ui::Marker& m) {
        require(m.seconds >= previous, "marker times must be nonnegative and ordered");
        require(m.id && ids.insert(m.id).second, "missing or duplicate marker ID");
        previous = m.seconds;
    }
};
}

bool write_marker_path(ProjectClip& clip, const MarkerPath& path, std::string& error) {
    return checked(error, [&] {
        auto existing = marker_track(clip.edits);
        require(existing == clip.edits.end() || (existing->version >= 1 && existing->version <= 3),
                "unsupported marker track version");
        require(existing != clip.edits.end() || clip.edits.size() < 128, "too many edit tracks");
        require(path.markers.size() <= marker_limit, "too many camera markers");
        // Write the oldest version that holds the path, so older builds keep reading it.
        const bool needsV3 = std::any_of(path.markers.begin(), path.markers.end(),
            [](const ui::Marker& m) { return m.film || m.blend == ui::Blend::film; });
        bool needsV2 = needsV3;
        for (const auto& m : path.markers) {
            if (m.shakePreset != ui::ShakePreset::handheld ||
                std::abs(m.shakeFrequencyHz - 6.f) > 1e-4f || m.shakeSeed != 0) {
                needsV2 = true;
                break;
            }
        }
        Writer w{{}, project_limit};
        MarkerWriter ar{w};
        w.number(path.markers.size(), 2);
        auto defaults = path.defaults;
        settings(ar, defaults);
        MarkerSequence sequence;
        for (auto marker : path.markers) {
            sequence.accept(marker);
            record(ar, marker, needsV3 ? ui::Blend::film : ui::Blend::dolly);
            if (needsV2) {
                choice(ar, marker.shakePreset, ui::ShakePreset::custom);
                real(ar, marker.shakeFrequencyHz);
                w.number(marker.shakeSeed, 4);
            }
            if (needsV3) film(ar, marker);
        }
        Track track{marker_tag, uint16_t(needsV3 ? 3 : needsV2 ? 2 : 1), std::move(w.data)};
        if (existing == clip.edits.end()) clip.edits.push_back(std::move(track));
        else clip.edits[existing - clip.edits.cbegin()] = std::move(track);
    });
}
bool read_marker_path(const ProjectClip& clip, std::optional<MarkerPath>& out, std::string& error) {
    return checked(error, [&] {
        auto track = marker_track(clip.edits);
        if (track == clip.edits.end()) { out.reset(); return; }
        require(track->version >= 1 && track->version <= 3, "unsupported marker track version");
        const bool isV2 = track->version >= 2, isV3 = track->version == 3;
        Reader r{track->payload, 0, track->payload.size()};
        MarkerReader ar{r};
        auto count = r.number(2);
        MarkerPath path;
        settings(ar, path.defaults);
        const unsigned fixed_record_bytes = isV3 ? 109u : isV2 ? 108u : 99u;
        r.need(count * fixed_record_bytes);
        path.markers.reserve(static_cast<std::size_t>(count));
        MarkerSequence sequence;
        for (std::size_t i = 0; i < count; ++i) {
            auto& m = path.markers.emplace_back();
            record(ar, m, isV3 ? ui::Blend::film : ui::Blend::dolly);
            if (isV2) {
                choice(ar, m.shakePreset, ui::ShakePreset::custom);
                real(ar, m.shakeFrequencyHz);
                m.shakeSeed = static_cast<std::uint32_t>(r.number(4));
            }
            if (isV3) film(ar, m);
            sequence.accept(m);
        }
        require(r.pos == r.end, "trailing marker data");
        out = std::move(path);
    });
}

bool read_segment_scene_mode(const ProjectClip& clip) noexcept {
    for (const auto& t : clip.edits) {
        if (t.tag == segment_mode_tag && t.version == 1 && t.payload.size() == 1)
            return t.payload[0] == 1;
    }
    return false;
}

bool write_segment_scene_mode(ProjectClip& clip, bool use_3d, std::string& error) {
    return checked(error, [&] {
        auto it = std::find_if(clip.edits.begin(), clip.edits.end(),
            [](const Track& t) { return t.tag == segment_mode_tag; });
        require(it == clip.edits.end() || it->version == 1, "unsupported segment mode track version");
        if (!use_3d) {
            if (it != clip.edits.end()) clip.edits.erase(it);
            return;
        }
        require(it != clip.edits.end() || clip.edits.size() < 128, "too many edit tracks");
        Track track{segment_mode_tag, 1, {1}};
        if (it == clip.edits.end()) clip.edits.push_back(std::move(track));
        else *it = std::move(track);
    });
}
namespace {
template<class Edits>
auto shot_track(Edits& edits) {
    return std::find_if(edits.begin(), edits.end(), [](const Track& t){ return t.tag == shot_list_tag; });
}

void validate_scene(const ShotList& list) {
    validate_text(list.scene);
    for (const auto* text : {&list.requested_actor, &list.requested_weather, &list.location_bookmark})
        if (!text->empty()) validate_text(*text);
    require(!list.requested_minute_of_day || *list.requested_minute_of_day < 1440, "invalid requested time");
}

void validate_shot(const PlannedShot& shot, const ProjectClip& clip, MarkerSequence& sequence) {
    validate_text(shot.name);
    sequence.accept(shot.camera);
    require(!shot.camera.boundary, "planned shot cannot be a boundary marker");
    require(shot.camera.seconds <= clip.raw_duration_ms / 1000.0, "shot outside source clip");
}
}

bool write_shot_list(ProjectClip& clip, const ShotList& list, std::string& error) {
    return checked(error, [&] {
        auto existing = shot_track(clip.edits);
        require(existing == clip.edits.end() || existing->version == 1, "unsupported shot list version");
        require(existing != clip.edits.end() || clip.edits.size() < 128, "too many edit tracks");
        validate_scene(list);
        require(list.shots.size() <= marker_limit, "too many shots");
        Writer w{{}, project_limit};
        for (const auto* text : {&list.scene, &list.requested_actor, &list.requested_weather, &list.location_bookmark})
            w.string(*text);
        w.number(list.requested_minute_of_day.value_or(65535), 2);
        w.number(list.shots.size(), 2);
        MarkerWriter ar{w};
        MarkerSequence sequence;
        for (const auto& shot : list.shots) {
            validate_shot(shot, clip, sequence);
            w.string(shot.name);
            auto marker = shot.camera;
            record(ar, marker);
        }
        Track track{shot_list_tag, 1, std::move(w.data)};
        if (existing == clip.edits.end()) clip.edits.push_back(std::move(track));
        else *existing = std::move(track);
    });
}

bool read_shot_list(const ProjectClip& clip, std::optional<ShotList>& out, std::string& error) {
    return checked(error, [&] {
        auto track = shot_track(clip.edits);
        if (track == clip.edits.end()) { out.reset(); return; }
        require(track->version == 1, "unsupported shot list version");
        Reader r{track->payload, 0, track->payload.size()};
        ShotList list;
        list.scene = r.string();
        list.requested_actor = r.string();
        list.requested_weather = r.string();
        list.location_bookmark = r.string();
        auto minute = static_cast<unsigned>(r.number(2));
        if (minute != 65535) list.requested_minute_of_day = minute;
        validate_scene(list);
        auto count = r.number(2);
        MarkerReader ar{r};
        MarkerSequence sequence;
        for (std::size_t i = 0; i < count; ++i) {
            auto& shot = list.shots.emplace_back();
            shot.name = r.string();
            record(ar, shot.camera);
            validate_shot(shot, clip, sequence);
        }
        require(r.pos == r.end, "trailing shot list data");
        out = std::move(list);
    });
}

bool apply_shot_list(ProjectClip& clip, const MarkerPath& inherited, std::string& error) {
    std::optional<ShotList> list;
    if (!read_shot_list(clip, list, error)) return false;
    if (!list) { error = "no shot list"; return false; }
    return checked(error, [&] {
        std::optional<MarkerPath> path;
        if (!read_marker_path(clip, path, error)) throw std::runtime_error(error);
        bool added = false;
        for (const auto& shot : list->shots) {
            // A split belongs to the following segment. The final source endpoint is inclusive.
            const double seconds = shot.camera.seconds;
            if (seconds < clip.in_ms / 1000.0 || seconds > clip.out_ms / 1000.0 ||
                (seconds == clip.out_ms / 1000.0 && clip.out_ms != clip.raw_duration_ms)) continue;
            if (!path) path = inherited;
            path->markers.push_back(shot.camera);
            added = true;
        }
        if (!added) return;
        std::stable_sort(path->markers.begin(), path->markers.end(), [](const auto& a, const auto& b) {
            return a.seconds < b.seconds;
        });
        if (!write_marker_path(clip, *path, error)) throw std::runtime_error(error);
    });
}
} // namespace replay::format
