// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/anim_refusal.hpp"
#include "replay/director.hpp"
#include "xiaohu_mod_api_v4.h"
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// The game's own animations for Director actors. Nothing here is a promise: a clip is offered
// as "in this game" only after the host has found its dictionary and the clip inside it.
namespace replay::director {

// Jenkins one-at-a-time hash of the lower-case name, as the game keeps its names.
std::uint32_t anim_hash(std::string_view name) noexcept;
// "0x1234abcd" is taken as the number itself, everything else as a name.
bool parse_anim_token(std::string_view token, std::uint32_t& hash) noexcept;

// Hashes, not names: the game gives up the names of its animations, but not those of their groups.
struct AnimCandidate {
    std::uint32_t dict;
    std::uint32_t clip;
};
// One thing a person can do, with every place where the game may keep it, best first.
struct AnimPreset {
    const char* id;       // for scripts and files: "wave"
    const char* textKey;  // "director.anim.wave"
    const char* fallback; // "Wave"
    bool loop;
    const AnimCandidate* candidates;
    std::size_t candidateCount;
};
const AnimPreset* anim_presets(std::size_t& count) noexcept;

enum class AnimAvailability : std::uint8_t { unknown, checking, available, missing };

struct AnimChoice {
    std::string id;      // preset id, empty for the player's own
    std::string textKey; // empty for the player's own
    std::string label;
    std::uint32_t dictHash{};
    std::uint32_t clipHash{};
    float lengthSeconds{};
    bool loop{true};
    bool own{};
    AnimAvailability availability{AnimAvailability::unknown};
};

struct AnimClip {
    std::uint32_t hash{};
    float lengthSeconds{};
    std::string name; // empty when the game kept none
};

struct AnimBrowse {
    std::uint32_t dictHash{};
    bool loading{};
    std::uint32_t refusal{};
    std::vector<AnimClip> clips;
};

bool anim_api_supported(const XiaohuModApiV4* api) noexcept;
bool anim_catalogue_supported(const XiaohuModApiV4* api) noexcept;

class AnimCatalogue {
public:
    AnimCatalogue();

    void set_api(const XiaohuModApiV4* api) noexcept;
    bool supported() const noexcept { return anim_catalogue_supported(api_); }

    // Nothing is asked of the host before the first want(), and never more than one
    // question per tick after it.
    void want() noexcept { wanted_ = true; }
    void tick();
    // Every preset has been looked for.
    bool settled() const noexcept { return resolved_ && queue_.empty() && !asking_; }

    const std::vector<AnimChoice>& choices() const noexcept { return choices_; }
    const AnimChoice* find(std::string_view id) const noexcept;
    const std::vector<std::uint32_t>& dictionaries() const noexcept { return dicts_; }

    void browse(std::uint32_t dictHash);
    const AnimBrowse& browsing() const noexcept { return browse_; }

    // The player's own list, <root>/director/animations.txt.
    bool load_own(const std::filesystem::path& root, std::string& error);
    bool keep(const std::filesystem::path& root, std::string_view label, std::uint32_t dictHash,
              std::uint32_t clipHash, float lengthSeconds, bool loop, std::string& error);
    bool forget(const std::filesystem::path& root, std::uint32_t dictHash,
                std::uint32_t clipHash, std::string& error);

    // Everything known, as text: for finding out which names this game has.
    bool write_report(const std::filesystem::path& path, std::string& error) const;

private:
    struct Listed {
        std::uint32_t refusal{};
        std::vector<AnimClip> clips;
    };
    void resolve();
    bool save_own(const std::filesystem::path& root, std::string& error) const;

    const XiaohuModApiV4* api_{};
    bool wanted_{};
    bool resolved_{};
    std::uint32_t asking_{};
    std::vector<std::uint32_t> dicts_;
    std::deque<std::uint32_t> queue_;
    std::map<std::uint32_t, Listed> listed_;
    std::vector<AnimChoice> choices_;
    AnimBrowse browse_;
};

} // namespace replay::director
