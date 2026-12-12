// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace replay::world {
// The host must copy exactly size bytes or return false. RVAs belong to the title.
struct Memory {
    void* context;
    bool (*copy)(void*, std::uint32_t rva, void* out, std::size_t size);
};

struct Clock {
    std::int32_t weekday, day, month_zero_based, year, hour, minute, second, millisecond;
};

struct Weather {
    std::int32_t season_set, cycle, forced_type, transition_from, transition_target;
    bool frozen;
};

struct Sample {
    std::optional<Clock> clock;
    std::optional<Weather> weather;
};

class Reader {
public:
    // Bind once per title mapping, after host initialization. Rebind on reload.
    static Reader bind(Memory, std::string_view title_blake3);
    Sample capture(bool confirmed_local_single_player) const;
private:
    Memory memory_{};
    bool clock_supported_ = false;
    bool weather_supported_ = false;
};
}
