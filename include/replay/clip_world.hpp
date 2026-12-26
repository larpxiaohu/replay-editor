// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Time of day and weather of one clip, chosen in the clip editor. They change only what a
// 3D replay hands to the host each tick, in the place of what was recorded: the host puts
// clock and weather back when the scene ends, as it does for the recorded ones.
#include "clip_format.hpp"
#include "world_reader.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace replay::format {
inline constexpr auto world_edit_tag = fourcc('E','N','V','O');
inline constexpr std::int32_t day_minutes = 24 * 60;
struct ClipWorld {
    bool setTime{};
    std::int32_t minute{12 * 60};  // of the day, at the first moment of the recording
    std::uint32_t weather{};       // 0: as recorded
    bool any() const noexcept { return setTime || weather; }
    bool operator==(const ClipWorld& o) const noexcept {
        return setTime == o.setTime && minute == o.minute && weather == o.weather;
    }
    bool operator!=(const ClipWorld& o) const noexcept { return !(*this == o); }
};
inline void store_world(std::vector<Track>& tracks, const ClipWorld& world) {
    if (world.minute < 0 || world.minute >= day_minutes) throw std::invalid_argument("Time of day out of range.");
    auto at = std::find_if(tracks.begin(), tracks.end(), [](const Track& t) { return t.tag == world_edit_tag; });
    if (at != tracks.end() && at->version != 1) throw std::invalid_argument("Unsupported time and weather track.");
    Track t{world_edit_tag, 1, {}};
    for (const std::uint32_t value : {std::uint32_t(world.setTime), std::uint32_t(world.minute), world.weather})
        for (unsigned i = 0; i < 4; ++i) t.payload.push_back(std::uint8_t(value >> (8 * i)));
    if (at != tracks.end()) *at = std::move(t);
    else {
        if (tracks.size() >= 128) throw std::invalid_argument("Too many edit tracks.");
        tracks.push_back(std::move(t));
    }
}
// A missing track of a project's clip inherits the clip's own. False leaves `world` as it is.
inline bool read_world(const std::vector<Track>& tracks, ClipWorld& world) {
    for (const auto& t : tracks) {
        if (t.tag != world_edit_tag) continue;
        if (t.version != 1 || t.payload.size() != 12) throw std::invalid_argument("Unsupported time and weather track.");
        std::uint32_t value[3]{};
        for (unsigned i = 0; i < 12; ++i) value[i / 4] |= std::uint32_t(t.payload[i]) << (8 * (i % 4));
        if (value[0] > 1 || value[1] >= std::uint32_t(day_minutes))
            throw std::invalid_argument("Invalid time and weather track.");
        world = {value[0] != 0, std::int32_t(value[1]), value[2]};
        return true;
    }
    return false;
}
}
namespace replay::tracks {
inline std::int64_t day_ms(const world::Clock& c) noexcept {
    return ((std::int64_t(c.hour) * 60 + c.minute) * 60 + c.second) * 1000 + c.millisecond;
}
// `first` is the clock at the start of the recording. The time chosen counts from there and
// runs on as it did when it was recorded; the date stays.
template<class Frame>
void apply_world(Frame& frame, const format::ClipWorld& world, const std::optional<world::Clock>& first) {
    constexpr std::int64_t day = 24ll * 60 * 60 * 1000;
    if (world.setTime) {
        const std::int64_t run = frame.world.clock && first ? day_ms(*frame.world.clock) - day_ms(*first) : 0;
        const std::int64_t at = (((std::int64_t(world.minute) * 60000 + run) % day) + day) % day;
        world::Clock c = frame.world.clock ? *frame.world.clock : world::Clock{1, 15, 5, 2026, 0, 0, 0, 0};
        c.hour = std::int32_t(at / 3600000);
        c.minute = std::int32_t(at / 60000 % 60);
        c.second = std::int32_t(at / 1000 % 60);
        c.millisecond = std::int32_t(at % 1000);
        frame.world.clock = c;
    }
    if (world.weather) {
        frame.weather_from = frame.weather_to = world.weather;
        frame.weather_blend = 0.f;
    }
}
// The title knows its weathers by the hash of a name.
inline constexpr std::uint32_t weather_hash(const char* name) noexcept {
    std::uint32_t h = 0;
    for (; *name; ++name) { h += std::uint8_t(*name); h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}
struct WeatherName { const char* name; const char* key; const char* label; };
inline constexpr WeatherName weather_names[] = {
    {"sunny", "weather.sunny", "Sunny"},
    {"highpressure", "weather.highpressure", "Clear"},
    {"clouds", "weather.clouds", "Cloudy"},
    {"overcast", "weather.overcast", "Overcast"},
    {"overcastdark", "weather.overcastdark", "Dark overcast"},
    {"misty", "weather.misty", "Mist"},
    {"fog", "weather.fog", "Fog"},
    {"drizzle", "weather.drizzle", "Drizzle"},
    {"shower", "weather.shower", "Showers"},
    {"rain", "weather.rain", "Rain"},
    {"thunder", "weather.thunder", "Thunder"},
    {"thunderstorm", "weather.thunderstorm", "Thunderstorm"},
    {"hurricane", "weather.hurricane", "Hurricane"},
    {"hail", "weather.hail", "Hail"},
    {"sleet", "weather.sleet", "Sleet"},
    {"snowlight", "weather.snowlight", "Light snow"},
    {"snow", "weather.snow", "Snow"},
    {"snowclearing", "weather.snowclearing", "Snow clearing"},
    {"blizzard", "weather.blizzard", "Blizzard"},
    {"groundblizzard", "weather.groundblizzard", "Ground blizzard"},
    {"whiteout", "weather.whiteout", "Whiteout"},
    {"sandstorm", "weather.sandstorm", "Sandstorm"},
};
inline const WeatherName* weather_name(std::uint32_t hash) noexcept {
    for (const auto& w : weather_names) if (weather_hash(w.name) == hash) return &w;
    return nullptr;
}
}
