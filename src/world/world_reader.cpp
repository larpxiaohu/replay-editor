// SPDX-License-Identifier: GPL-3.0-only
#include "replay/world_reader.hpp"
#include <array>
#include <cstring>

namespace replay::world {
namespace {
constexpr std::string_view build = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";
struct Reference {
    std::uint32_t instruction, target;
    std::array<std::uint8_t, 4> opcode;
    unsigned opcode_size;
    bool trailing_zero;
};
constexpr Reference clock_ref{0x2371038, 0xab5cdc0, {0xc5,0xfc,0x10,0x05}, 4, false};
constexpr Reference season{0x2370fa8, 0xab46548, {0x8b,0x05}, 2, false};
constexpr Reference cycle{0x2370fb5, 0xab4654c, {0x8b,0x15}, 2, false};
constexpr Reference forced{0x2370f9b, 0xab461cc, {0x83,0x3d}, 2, true};
constexpr Reference frozen{0x2370f62, 0xab461d0, {0x80,0x3d}, 2, true};
constexpr Reference origin{0x2370976, 0xab461e8, {0x8b,0x05}, 2, false};
constexpr Reference target{0x2371b69, 0xab461b0, {0x8b,0x0d}, 2, false};

bool matches(Memory m, const Reference& ref) {
    std::uint8_t bytes[9]{};
    const unsigned length = ref.opcode_size + 4 + unsigned(ref.trailing_zero);
    if (!m.copy(m.context, ref.instruction, bytes, length) ||
        std::memcmp(bytes, ref.opcode.data(), ref.opcode_size) != 0 ||
        (ref.trailing_zero && bytes[length - 1] != 0)) return false;
    std::int32_t displacement{};
    std::memcpy(&displacement, bytes + ref.opcode_size, sizeof(displacement));
    return std::int64_t(ref.instruction) + length + displacement == ref.target;
}

bool read_weather(Memory m, Weather& w) {
    // Two bounded copies. No heap pointers escape the title.
    std::array<std::uint8_t, origin.target - target.target + 4> controls{};
    std::array<std::int32_t, 2> schedule{};
    if (!m.copy(m.context, target.target, controls.data(), controls.size()) ||
        !m.copy(m.context, season.target, schedule.data(), sizeof(schedule))) return false;
    auto value = [&](Reference ref) {
        std::int32_t v{};
        std::memcpy(&v, controls.data() + (ref.target - target.target), sizeof(v));
        return v;
    };
    w = {schedule[0], schedule[1], value(forced), value(origin), value(target),
         controls[frozen.target - target.target] != 0};
    return w.season_set >= 0 && w.cycle >= 0 && w.forced_type >= -1 &&
           w.transition_from >= -1 && w.transition_target >= -1;
}
}

Reader Reader::bind(Memory memory, std::string_view title_blake3) {
    Reader reader;
    if (!memory.copy || title_blake3 != build) return reader;
    reader.memory_ = memory;
    reader.clock_supported_ = matches(memory, clock_ref);
    reader.weather_supported_ = true;
    for (const auto ref : {season, cycle, forced, frozen, origin, target})
        if (!matches(memory, ref)) reader.weather_supported_ = false;
    return reader;
}

Sample Reader::capture(bool local) const {
    Sample sample;
    if (!local) return sample;
    if (clock_supported_) {
        static_assert(sizeof(Clock) == 32);
        Clock c{};
        Clock repeat{};
        if (memory_.copy(memory_.context, clock_ref.target, &c, sizeof(c)) &&
            memory_.copy(memory_.context, clock_ref.target, &repeat, sizeof(repeat)) &&
            std::memcmp(&c, &repeat, sizeof(c)) == 0 &&
            c.year >= 1901 && c.year < 2600 && c.month_zero_based >= 0 && c.month_zero_based < 12 &&
            c.day >= 1 && c.day <= 31 && c.hour >= 0 && c.hour < 24 &&
            c.minute >= 0 && c.minute < 60 && c.second >= 0 && c.second < 60 &&
            c.millisecond >= 0 && c.millisecond < 1000) sample.clock = c;
    }
    if (weather_supported_) {
        Weather w{}, repeat{};
        if (read_weather(memory_, w) && read_weather(memory_, repeat) &&
            w.season_set == repeat.season_set && w.cycle == repeat.cycle &&
            w.forced_type == repeat.forced_type && w.frozen == repeat.frozen &&
            w.transition_from == repeat.transition_from &&
            w.transition_target == repeat.transition_target) sample.weather = w;
    }
    return sample;
}
}
