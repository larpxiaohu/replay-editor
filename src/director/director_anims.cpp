// SPDX-License-Identifier: GPL-3.0-only
#include "replay/director_anims.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <sstream>
#include <system_error>

namespace replay::director {

namespace {
constexpr std::size_t max_dictionaries = 1u << 18;
constexpr std::uint32_t max_clips = 4096;
constexpr std::size_t max_own = 200;

// Names of the kind this family of games has used for its clips. Which of them this game
// has is found out while it runs; what is missing is shown as missing.
constexpr AnimCandidate idle[] = {
    {"amb@world_human_hang_out_street@male_a@idle_a", "idle_a"},
    {"amb@world_human_hang_out_street@male_b@base", "base"},
    {"amb@world_human_stand_impatient@male@no_sign@base", "base"},
    {"move_m@generic", "idle"},
    {"move_f@generic", "idle"},
};
constexpr AnimCandidate armsCrossed[] = {
    {"amb@world_human_hang_out_street@female_arms_crossed@base", "base"},
    {"amb@world_human_hang_out_street@female_arms_crossed@idle_a", "idle_a"},
    {"amb@world_human_hang_out_street@male_c@base", "base"},
};
constexpr AnimCandidate talk[] = {
    {"missfbi3_party_d", "stand_talk_loop_a_male1"},
    {"gestures@m@standing@casual", "gesture_easy_now"},
    {"gestures@m@standing@casual", "gesture_what_hard"},
    {"gestures@f@standing@casual", "gesture_easy_now"},
    {"special_ped@jessie@monologue_1@monologue_1c", "jessie_ig_1_p1_heydudes555_773"},
};
constexpr AnimCandidate sitChair[] = {
    {"amb@prop_human_seat_chair@male@generic@base", "base"},
    {"amb@prop_human_seat_chair_mp@male@generic@base", "base"},
    {"timetable@ron@ig_3_couch", "base"},
    {"timetable@reunited@ig_10", "base_amanda"},
};
constexpr AnimCandidate sitGround[] = {
    {"amb@world_human_picnic@male@base", "base"},
    {"amb@world_human_picnic@female@base", "base"},
    {"amb@world_human_stupor@male@base", "base"},
};
constexpr AnimCandidate lean[] = {
    {"amb@world_human_leaning@male@wall@back@foot_up@base", "base"},
    {"amb@world_human_leaning@male@wall@back@hands_together@base", "base"},
    {"amb@world_human_leaning@male@wall@back@legs_crossed@base", "base"},
    {"amb@world_human_leaning@female@wall@back@hand_up@base", "base"},
};
constexpr AnimCandidate smoke[] = {
    {"amb@world_human_smoking@male@male_a@base", "base"},
    {"amb@world_human_smoking@male@male_b@base", "base"},
    {"amb@world_human_smoking@female@base", "base"},
    {"amb@world_human_aa_smoke@male@idle_a", "idle_a"},
};
constexpr AnimCandidate phoneCall[] = {
    {"cellphone@", "cellphone_call_listen_base"},
    {"amb@world_human_stand_mobile@male@standing@call@base", "base"},
    {"cellphone@female", "cellphone_call_listen_base"},
};
constexpr AnimCandidate phoneText[] = {
    {"cellphone@", "cellphone_text_read_base"},
    {"amb@world_human_stand_mobile@male@text@base", "base"},
    {"amb@world_human_stand_mobile@female@text@base", "base"},
};
constexpr AnimCandidate film[] = {
    {"amb@world_human_mobile_film_shocking@male@base", "base"},
    {"amb@world_human_mobile_film_shocking@female@base", "base"},
};
constexpr AnimCandidate drink[] = {
    {"amb@world_human_drinking@coffee@male@base", "base"},
    {"amb@world_human_drinking@beer@male@base", "base"},
    {"amb@world_human_drinking@beer@female@base", "base"},
};
constexpr AnimCandidate dance[] = {
    {"anim@amb@nightclub@dancers@crowddance_facedj@", "hi_dance_facedj_09_v1_male^1"},
    {"anim@amb@nightclub@mini@dance@dance_solo@male@var_a@", "med_center"},
    {"amb@world_human_partying@female@partying_beer@base", "base"},
    {"amb@world_human_strip_watch_stand@male_a@base", "base"},
    {"mini@strip_club@private_dance@part1", "priv_dance_p1"},
};
constexpr AnimCandidate cheer[] = {
    {"amb@world_human_cheering@male_a", "base"},
    {"amb@world_human_cheering@female_a", "base"},
};
constexpr AnimCandidate wave[] = {
    {"friends@frj@ig_1", "wave_a"},
    {"anim@mp_player_intcelebrationmale@wave", "wave"},
    {"anim@mp_player_intcelebrationfemale@wave", "wave"},
    {"friends@frj@ig_1", "wave_b"},
};
constexpr AnimCandidate handsUp[] = {
    {"random@mugging3", "handsup_standing_base"},
    {"missminuteman_1ig_2", "handsup_base"},
    {"ped", "handsup_base"},
    {"random@arrests", "idle_2_hands_up"},
};
constexpr AnimCandidate aim[] = {
    {"combat@aim_variations@1h@gang", "aim_variation_a"},
    {"weapons@pistol@", "aim_med_loop"},
    {"weapons@pistol_1h@gang", "aim_med_loop"},
};
constexpr AnimCandidate cower[] = {
    {"amb@code_human_cower@male@base", "base"},
    {"amb@code_human_cower@female@base", "base"},
    {"amb@code_human_cower_stand@male@base", "base"},
};
constexpr AnimCandidate pushUps[] = {
    {"amb@world_human_push_ups@male@base", "base"},
    {"amb@world_human_push_ups@male@idle_a", "idle_a"},
};

constexpr AnimPreset presets[] = {
    {"idle", "director.anim.idle", "Stand", true, idle, std::size(idle)},
    {"arms", "director.anim.arms", "Arms crossed", true, armsCrossed, std::size(armsCrossed)},
    {"talk", "director.anim.talk", "Talk", true, talk, std::size(talk)},
    {"sit", "director.anim.sit", "Sit on a chair", true, sitChair, std::size(sitChair)},
    {"ground", "director.anim.ground", "Sit on the ground", true, sitGround, std::size(sitGround)},
    {"lean", "director.anim.lean", "Lean on a wall", true, lean, std::size(lean)},
    {"smoke", "director.anim.smoke", "Smoke", true, smoke, std::size(smoke)},
    {"phone", "director.anim.phone", "On the phone", true, phoneCall, std::size(phoneCall)},
    {"text", "director.anim.text", "Read the phone", true, phoneText, std::size(phoneText)},
    {"film", "director.anim.film", "Film with the phone", true, film, std::size(film)},
    {"drink", "director.anim.drink", "Drink", true, drink, std::size(drink)},
    {"dance", "director.anim.dance", "Dance", true, dance, std::size(dance)},
    {"cheer", "director.anim.cheer", "Cheer", true, cheer, std::size(cheer)},
    {"wave", "director.anim.wave", "Wave", false, wave, std::size(wave)},
    {"handsup", "director.anim.handsup", "Hands up", true, handsUp, std::size(handsUp)},
    {"aim", "director.anim.aim", "Aim", true, aim, std::size(aim)},
    {"cower", "director.anim.cower", "Cower", true, cower, std::size(cower)},
    {"pushups", "director.anim.pushups", "Push-ups", true, pushUps, std::size(pushUps)},
};

std::string hex32(std::uint32_t v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "0x" << std::hex << std::setw(8) << std::setfill('0') << v;
    return out.str();
}

std::filesystem::path own_file(const std::filesystem::path& root) {
    return director_directory(root) / "animations.txt";
}

// One line of the player's list: no bars, no line ends, at most 60 bytes, never half a letter.
std::string clean_label(std::string_view raw) {
    std::string out;
    for (const char c : raw) {
        if (static_cast<unsigned char>(c) < 0x20 || c == '|') continue;
        out.push_back(c);
    }
    if (out.size() > 60) {
        std::size_t n = 60;
        while (n > 0 && (static_cast<unsigned char>(out[n]) & 0xC0) == 0x80) --n;
        out.resize(n);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

bool has_function(const XiaohuModApiV4* api, std::size_t end, std::uint32_t capability) noexcept {
    return api && api->prefix.prefix.prefix.size >= end &&
           (api->scene_capabilities & capability) != 0;
}
} // namespace

std::uint32_t anim_hash(std::string_view name) noexcept {
    std::uint32_t h = 0;
    for (char c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        h += static_cast<unsigned char>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool parse_anim_token(std::string_view token, std::uint32_t& hash) noexcept {
    if (token.empty() || token.size() > 200) return false;
    if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        std::uint32_t v = 0;
        const char* end = token.data() + token.size();
        const auto r = std::from_chars(token.data() + 2, end, v, 16);
        if (r.ec != std::errc{} || r.ptr != end || v == 0) return false;
        hash = v;
        return true;
    }
    for (const char c : token) {
        if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7F) return false;
    }
    hash = anim_hash(token);
    return hash != 0;
}

const AnimPreset* anim_presets(std::size_t& count) noexcept {
    count = std::size(presets);
    return presets;
}

bool anim_api_supported(const XiaohuModApiV4* api) noexcept {
    constexpr std::size_t end =
        offsetof(XiaohuModApiV4, puppet_clip_status) + sizeof(XiaohuModApiV4::puppet_clip_status);
    return has_function(api, end, XIAOHU_SCENE_PUPPET_ANIM) &&
           api->puppet_play_clip && api->puppet_stop_clip && api->puppet_clip_status;
}

bool anim_catalogue_supported(const XiaohuModApiV4* api) noexcept {
    constexpr std::size_t end =
        offsetof(XiaohuModApiV4, anim_list_clips) + sizeof(XiaohuModApiV4::anim_list_clips);
    return has_function(api, end, XIAOHU_SCENE_ANIM_CATALOGUE) &&
           api->anim_dict_exists && api->anim_list_dicts && api->anim_list_clips;
}

AnimCatalogue::AnimCatalogue() {
    for (const auto& p : presets) {
        AnimChoice c{};
        c.id = p.id;
        c.textKey = p.textKey;
        c.label = p.fallback;
        c.loop = p.loop;
        choices_.push_back(std::move(c));
    }
}

void AnimCatalogue::set_api(const XiaohuModApiV4* api) noexcept {
    if (api == api_) return;
    api_ = api;
    resolved_ = false;
    asking_ = 0;
    dicts_.clear();
    queue_.clear();
    listed_.clear();
    browse_ = {};
    for (auto& c : choices_) {
        c.availability = AnimAvailability::unknown;
        if (!c.own) c.dictHash = c.clipHash = 0;
    }
}

const AnimChoice* AnimCatalogue::find(std::string_view id) const noexcept {
    for (const auto& c : choices_) {
        if (!c.id.empty() ? c.id == id : c.label == id) return &c;
    }
    return nullptr;
}

void AnimCatalogue::browse(std::uint32_t dictHash) {
    want();
    browse_ = {};
    browse_.dictHash = dictHash;
    if (!dictHash) return;
    if (const auto it = listed_.find(dictHash); it != listed_.end()) {
        browse_.refusal = it->second.refusal;
        browse_.clips = it->second.clips;
        return;
    }
    browse_.loading = true;
    queue_.erase(std::remove(queue_.begin(), queue_.end(), dictHash), queue_.end());
    // The host drops the group it was loading and takes this one: the other waits its turn.
    if (asking_ && asking_ != dictHash) queue_.push_front(asking_);
    queue_.push_front(dictHash);
    asking_ = 0;
}

void AnimCatalogue::tick() {
    if (!wanted_ || !supported()) return;
    if (dicts_.empty()) {
        const std::uint32_t total = api_->anim_list_dicts(nullptr, 0);
        if (total == 0 || total > max_dictionaries) return;
        std::vector<std::uint32_t> all(total);
        const std::uint32_t got = api_->anim_list_dicts(all.data(), total);
        all.resize(std::min(got, total));
        std::sort(all.begin(), all.end());
        dicts_ = std::move(all);
        return;
    }
    if (!resolved_) {
        // Which groups are worth a look: the presets' and the player's own.
        const auto here = [&](std::uint32_t d) {
            return std::binary_search(dicts_.begin(), dicts_.end(), d);
        };
        const auto enqueue = [&](std::uint32_t d) {
            if (here(d) && listed_.find(d) == listed_.end() &&
                std::find(queue_.begin(), queue_.end(), d) == queue_.end())
                queue_.push_back(d);
        };
        for (const auto& p : presets)
            for (std::size_t i = 0; i < p.candidateCount; ++i) enqueue(anim_hash(p.candidates[i].dict));
        for (const auto& c : choices_)
            if (c.own) enqueue(c.dictHash);
        resolved_ = true;
        resolve();
        return;
    }
    if (!asking_) {
        if (queue_.empty()) return;
        asking_ = queue_.front();
        queue_.pop_front();
    }
    std::uint32_t total = 0;
    const std::int32_t state = api_->anim_list_clips(asking_, nullptr, 0, &total);
    if (state == 0) return;
    Listed done{};
    if (state < 0) {
        done.refusal = static_cast<std::uint32_t>(-state);
    } else {
        std::vector<XiaohuAnimClipInfo> found(std::min(total, max_clips));
        if (!found.empty() &&
            api_->anim_list_clips(asking_, found.data(), static_cast<std::uint32_t>(found.size()), &total) != 1)
            return;
        done.clips.reserve(found.size());
        for (const auto& f : found) {
            AnimClip c{};
            c.hash = f.clip_hash;
            c.lengthSeconds = std::isfinite(f.length_s) ? std::clamp(f.length_s, 0.0f, 3600.0f) : 0.0f;
            c.name.assign(f.name, strnlen(f.name, sizeof(f.name)));
            done.clips.push_back(std::move(c));
        }
        std::sort(done.clips.begin(), done.clips.end(), [](const AnimClip& a, const AnimClip& b) {
            return a.name != b.name ? a.name < b.name : a.hash < b.hash;
        });
    }
    if (browse_.dictHash == asking_) {
        browse_.loading = false;
        browse_.refusal = done.refusal;
        browse_.clips = done.clips;
    }
    listed_[asking_] = std::move(done);
    asking_ = 0;
    resolve();
}

void AnimCatalogue::resolve() {
    // unknown: nobody knows yet; missing: every place has been looked at.
    const auto look = [&](std::uint32_t dict, std::uint32_t clip, float& length) {
        if (!std::binary_search(dicts_.begin(), dicts_.end(), dict)) return AnimAvailability::missing;
        const auto it = listed_.find(dict);
        if (it == listed_.end()) return AnimAvailability::checking;
        for (const auto& c : it->second.clips) {
            if (c.hash == clip) {
                length = c.lengthSeconds;
                return AnimAvailability::available;
            }
        }
        return AnimAvailability::missing;
    };
    for (auto& choice : choices_) {
        if (choice.own) {
            choice.availability = look(choice.dictHash, choice.clipHash, choice.lengthSeconds);
            continue;
        }
        const auto preset = std::find_if(std::begin(presets), std::end(presets),
                                         [&](const AnimPreset& p) { return choice.id == p.id; });
        choice.availability = AnimAvailability::missing;
        choice.dictHash = choice.clipHash = 0;
        for (std::size_t i = 0; i < preset->candidateCount; ++i) {
            const auto& c = preset->candidates[i];
            const std::uint32_t dict = anim_hash(c.dict), clip = anim_hash(c.clip);
            const auto a = look(dict, clip, choice.lengthSeconds);
            if (a == AnimAvailability::missing) continue;
            choice.availability = a;
            if (a == AnimAvailability::available) {
                choice.dictHash = dict;
                choice.clipHash = clip;
            }
            break; // the best place first: wait for its answer
        }
    }
}

bool AnimCatalogue::load_own(const std::filesystem::path& root, std::string& error) {
    choices_.erase(std::remove_if(choices_.begin(), choices_.end(),
                                  [](const AnimChoice& c) { return c.own; }),
                   choices_.end());
    std::error_code ec;
    const auto path = own_file(root);
    if (!std::filesystem::exists(path, ec)) return true;
    if (std::filesystem::file_size(path, ec) > 64 * 1024 || ec) {
        error = "The list of own animations is too large.";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    std::string line;
    std::size_t kept = 0;
    // A line that makes no sense is left out; the others still count.
    while (kept < max_own && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::istringstream parts(line);
        for (std::string p; std::getline(parts, p, '|');) f.push_back(p);
        AnimChoice c{};
        c.own = true;
        if (f.size() != 4 || (c.label = clean_label(f[0])).empty() ||
            !parse_anim_token(f[1], c.dictHash) || !parse_anim_token(f[2], c.clipHash))
            continue;
        c.loop = f[3] != "0";
        choices_.push_back(std::move(c));
        ++kept;
    }
    resolved_ = false;
    return true;
}

bool AnimCatalogue::save_own(const std::filesystem::path& root, std::string& error) const {
    std::error_code ec;
    std::filesystem::create_directories(director_directory(root), ec);
    const auto path = own_file(root);
    auto part = path;
    part += ".tmp";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << "# name|group|animation|repeat\n";
        for (const auto& c : choices_) {
            if (c.own)
                out << c.label << '|' << hex32(c.dictHash) << '|' << hex32(c.clipHash) << '|'
                    << (c.loop ? 1 : 0) << '\n';
        }
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(part, ec);
            error = "Could not write the list of own animations.";
            return false;
        }
    }
    std::filesystem::rename(part, path, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        error = "Could not write the list of own animations.";
        return false;
    }
    return true;
}

bool AnimCatalogue::keep(const std::filesystem::path& root, std::string_view label,
                         std::uint32_t dictHash, std::uint32_t clipHash, float lengthSeconds,
                         bool loop, std::string& error) {
    if (!dictHash || !clipHash) {
        error = "Choose an animation first.";
        return false;
    }
    std::string name = clean_label(label);
    if (name.empty()) name = hex32(dictHash) + "/" + hex32(clipHash);
    for (auto& c : choices_) {
        if (c.own && c.dictHash == dictHash && c.clipHash == clipHash) {
            const AnimChoice before = c;
            c.label = name;
            c.loop = loop;
            if (save_own(root, error)) return true;
            c = before;
            return false;
        }
    }
    if (std::count_if(choices_.begin(), choices_.end(), [](const AnimChoice& c) { return c.own; }) >=
        static_cast<std::ptrdiff_t>(max_own)) {
        error = "The list of own animations is full.";
        return false;
    }
    AnimChoice c{};
    c.label = std::move(name);
    c.dictHash = dictHash;
    c.clipHash = clipHash;
    c.lengthSeconds = lengthSeconds;
    c.loop = loop;
    c.own = true;
    c.availability = AnimAvailability::available;
    choices_.push_back(std::move(c));
    if (save_own(root, error)) return true;
    choices_.pop_back();
    return false;
}

bool AnimCatalogue::forget(const std::filesystem::path& root, std::uint32_t dictHash,
                           std::uint32_t clipHash, std::string& error) {
    const auto end = std::remove_if(choices_.begin(), choices_.end(), [&](const AnimChoice& c) {
        return c.own && c.dictHash == dictHash && c.clipHash == clipHash;
    });
    if (end == choices_.end()) return false;
    choices_.erase(end, choices_.end());
    return save_own(root, error);
}

bool AnimCatalogue::write_report(const std::filesystem::path& path, std::string& error) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.imbue(std::locale::classic());
    out << "# animations of this game: groups=" << dicts_.size() << " read=" << listed_.size() << '\n';
    for (const auto& c : choices_) {
        const char* state = c.availability == AnimAvailability::available ? "yes"
            : c.availability == AnimAvailability::missing ? "no" : "?";
        out << "choice " << (c.id.empty() ? c.label : c.id) << ' ' << state << ' ' << hex32(c.dictHash)
            << ' ' << hex32(c.clipHash) << ' ' << c.lengthSeconds << '\n';
    }
    for (const auto& [dict, l] : listed_) {
        out << "group " << hex32(dict) << " clips=" << l.clips.size() << " refusal=" << l.refusal << '\n';
        for (const auto& c : l.clips)
            out << "clip " << hex32(c.hash) << ' ' << c.lengthSeconds << ' ' << c.name << '\n';
    }
    for (const auto d : dicts_) out << "dict " << hex32(d) << '\n';
    out.flush();
    if (!out) {
        error = "Could not write the report.";
        return false;
    }
    return true;
}

} // namespace replay::director
