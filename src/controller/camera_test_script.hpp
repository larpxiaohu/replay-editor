// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/overlay_track.hpp"
#include "replay/clip_world.hpp"
#include "replay/export_preset.hpp"
#include "replay/look.hpp"
#include "replay/settings.hpp"
#include "replay_editor/film_moves.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace replay::controller {
struct CameraTestCommand {
    enum Kind {
        on,
        move,
        off,
        record_start,
        record_stop,
        record_save,
    record_stats,
        editor_on,
        editor_off,
        editor_page,
        clip_open_latest,
        clip_reopen,
        play,
        pause,
        seek,
        scrub,
        step,
        project_new,
        project_append_latest,
        project_save,
        project_reopen,
        segment_open,
        segment_trim,
        segment_split,
        segment_duplicate,
        segment_move,
        marker_add,
        cue_title,
        cue_fade,
        cue_dissolve,
        music_add,
        music_duck,
        export_clip,
        export_project,
        export_cancel,
        export_still,
        export_wait,
        settings_set,
        settings_readback,
        still_save,
        movies_list,
        audio_lanes,
        look,
        dolly_add,
        dolly_export,
        dolly_world,
        dolly_length,
        scene_enter,
        scene_seek,
        scene_play,
        scene_pause,
        scene_exit,
        scene_export,
        scene_still,
        marker3d_add,
        shot_add,
        actor_list,
        actor_pick,
        segment_mode,
        export_options,
        filter_set,
        world_set,
        cue_transition,
        help_toggle,
        first_use,
        film,
        edit_undo,
        edit_redo,
        project_rename,
        clip_thumbnail,
        director_new,
        director_cast,
        director_place,
        director_heading,
        director_pose,
        director_appearance,
        director_weather,
        director_time,
        director_validate,
        director_save,
        director_load,
        director_rehearse,
        director_action,
        director_cut,
        director_teardown,
        director_anim,
        director_anim_report,
        director_turn,
        director_snap,
        director_attach,
        director_remove,
        director_pick
    } kind{};
    uint64_t frame{};
    std::array<float,4> delta{};
    double value{};
    double value2{};
    int32_t intArg{};
    uint64_t u64Arg{}, u64Arg2{};
    uint32_t u32Arg{}, u32Arg2{};
    uint32_t beginMs{}, endMs{}, durationMs{}, fadeInMs{}, fadeOutMs{}, gainPercent{100};
    format::CueKind cueKind{format::CueKind::title};
    format::CueStyle cueStyle{};
    bool flag{};
    bool hasHeadingArg{}, hasTimeArg{};
    std::string key;
    std::string text;
    std::string blendArg;
    std::string boneArg;
    std::string shakePresetArg;
    double speedArg{100.0}, fovArg{60.0}, focusArg{-1.0}, dofArg{0.0}, shakeArg{0.0}, shakeHzArg{6.0}, distArg{3.0}, yawArg{0.0}, pitchArg{0.0};
    uint32_t shakeSeedArg{0};
    bool hasPosArg{};
    std::array<float,3> posArg{};
    std::array<std::string,3> paths{};
    int32_t optCodec{-1}, optPreset{-1}, optQuality{-1}, optBlur{-1}, optLetterbox{-1}, optGrain{-1}, optChapters{-1}, optSpeed{-1}, optSettle{-1};
    fx::Grade gradeArg{};
    format::ClipWorld worldArg{};
};

inline bool camera_script_needs_v3(const std::vector<CameraTestCommand>& commands) {
    for (const auto& cmd : commands) {
        if (cmd.kind == CameraTestCommand::on ||
            cmd.kind == CameraTestCommand::move ||
            cmd.kind == CameraTestCommand::off ||
            cmd.kind == CameraTestCommand::look ||
            cmd.kind == CameraTestCommand::dolly_add ||
            cmd.kind == CameraTestCommand::dolly_export ||
            cmd.kind == CameraTestCommand::dolly_world ||
            cmd.kind == CameraTestCommand::dolly_length)
            return true;
    }
    return false;
}

inline const char* camera_script_verb(CameraTestCommand::Kind kind) {
    switch (kind) {
    case CameraTestCommand::on: return "on";
    case CameraTestCommand::move: return "move";
    case CameraTestCommand::off: return "off";
    case CameraTestCommand::record_start: return "record start";
    case CameraTestCommand::record_stop: return "record stop";
    case CameraTestCommand::record_save: return "record save";
    case CameraTestCommand::record_stats: return "record stats";
    case CameraTestCommand::editor_on: return "editor on";
    case CameraTestCommand::editor_off: return "editor off";
    case CameraTestCommand::editor_page: return "editor page";
    case CameraTestCommand::clip_open_latest: return "clip open_latest";
    case CameraTestCommand::clip_reopen: return "clip reopen";
    case CameraTestCommand::play: return "play";
    case CameraTestCommand::pause: return "pause";
    case CameraTestCommand::seek: return "seek";
    case CameraTestCommand::scrub: return "scrub";
    case CameraTestCommand::step: return "step";
    case CameraTestCommand::project_new: return "project new";
    case CameraTestCommand::project_append_latest: return "project append_latest";
    case CameraTestCommand::project_save: return "project save";
    case CameraTestCommand::project_reopen: return "project reopen";
    case CameraTestCommand::segment_open: return "segment open";
    case CameraTestCommand::segment_trim: return "segment trim";
    case CameraTestCommand::segment_split: return "segment split";
    case CameraTestCommand::segment_duplicate: return "segment duplicate";
    case CameraTestCommand::segment_move: return "segment move";
    case CameraTestCommand::marker_add: return "marker add";
    case CameraTestCommand::cue_title: return "cue title";
    case CameraTestCommand::cue_fade: return "cue fade";
    case CameraTestCommand::cue_dissolve: return "cue dissolve";
    case CameraTestCommand::music_add: return "music add";
    case CameraTestCommand::music_duck: return "music duck";
    case CameraTestCommand::export_clip: return "export";
    case CameraTestCommand::export_project: return "export project";
    case CameraTestCommand::export_cancel: return "export cancel";
    case CameraTestCommand::export_still: return "export still";
    case CameraTestCommand::export_wait: return "export wait";
    case CameraTestCommand::settings_set: return "settings set";
    case CameraTestCommand::settings_readback: return "settings readback";
    case CameraTestCommand::still_save: return "still save";
    case CameraTestCommand::movies_list: return "movies list";
    case CameraTestCommand::audio_lanes: return "audio_lanes";
    case CameraTestCommand::look: return "look";
    case CameraTestCommand::dolly_add: return "dolly add";
    case CameraTestCommand::dolly_export: return "dolly export";
    case CameraTestCommand::dolly_world: return "dolly world";
    case CameraTestCommand::dolly_length: return "dolly length";
    case CameraTestCommand::scene_enter: return "scene enter";
    case CameraTestCommand::scene_seek: return "scene seek";
    case CameraTestCommand::scene_play: return "scene play";
    case CameraTestCommand::scene_pause: return "scene pause";
    case CameraTestCommand::scene_exit: return "scene exit";
    case CameraTestCommand::scene_export: return "scene export";
    case CameraTestCommand::scene_still: return "scene still";
    case CameraTestCommand::marker3d_add: return "marker3d add";
    case CameraTestCommand::shot_add: return "shot add";
    case CameraTestCommand::actor_list: return "actor list";
    case CameraTestCommand::actor_pick: return "actor pick";
    case CameraTestCommand::segment_mode: return "segment mode";
    case CameraTestCommand::export_options: return "export options";
    case CameraTestCommand::filter_set: return "filter set";
    case CameraTestCommand::world_set: return "world set";
    case CameraTestCommand::cue_transition: return "cue transition";
    case CameraTestCommand::help_toggle: return "help";
    case CameraTestCommand::first_use: return "first";
    case CameraTestCommand::film: return "film";
    case CameraTestCommand::edit_undo: return "edit undo";
    case CameraTestCommand::edit_redo: return "edit redo";
    case CameraTestCommand::project_rename: return "project rename";
    case CameraTestCommand::clip_thumbnail: return "clip thumbnail";
    case CameraTestCommand::director_new: return "director new";
    case CameraTestCommand::director_cast: return "director cast";
    case CameraTestCommand::director_place: return "director place";
    case CameraTestCommand::director_heading: return "director heading";
    case CameraTestCommand::director_pose: return "director pose";
    case CameraTestCommand::director_appearance: return "director appearance";
    case CameraTestCommand::director_weather: return "director weather";
    case CameraTestCommand::director_time: return "director time";
    case CameraTestCommand::director_validate: return "director validate";
    case CameraTestCommand::director_save: return "director save";
    case CameraTestCommand::director_load: return "director load";
    case CameraTestCommand::director_rehearse: return "director rehearse";
    case CameraTestCommand::director_action: return "director action";
    case CameraTestCommand::director_cut: return "director cut";
    case CameraTestCommand::director_teardown: return "director teardown";
    case CameraTestCommand::director_anim: return "director anim";
    case CameraTestCommand::director_anim_report: return "director animreport";
    case CameraTestCommand::director_turn: return "director turn";
    case CameraTestCommand::director_snap: return "director snap";
    case CameraTestCommand::director_attach: return "director attach";
    case CameraTestCommand::director_remove: return "director remove";
    case CameraTestCommand::director_pick: return "director pick";
    }
    return "unknown";
}

inline const char* camera_script_test_tag(CameraTestCommand::Kind kind) {
    switch (kind) {
    case CameraTestCommand::on: return "freecam_on";
    case CameraTestCommand::move: return "move";
    case CameraTestCommand::off: return "freecam_off";
    case CameraTestCommand::record_start: return "record_start";
    case CameraTestCommand::record_stop: return "record_stop";
    case CameraTestCommand::record_save: return "record_save";
    case CameraTestCommand::record_stats: return "record_stats";
    case CameraTestCommand::editor_on: return "editor_on";
    case CameraTestCommand::editor_off: return "editor_off";
    case CameraTestCommand::editor_page: return "editor_page";
    case CameraTestCommand::clip_open_latest: return "clip_open_latest";
    case CameraTestCommand::clip_reopen: return "clip_reopen";
    case CameraTestCommand::play: return "play";
    case CameraTestCommand::pause: return "pause";
    case CameraTestCommand::seek: return "seek";
    case CameraTestCommand::scrub: return "scrub";
    case CameraTestCommand::step: return "step";
    case CameraTestCommand::project_new: return "project_new";
    case CameraTestCommand::project_append_latest: return "project_append_latest";
    case CameraTestCommand::project_save: return "project_save";
    case CameraTestCommand::project_reopen: return "project_reopen";
    case CameraTestCommand::segment_open: return "segment_open";
    case CameraTestCommand::segment_trim: return "segment_trim";
    case CameraTestCommand::segment_split: return "segment_split";
    case CameraTestCommand::segment_duplicate: return "segment_duplicate";
    case CameraTestCommand::segment_move: return "segment_move";
    case CameraTestCommand::marker_add: return "marker_add";
    case CameraTestCommand::cue_title: return "cue_title";
    case CameraTestCommand::cue_fade: return "cue_fade";
    case CameraTestCommand::cue_dissolve: return "cue_dissolve";
    case CameraTestCommand::music_add: return "music_add";
    case CameraTestCommand::music_duck: return "music_duck";
    case CameraTestCommand::export_clip: return "export";
    case CameraTestCommand::export_project: return "export_project";
    case CameraTestCommand::export_cancel: return "export_cancel";
    case CameraTestCommand::export_still: return "export_still";
    case CameraTestCommand::export_wait: return "export_wait";
    case CameraTestCommand::settings_set: return "settings_set";
    case CameraTestCommand::settings_readback: return "settings_readback";
    case CameraTestCommand::still_save: return "still_save";
    case CameraTestCommand::movies_list: return "movies_list";
    case CameraTestCommand::audio_lanes: return "audio_lanes";
    case CameraTestCommand::look: return "look";
    case CameraTestCommand::dolly_add: return "dolly_add";
    case CameraTestCommand::dolly_export: return "dolly_export";
    case CameraTestCommand::dolly_world: return "dolly_world";
    case CameraTestCommand::dolly_length: return "dolly_length";
    case CameraTestCommand::scene_enter: return "scene_enter";
    case CameraTestCommand::scene_seek: return "scene_seek";
    case CameraTestCommand::scene_play: return "scene_play";
    case CameraTestCommand::scene_pause: return "scene_pause";
    case CameraTestCommand::scene_exit: return "scene_exit";
    case CameraTestCommand::scene_export: return "scene_export";
    case CameraTestCommand::scene_still: return "scene_still";
    case CameraTestCommand::marker3d_add: return "marker3d_add";
    case CameraTestCommand::shot_add: return "shot_add";
    case CameraTestCommand::actor_list: return "actor_list";
    case CameraTestCommand::actor_pick: return "actor_pick";
    case CameraTestCommand::segment_mode: return "segment_mode";
    case CameraTestCommand::export_options: return "export_options";
    case CameraTestCommand::filter_set: return "filter_set";
    case CameraTestCommand::world_set: return "world_set";
    case CameraTestCommand::cue_transition: return "cue_transition";
    case CameraTestCommand::help_toggle: return "help";
    case CameraTestCommand::first_use: return "first";
    case CameraTestCommand::film: return "film";
    case CameraTestCommand::edit_undo: return "edit_undo";
    case CameraTestCommand::edit_redo: return "edit_redo";
    case CameraTestCommand::project_rename: return "project_rename";
    case CameraTestCommand::clip_thumbnail: return "clip_thumbnail";
    case CameraTestCommand::director_new: return "director_new";
    case CameraTestCommand::director_cast: return "director_cast";
    case CameraTestCommand::director_place: return "director_place";
    case CameraTestCommand::director_heading: return "director_heading";
    case CameraTestCommand::director_pose: return "director_pose";
    case CameraTestCommand::director_appearance: return "director_appearance";
    case CameraTestCommand::director_weather: return "director_weather";
    case CameraTestCommand::director_time: return "director_time";
    case CameraTestCommand::director_validate: return "director_validate";
    case CameraTestCommand::director_save: return "director_save";
    case CameraTestCommand::director_load: return "director_load";
    case CameraTestCommand::director_rehearse: return "director_rehearse";
    case CameraTestCommand::director_action: return "director_action";
    case CameraTestCommand::director_cut: return "director_cut";
    case CameraTestCommand::director_teardown: return "director_teardown";
    case CameraTestCommand::director_anim: return "director_anim";
    case CameraTestCommand::director_anim_report: return "director_anim_report";
    case CameraTestCommand::director_turn: return "director_turn";
    case CameraTestCommand::director_snap: return "director_snap";
    case CameraTestCommand::director_attach: return "director_attach";
    case CameraTestCommand::director_remove: return "director_remove";
    case CameraTestCommand::director_pick: return "director_pick";
    }
    return "unknown";
}

inline bool read_script_path(std::istringstream& in, std::string& out) {
    in >> std::ws;
    if (!in || in.eof()) return false;
    if (in.peek() == '"') {
        in.get();
        out.clear();
        char c{};
        while (in.get(c)) {
            if (c == '"') return !out.empty();
            out.push_back(c);
        }
        return false; // Unterminated quote.
    }
    return bool(in >> out) && !out.empty();
}

// Validate the whole schedule before arming any command.
inline std::optional<std::vector<CameraTestCommand>> parse_camera_script(const std::string& text) {
    auto trim = [](std::string s) {
        auto is_space = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        while (!s.empty() && is_space(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && is_space(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    };
    auto parse_u32 = [](const std::string& token, uint32_t& out) {
        if (token.empty()) return false;
        auto end = token.data() + token.size();
        auto r = std::from_chars(token.data(), end, out);
        return r.ec == std::errc{} && r.ptr == end;
    };
    auto parse_i32 = [](const std::string& token, int32_t& out) {
        if (token.empty()) return false;
        const char* begin = token.data();
        if (*begin == '+') ++begin;
        auto end = token.data() + token.size();
        if (begin == end) return false;
        auto r = std::from_chars(begin, end, out);
        return r.ec == std::errc{} && r.ptr == end;
    };

    std::vector<CameraTestCommand> commands;
    std::istringstream script(text);
    std::string line;
    bool active = false;
    while (std::getline(script,line,';')) {
        std::istringstream in(line);
        in.imbue(std::locale::classic());
        std::string at, verb, state, extra;
        CameraTestCommand cmd;
        if (!(in >> at >> verb) || at.size()<2 || at.front()!='f') return {};
        auto end = at.data()+at.size();
        auto parsed = std::from_chars(at.data()+1,end,cmd.frame);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end ||
            (!commands.empty() && cmd.frame<commands.back().frame)) return {};
        bool consumedRest = false;
        if (verb=="freecam") {
            if (!(in >> state) || (state!="on" && state!="off")) return {};
            active = state=="on";
            cmd.kind = active ? CameraTestCommand::on : CameraTestCommand::off;
        } else if (verb=="move" && active) {
            cmd.kind = CameraTestCommand::move;
            for (float& value : cmd.delta)
                if (!(in >> value) || !std::isfinite(value)) return {};
        } else if (verb=="record") {
            if (!(in >> state)) return {};
            if (state=="start") cmd.kind = CameraTestCommand::record_start;
            else if (state=="stop") cmd.kind = CameraTestCommand::record_stop;
            else if (state=="save") cmd.kind = CameraTestCommand::record_save;
            else if (state=="stats") cmd.kind = CameraTestCommand::record_stats;
            else return {};
        } else if (verb=="editor") {
            if (!(in >> state) || (state!="on" && state!="off" && state!="page")) return {};
            cmd.kind = state=="on" ? CameraTestCommand::editor_on :
                state=="off" ? CameraTestCommand::editor_off : CameraTestCommand::editor_page;
            if (state=="page" && !(in >> cmd.text)) return {};
        } else if (verb=="clip") {
            if (!(in >> state)) return {};
            if (state=="open_latest") cmd.kind = CameraTestCommand::clip_open_latest;
            else if (state=="reopen") cmd.kind = CameraTestCommand::clip_reopen;
            else if (state=="thumbnail") cmd.kind = CameraTestCommand::clip_thumbnail;
            else return {};
        } else if (verb=="play") {
            cmd.kind = CameraTestCommand::play;
        } else if (verb=="pause") {
            cmd.kind = CameraTestCommand::pause;
        } else if (verb=="seek" || verb=="scrub") {
            if (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value < 0.0) return {};
            cmd.kind = verb=="seek" ? CameraTestCommand::seek : CameraTestCommand::scrub;
        } else if (verb=="step") {
            if (!(in >> state)) return {};
            if (state=="fwd" || state=="forward") cmd.intArg = 1;
            else if (state=="back" || state=="backward") cmd.intArg = -1;
            else if (!parse_i32(state, cmd.intArg) || cmd.intArg == 0 || cmd.intArg < -60 || cmd.intArg > 60) return {};
            cmd.kind = CameraTestCommand::step;
        } else if (verb=="project") {
            if (!(in >> state)) return {};
            if (state=="new") cmd.kind = CameraTestCommand::project_new;
            else if (state=="append_latest") cmd.kind = CameraTestCommand::project_append_latest;
            else if (state=="save") cmd.kind = CameraTestCommand::project_save;
            else if (state=="reopen") cmd.kind = CameraTestCommand::project_reopen;
            else if (state=="rename") {
                std::string rest;
                std::getline(in, rest);
                cmd.text = trim(rest);
                if (cmd.text.empty() || cmd.text.size() > 80) return {};
                cmd.kind = CameraTestCommand::project_rename;
                consumedRest = true;
            } else return {};
        } else if (verb=="segment") {
            std::string idxTok;
            uint32_t idx = 0;
            if (!(in >> state >> idxTok) || !parse_u32(idxTok, idx) || idx >= 512) return {};
            cmd.intArg = static_cast<int32_t>(idx);
            if (state=="open") {
                cmd.kind = CameraTestCommand::segment_open;
            } else if (state=="trim") {
                if (!(in >> cmd.value >> cmd.value2) || !std::isfinite(cmd.value) || !std::isfinite(cmd.value2) ||
                    cmd.value < 0.0 || cmd.value2 <= cmd.value) return {};
                cmd.kind = CameraTestCommand::segment_trim;
            } else if (state=="split") {
                if (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value <= 0.0) return {};
                cmd.kind = CameraTestCommand::segment_split;
            } else if (state=="duplicate") {
                cmd.kind = CameraTestCommand::segment_duplicate;
            } else if (state=="move") {
                std::string deltaTok;
                int32_t delta = 0;
                if (!(in >> deltaTok) || !parse_i32(deltaTok, delta) || (delta != -1 && delta != 1)) return {};
                cmd.value = static_cast<double>(delta);
                cmd.kind = CameraTestCommand::segment_move;
            } else if (state=="mode") {
                std::string modeTok;
                if (!(in >> modeTok) || (modeTok != "3d" && modeTok != "picture")) return {};
                cmd.flag = (modeTok == "3d");
                cmd.kind = CameraTestCommand::segment_mode;
            } else return {};
        } else if (verb=="marker") {
            if (!(in >> state) || state!="add") return {};
            if (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value < 0.0) return {};
            cmd.value2 = 100.0;
            if (in >> cmd.value2) {
                if (!std::isfinite(cmd.value2) || cmd.value2 < 5.0 || cmd.value2 > 200.0) return {};
            } else {
                if (!in.eof()) return {};
                in.clear();
            }
            cmd.kind = CameraTestCommand::marker_add;
        } else if (verb=="cue") {
            if (!(in >> state)) return {};
            auto parse_double_val = [](const std::string& s, double& out) {
                std::istringstream ss(s);
                ss.imbue(std::locale::classic());
                char rem{};
                return bool(ss >> out) && !(ss >> rem) && std::isfinite(out);
            };
            auto parse_hex_rgba = [](const std::string& hex, uint32_t& out) {
                if (hex.size() != 8) return false;
                uint32_t rrggbbaa = 0;
                auto r = std::from_chars(hex.data(), hex.data() + hex.size(), rrggbbaa, 16);
                if (r.ec != std::errc{} || r.ptr != hex.data() + hex.size()) return false;
                const uint32_t rr = (rrggbbaa >> 24) & 0xffu;
                const uint32_t gg = (rrggbbaa >> 16) & 0xffu;
                const uint32_t bb = (rrggbbaa >> 8) & 0xffu;
                const uint32_t aa = rrggbbaa & 0xffu;
                out = rr | (gg << 8) | (bb << 16) | (aa << 24);
                return true;
            };
            if (state=="title") {
                std::string bTok, eTok, rest;
                if (!(in >> bTok >> eTok) || !parse_u32(bTok, cmd.beginMs) || !parse_u32(eTok, cmd.endMs) ||
                    cmd.beginMs >= cmd.endMs) return {};
                std::getline(in, rest);
                std::string tail = trim(rest);
                // Consume leading optional style key=value tokens before the title text.
                for (;;) {
                    const auto sp = tail.find_first_of(" \t");
                    const std::string tok = sp == std::string::npos ? tail : tail.substr(0, sp);
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) break;
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    double dv = 0.0;
                    uint32_t uv = 0;
                    if (k == "x") {
                        if (!parse_double_val(v, dv) || dv < 0.0 || dv > 1.0) return {};
                        cmd.cueStyle.x = static_cast<float>(dv);
                    } else if (k == "y") {
                        if (!parse_double_val(v, dv) || dv < 0.0 || dv > 1.0) return {};
                        cmd.cueStyle.y = static_cast<float>(dv);
                    } else if (k == "size") {
                        if (!parse_double_val(v, dv) || dv < 0.01 || dv > 0.30) return {};
                        cmd.cueStyle.height = static_cast<float>(dv);
                    } else if (k == "align") {
                        if (v == "left") cmd.cueStyle.align = format::TextAlign::left;
                        else if (v == "center") cmd.cueStyle.align = format::TextAlign::center;
                        else if (v == "right") cmd.cueStyle.align = format::TextAlign::right;
                        else return {};
                    } else if (k == "shadow") {
                        if (v != "0" && v != "1") return {};
                        cmd.cueStyle.shadow = (v == "1");
                    } else if (k == "color") {
                        if (!parse_hex_rgba(v, cmd.cueStyle.rgba)) return {};
                    } else if (k == "card") {
                        if (!parse_hex_rgba(v, cmd.cueStyle.card_rgba)) return {};
                    } else if (k == "fade_in") {
                        if (!parse_u32(v, uv)) return {};
                        cmd.cueStyle.fade_in_ms = uv;
                    } else if (k == "fade_out") {
                        if (!parse_u32(v, uv)) return {};
                        cmd.cueStyle.fade_out_ms = uv;
                    } else {
                        break;
                    }
                    tail = sp == std::string::npos ? std::string{} : trim(tail.substr(sp + 1));
                }
                cmd.text = tail;
                if (cmd.text.empty() || cmd.text.size() > 4096) return {};
                cmd.cueKind = format::CueKind::title;
                cmd.kind = CameraTestCommand::cue_title;
                consumedRest = true;
            } else if (state=="fade" || state=="transition") {
                std::string kindTok, bTok, eTok;
                if (!(in >> kindTok >> bTok >> eTok) || !parse_u32(bTok, cmd.beginMs) ||
                    !parse_u32(eTok, cmd.endMs) || cmd.beginMs >= cmd.endMs) return {};
                if (kindTok=="to_black") cmd.cueKind = format::CueKind::toBlack;
                else if (kindTok=="from_black") cmd.cueKind = format::CueKind::fromBlack;
                else if (kindTok=="to_white") cmd.cueKind = format::CueKind::toWhite;
                else if (kindTok=="from_white") cmd.cueKind = format::CueKind::fromWhite;
                else if (state=="transition" && kindTok=="dissolve") cmd.cueKind = format::CueKind::dissolve;
                else if (state=="transition" && kindTok=="dip_black") cmd.cueKind = format::CueKind::dipToBlack;
                else if (state=="transition" && kindTok=="dip_white") cmd.cueKind = format::CueKind::dipToWhite;
                else if (state=="transition" && kindTok=="wipe_left") cmd.cueKind = format::CueKind::wipeLeft;
                else if (state=="transition" && kindTok=="wipe_right") cmd.cueKind = format::CueKind::wipeRight;
                else if (state=="transition" && kindTok=="wipe_up") cmd.cueKind = format::CueKind::wipeUp;
                else if (state=="transition" && kindTok=="wipe_down") cmd.cueKind = format::CueKind::wipeDown;
                else if (state=="transition" && kindTok=="iris_in") cmd.cueKind = format::CueKind::irisIn;
                else if (state=="transition" && kindTok=="iris_out") cmd.cueKind = format::CueKind::irisOut;
                else if (state=="transition" && kindTok=="letterbox_in") cmd.cueKind = format::CueKind::letterboxIn;
                else return {};
                cmd.text = kindTok;
                cmd.kind = state=="fade" ? CameraTestCommand::cue_fade : CameraTestCommand::cue_transition;
            } else if (state=="dissolve") {
                std::string bTok, eTok;
                if (!(in >> bTok >> eTok) || !parse_u32(bTok, cmd.beginMs) || !parse_u32(eTok, cmd.endMs) ||
                    cmd.beginMs >= cmd.endMs) return {};
                cmd.cueKind = format::CueKind::dissolve;
                cmd.kind = CameraTestCommand::cue_dissolve;
            } else return {};
        } else if (verb=="music") {
            if (!(in >> state)) return {};
            if (state=="add") {
                std::string gTok, fiTok, foTok, dTok, rest;
                if (!(in >> gTok >> fiTok >> foTok >> dTok) ||
                    !parse_u32(gTok, cmd.gainPercent) || !parse_u32(fiTok, cmd.fadeInMs) ||
                    !parse_u32(foTok, cmd.fadeOutMs) || !parse_u32(dTok, cmd.durationMs) ||
                    cmd.gainPercent > 400 || cmd.durationMs == 0 || cmd.durationMs > 1800000 ||
                    cmd.fadeInMs > cmd.durationMs || cmd.fadeOutMs > cmd.durationMs - cmd.fadeInMs)
                    return {};
                std::getline(in, rest);
                cmd.text = trim(rest);
                if (cmd.text.size() < 4 || cmd.text.size() > 4096) return {};
                cmd.kind = CameraTestCommand::music_add;
                consumedRest = true;
            } else if (state=="duck") {
                std::string toggle;
                if (!(in >> toggle) || (toggle!="on" && toggle!="off")) return {};
                cmd.flag = toggle=="on";
                cmd.kind = CameraTestCommand::music_duck;
            } else return {};
        } else if (verb=="export") {
            if (in >> state) {
                if (state=="clip") cmd.kind = CameraTestCommand::export_clip;
                else if (state=="project") cmd.kind = CameraTestCommand::export_project;
                else if (state=="cancel") cmd.kind = CameraTestCommand::export_cancel;
                else if (state=="still") cmd.kind = CameraTestCommand::export_still;
                else if (state=="wait") cmd.kind = CameraTestCommand::export_wait;
                else if (state=="options") {
                    std::string tok;
                    bool anyOpt = false;
                    while (in >> tok) {
                        const auto eq = tok.find('=');
                        if (eq == std::string::npos) return {};
                        const std::string k = tok.substr(0, eq);
                        const std::string v = tok.substr(eq + 1);
                        if (k == "codec") {
                            int32_t idx = -1;
                            auto it = std::find(std::begin(settings::codecs), std::end(settings::codecs), v);
                            if (it != std::end(settings::codecs)) idx = static_cast<int32_t>(it - std::begin(settings::codecs));
                            else if (v == "h264_nvenc") idx = 0;
                            else if (v == "hevc_nvenc") idx = 1;
                            else if (v == "av1_nvenc") idx = 2;
                            else if (v == "h264_cpu") idx = 9;
                            else if (v == "hevc_cpu") idx = 10;
                            else if (v == "av1_cpu") idx = 11;
                            else if (v == "prores") idx = 12;
                            else if (v == "dnxhr") idx = 13;
                            else if (v == "ffv1") idx = 14;
                            else if (v == "png") idx = 15;
                            if (idx < 0) return {};
                            cmd.optCodec = idx;
                        } else if (k == "preset") {
                            if (v == "original") cmd.optPreset = static_cast<int32_t>(exporting::Preset::original);
                            else if (v == "1080p60" || v == "hd") cmd.optPreset = static_cast<int32_t>(exporting::Preset::hd);
                            else if (v == "1440p60" || v == "qhd") cmd.optPreset = static_cast<int32_t>(exporting::Preset::qhd);
                            else if (v == "4k30" || v == "uhd30") cmd.optPreset = static_cast<int32_t>(exporting::Preset::uhd30);
                            else if (v == "4k60" || v == "uhd60") cmd.optPreset = static_cast<int32_t>(exporting::Preset::uhd60);
                            else if (v == "vertical") cmd.optPreset = static_cast<int32_t>(exporting::Preset::vertical);
                            else if (v == "archive") cmd.optPreset = static_cast<int32_t>(exporting::Preset::archive);
                            else if (v == "hdr10-hevc") cmd.optPreset = static_cast<int32_t>(exporting::Preset::hevcHdr10);
                            else if (v == "hdr10-av1") cmd.optPreset = static_cast<int32_t>(exporting::Preset::av1Hdr10);
                            else return {};
                        } else if (k == "quality") {
                            if (v == "low") cmd.optQuality = 0;
                            else if (v == "medium") cmd.optQuality = 1;
                            else if (v == "high") cmd.optQuality = 2;
                            else if (v == "ultra") cmd.optQuality = 3;
                            else return {};
                        } else if (k == "blur") {
                            if (v == "off" || v == "0") cmd.optBlur = 0;
                            else if (v == "90" || v == "crisp") cmd.optBlur = 1;
                            else if (v == "180" || v == "cinema") cmd.optBlur = 2;
                            else if (v == "270" || v == "smooth") cmd.optBlur = 3;
                            else if (v == "360" || v == "heavy") cmd.optBlur = 4;
                            else return {};
                        } else if (k == "letterbox") {
                            if (v == "off" || v == "0") cmd.optLetterbox = 0;
                            else if (v == "2.39") cmd.optLetterbox = 1;
                            else if (v == "2.00" || v == "2.0") cmd.optLetterbox = 2;
                            else if (v == "1.85") cmd.optLetterbox = 3;
                            else return {};
                        } else if (k == "grain") {
                            if (v == "off" || v == "0") cmd.optGrain = 0;
                            else if (v == "light") cmd.optGrain = 1;
                            else if (v == "medium") cmd.optGrain = 2;
                            else if (v == "heavy") cmd.optGrain = 3;
                            else return {};
                        } else if (k == "chapters") {
                            if (v != "0" && v != "1") return {};
                            cmd.optChapters = (v == "1") ? 1 : 0;
                        } else if (k == "speed") {
                            if (v.empty() || v.size() > 3 || v.find_first_not_of("0123456789") != std::string::npos) return {};
                            cmd.optSpeed = std::clamp(std::stoi(v), 1, 240);
                        } else if (k == "settle") {
                            if (v.size() != 1 || v[0] < '0' || v[0] > '8') return {};
                            cmd.optSettle = v[0] - '0';
                        } else return {};
                        anyOpt = true;
                    }
                    if (!anyOpt) return {};
                    cmd.kind = CameraTestCommand::export_options;
                    consumedRest = true;
                } else return {};
            } else {
                if (!in.eof()) return {};
                in.clear();
                cmd.kind = CameraTestCommand::export_clip;
            }
        } else if (verb=="world") { // world recorded | world [time=HH:MM] [weather=<name>]
            std::string tok;
            bool any = false;
            while (in >> tok) {
                int hour = 0, minute = 0;
                char rest = 0;
                if (tok == "recorded") cmd.worldArg = {};
                else if (tok.rfind("time=", 0) == 0 &&
                         sscanf_s(tok.c_str() + 5, "%d:%d%c", &hour, &minute, &rest, 1u) == 2 &&
                         hour >= 0 && hour < 24 && minute >= 0 && minute < 60) {
                    cmd.worldArg.setTime = true;
                    cmd.worldArg.minute = hour * 60 + minute;
                } else if (tok.rfind("weather=", 0) == 0 && tok.size() > 8 &&
                           tracks::weather_name(tracks::weather_hash(tok.c_str() + 8))) {
                    cmd.worldArg.weather = tracks::weather_hash(tok.c_str() + 8);
                } else return {};
                any = true;
            }
            if (!any) return {};
            cmd.kind = CameraTestCommand::world_set;
            consumedRest = true;
        } else if (verb=="filter") {
            std::string lookTok;
            if (!(in >> state >> lookTok) || state != "set") return {};
            if (lookTok == "original") cmd.gradeArg.look = fx::Look::original;
            else if (lookTok == "warm") cmd.gradeArg.look = fx::Look::warm;
            else if (lookTok == "cool") cmd.gradeArg.look = fx::Look::cool;
            else if (lookTok == "noir") cmd.gradeArg.look = fx::Look::noir;
            else if (lookTok == "vintage") cmd.gradeArg.look = fx::Look::vintage;
            else if (lookTok == "high_contrast") cmd.gradeArg.look = fx::Look::highContrast;
            else if (lookTok == "sepia") cmd.gradeArg.look = fx::Look::sepia;
            else if (lookTok == "bleach_bypass") cmd.gradeArg.look = fx::Look::bleachBypass;
            else if (lookTok == "teal_orange") cmd.gradeArg.look = fx::Look::tealOrange;
            else if (lookTok == "vivid") cmd.gradeArg.look = fx::Look::vivid;
            else if (lookTok == "matte") cmd.gradeArg.look = fx::Look::matte;
            else if (lookTok == "western") cmd.gradeArg.look = fx::Look::western;
            else return {};
            cmd.text = lookTok;
            auto parse_double_val = [](const std::string& s, double& out) {
                std::istringstream ss(s);
                ss.imbue(std::locale::classic());
                char rem{};
                return bool(ss >> out) && !(ss >> rem) && std::isfinite(out);
            };
            std::string tok;
            while (in >> tok) {
                const auto eq = tok.find('=');
                double dv = 0.0;
                if (eq == std::string::npos) {
                    if (!parse_double_val(tok, dv) || dv < 0.0 || dv > 100.0) return {};
                    cmd.gradeArg.intensity = static_cast<float>(dv > 1.0 ? dv / 100.0 : dv);
                } else {
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (!parse_double_val(v, dv)) return {};
                    if (k == "intensity" && dv >= 0.0 && dv <= 100.0)
                        cmd.gradeArg.intensity = static_cast<float>(dv > 1.0 ? dv / 100.0 : dv);
                    else if (k == "sat" && dv >= 0.0 && dv <= 2.0)
                        cmd.gradeArg.saturation = static_cast<float>(dv);
                    else if (k == "contrast" && dv >= 0.5 && dv <= 1.5)
                        cmd.gradeArg.contrast = static_cast<float>(dv);
                    else if (k == "brightness" && dv >= -0.3 && dv <= 0.3)
                        cmd.gradeArg.brightness = static_cast<float>(dv);
                    else if (k == "vignette" && dv >= 0.0 && dv <= 1.0)
                        cmd.gradeArg.vignette = static_cast<float>(dv);
                    else return {};
                }
            }
            cmd.kind = CameraTestCommand::filter_set;
            consumedRest = true;
        } else if (verb=="film") {
            // The project as one film: film play|stop|seek <s>|cut <s>|mark <s>|length <clip> <s>|
            // join <clip> <kind 0-8> <s>|place <clip> <to>|beats|bars|music <file>|undo|state|wait
            if (!(in >> state)) return {};
            cmd.text = state;
            if (state == "seek" || state == "cut" || state == "mark") {
                if (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value < 0. || cmd.value > 1800.) return {};
            } else if (state == "length" || state == "join" || state == "place") {
                int first = -1, second = 0;
                if (!(in >> first) || first < 0 || first > 511) return {};
                if (state != "length" && (!(in >> second) || second < 0 || second > 511)) return {};
                if (state != "place" && (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value < 0. || cmd.value > 1800.)) return {};
                cmd.delta[0] = float(first);
                cmd.delta[1] = float(second);
            } else if (state == "music") {
                std::string file;
                std::getline(in >> std::ws, file);
                while (!file.empty() && std::isspace(static_cast<unsigned char>(file.back()))) file.pop_back();
                if (file.empty()) return {};
                cmd.text = "music " + file;
                consumedRest = true;
            } else if (state != "play" && state != "stop" && state != "beats" && state != "bars" && state != "undo" &&
                       state != "state" && state != "wait") return {};
            cmd.kind = CameraTestCommand::film;
        } else if (verb=="first") {
            // The player's own way through a clip: first fly|key|jump <s>|play|leave|state
            if (!(in >> state)) return {};
            if (state == "jump") {
                if (!(in >> cmd.value) || !std::isfinite(cmd.value) || std::abs(cmd.value) > 600.) return {};
            } else if (state != "fly" && state != "key" && state != "play" && state != "leave" && state != "state") return {};
            if (state == "fly") active = true; // `move` and `look` steer this flight, too
            if (state == "leave") active = false;
            cmd.text = state;
            cmd.kind = CameraTestCommand::first_use;
        } else if (verb=="help") {
            if (!(in >> state) || (state != "on" && state != "off")) return {};
            cmd.flag = (state == "on");
            cmd.kind = CameraTestCommand::help_toggle;
        } else if (verb=="edit") {
            if (!(in >> state)) return {};
            if (state == "undo") cmd.kind = CameraTestCommand::edit_undo;
            else if (state == "redo") cmd.kind = CameraTestCommand::edit_redo;
            else return {};
        } else if (verb=="settings") {
            if (!(in >> state)) return {};
            if (state=="readback") {
                cmd.kind = CameraTestCommand::settings_readback;
            } else if (state=="set") {
                std::string key, val;
                if (!(in >> key >> val)) return {};
                cmd.key = key;
                cmd.text = val;
                if (key=="language") {
                    if (std::find(std::begin(settings::languages), std::end(settings::languages), val) ==
                        std::end(settings::languages)) return {};
                } else if (key=="codec") {
                    int32_t idx = -1;
                    auto it = std::find(std::begin(settings::codecs), std::end(settings::codecs), val);
                    if (it != std::end(settings::codecs)) idx = static_cast<int32_t>(it - std::begin(settings::codecs));
                    else if (val == "h264_nvenc") idx = 0;
                    else if (val == "hevc_nvenc") idx = 1;
                    else if (val == "av1_nvenc") idx = 2;
                    else if (val == "h264_cpu") idx = 9;
                    else if (val == "hevc_cpu") idx = 10;
                    else if (val == "av1_cpu") idx = 11;
                    else if (val == "prores") idx = 12;
                    else if (val == "dnxhr") idx = 13;
                    else if (val == "ffv1") idx = 14;
                    else if (val == "png") idx = 15;
                    if (idx < 0) return {};
                    cmd.intArg = idx;
                } else if (key=="fps" || key=="buffer_seconds" || key=="capture_percent" || key=="preview_percent" ||
                           key=="scene_max_peds" || key=="scene_max_vehicles" || key=="scene_max_props" ||
                           key=="quality" || key=="motion_blur" || key=="letterbox" || key=="film_grain" ||
                           key=="export_chapters" || key=="ui_scale" || key=="rec_indicator") {
                    int32_t v = 0;
                    if (!parse_i32(val, v)) return {};
                    if (key=="fps" && (v < 1 || v > 240)) return {};
                    if (key=="buffer_seconds" && (v < 0 || v > 600)) return {};
                    if ((key=="capture_percent" || key=="preview_percent") && (v < 0 || v > 100)) return {};
                    if ((key=="scene_max_peds" || key=="scene_max_vehicles" || key=="scene_max_props") && (v < 0 || v > 128)) return {};
                    if (key=="quality" && (v < 0 || v >= static_cast<int32_t>(std::size(settings::qualities)))) return {};
                    if (key=="motion_blur" && (v < 0 || v >= static_cast<int32_t>(std::size(settings::motionBlurs)))) return {};
                    if (key=="letterbox" && (v < 0 || v >= static_cast<int32_t>(std::size(settings::letterboxes)))) return {};
                    if (key=="film_grain" && (v < 0 || v >= static_cast<int32_t>(std::size(settings::filmGrains)))) return {};
                    if (key=="export_chapters" && (v != 0 && v != 1)) return {};
                    if (key=="ui_scale" && (v < 80 || v > 125)) return {};
                    if (key=="rec_indicator" && (v < 0 || v >= static_cast<int32_t>(std::size(settings::recIndicators)))) return {};
                    cmd.intArg = v;
                } else return {};
                cmd.kind = CameraTestCommand::settings_set;
            } else return {};
        } else if (verb=="still") {
            if (!(in >> state) || state!="save") return {};
            cmd.kind = CameraTestCommand::still_save;
        } else if (verb=="movies") {
            if (!(in >> state) || state!="list") return {};
            cmd.kind = CameraTestCommand::movies_list;
        } else if (verb=="audio_lanes") {
            cmd.kind = CameraTestCommand::audio_lanes;
            for (auto& path : cmd.paths)
                if (!read_script_path(in, path)) return {};
        } else if (verb=="look" && active) {
            cmd.kind = CameraTestCommand::look;
            if (!(in >> cmd.delta[0] >> cmd.delta[1]) ||
                !std::isfinite(cmd.delta[0]) || !std::isfinite(cmd.delta[1])) return {};
        } else if (verb=="dolly" && active) {
            if (!(in >> state)) return {};
            if (state=="add") cmd.kind = CameraTestCommand::dolly_add;
            else if (state=="export") cmd.kind = CameraTestCommand::dolly_export;
            else if (state=="world" || state=="length") {
                // Percent of the game's speed while the film is made; seconds of the film.
                cmd.kind = state=="world" ? CameraTestCommand::dolly_world : CameraTestCommand::dolly_length;
                if (!(in >> cmd.delta[0]) || !std::isfinite(cmd.delta[0])) return {};
            }
            else return {};
        } else if (verb=="scene") {
            if (!(in >> state)) return {};
            if (state=="enter") cmd.kind = CameraTestCommand::scene_enter;
            else if (state=="play") cmd.kind = CameraTestCommand::scene_play;
            else if (state=="pause") cmd.kind = CameraTestCommand::scene_pause;
            else if (state=="exit") cmd.kind = CameraTestCommand::scene_exit;
            else if (state=="export") cmd.kind = CameraTestCommand::scene_export;
            else if (state=="still") cmd.kind = CameraTestCommand::scene_still;
            else if (state=="seek") {
                if (!(in >> cmd.value) || !std::isfinite(cmd.value) || cmd.value < 0.0) return {};
                cmd.kind = CameraTestCommand::scene_seek;
            } else return {};
        } else if (verb=="actor") {
            if (!(in >> state)) return {};
            if (state=="list") {
                cmd.kind = CameraTestCommand::actor_list;
            } else if (state=="pick") {
                std::string arg;
                if (!(in >> arg) || arg.empty()) return {};
                if (arg != "player") {
                    uint64_t val = 0;
                    auto r = std::from_chars(arg.data(), arg.data() + arg.size(), val);
                    if (r.ec != std::errc{} || r.ptr != arg.data() + arg.size()) return {};
                }
                cmd.text = arg;
                cmd.kind = CameraTestCommand::actor_pick;
            } else return {};
        } else if (verb=="shot") {
            // shot add <move> <from> <to> [player|picked|<actor>]
            if (!(in >> state >> cmd.key >> cmd.value >> cmd.value2) || state != "add") return {};
            bool known = false;
            for (int i = 0; i < replay_editor::film::moveCount; ++i)
                known |= cmd.key == replay_editor::film::name(replay_editor::film::Move(i));
            if (!known || !std::isfinite(cmd.value) || !std::isfinite(cmd.value2) ||
                cmd.value < 0 || cmd.value2 < cmd.value + .1) return {};
            if (!(in >> cmd.text)) { cmd.text = "player"; in.clear(); }
            consumedRest = true;
            cmd.kind = CameraTestCommand::shot_add;
        } else if (verb=="marker3d") {
            if (!(in >> state) || state != "add") return {};
            std::string mode;
            if (!(in >> cmd.value >> mode) || !std::isfinite(cmd.value) || cmd.value < 0.0) return {};
            const bool validMode =
                mode == "recorded" || mode == "game" || mode == "free" ||
                mode == "orbit" || mode == "behind" || mode == "back" ||
                mode == "side" || mode == "front" || mode == "top" ||
                mode == "target" || mode == "look_at" || mode == "lookat" ||
                mode == "attach" || mode == "attached" || mode == "dolly";
            if (!validMode) return {};
            cmd.key = mode;
            auto parse_double = [](const std::string& s, double& out) {
                std::istringstream ss(s);
                ss.imbue(std::locale::classic());
                char rem{};
                return bool(ss >> out) && !(ss >> rem) && std::isfinite(out);
            };
            std::string tok;
            bool actorSeen = false;
            while (in >> tok) {
                const auto eq = tok.find('=');
                if (eq == std::string::npos) {
                    if (actorSeen) return {};
                    if (tok != "player" && tok != "picked" && tok != "selected") {
                        uint64_t val = 0;
                        auto r = std::from_chars(tok.data(), tok.data() + tok.size(), val);
                        if (r.ec != std::errc{} || r.ptr != tok.data() + tok.size()) return {};
                    }
                    cmd.text = tok;
                    actorSeen = true;
                    continue;
                }
                const std::string k = tok.substr(0, eq);
                const std::string v = tok.substr(eq + 1);
                if (k == "blend") {
                    if (v != "cut" && v != "linear" && v != "smooth" && v != "spline" && v != "ease" && v != "dolly" && v != "film")
                        return {};
                    cmd.blendArg = v;
                } else if (k == "bone") {
                    if (v != "none" && v != "pelvis" && v != "spine" && v != "head" &&
                        v != "hand_l" && v != "hand_r")
                        return {};
                    cmd.boneArg = v;
                } else if (k == "speed") {
                    if (!parse_double(v, cmd.speedArg) || cmd.speedArg < 5.0 || cmd.speedArg > 200.0) return {};
                } else if (k == "fov") {
                    if (!parse_double(v, cmd.fovArg) || cmd.fovArg < 1.0 || cmd.fovArg > 177.6) return {};
                } else if (k == "focus") {
                    if (v == "auto") cmd.focusArg = 0.0;
                    else if (!parse_double(v, cmd.focusArg) || cmd.focusArg < 0.1 || cmd.focusArg > 1000.0) return {};
                } else if (k == "dof") {
                    if (!parse_double(v, cmd.dofArg) || cmd.dofArg < 0.0 || cmd.dofArg > 100.0) return {};
                } else if (k == "shake") {
                    if (!parse_double(v, cmd.shakeArg) || cmd.shakeArg < 0.0 || cmd.shakeArg > 100.0) return {};
                } else if (k == "shake_preset") {
                    if (v != "none" && v != "subtle" && v != "handheld" && v != "walking" && v != "running" &&
                        v != "vehicle" && v != "rough_road" && v != "air" && v != "drunk" && v != "earthquake" &&
                        v != "explosion" && v != "gunshot" && v != "steadicam" && v != "custom")
                        return {};
                    cmd.shakePresetArg = v;
                } else if (k == "shake_hz") {
                    if (!parse_double(v, cmd.shakeHzArg) || cmd.shakeHzArg < 0.25 || cmd.shakeHzArg > 30.0) return {};
                } else if (k == "shake_seed") {
                    if (!parse_u32(v, cmd.shakeSeedArg)) return {};
                } else if (k == "dist") {
                    if (!parse_double(v, cmd.distArg) || cmd.distArg < 0.1 || cmd.distArg > 100.0) return {};
                } else if (k == "yaw") {
                    if (!parse_double(v, cmd.yawArg) || cmd.yawArg < -360.0 || cmd.yawArg > 360.0) return {};
                } else if (k == "pitch") {
                    if (!parse_double(v, cmd.pitchArg) || cmd.pitchArg < -89.0 || cmd.pitchArg > 89.0) return {};
                } else if (k == "pos") {
                    std::istringstream ps(v);
                    ps.imbue(std::locale::classic());
                    char c1{}, c2{}, rem{};
                    if (!(ps >> cmd.posArg[0] >> c1 >> cmd.posArg[1] >> c2 >> cmd.posArg[2]) ||
                        c1 != ',' || c2 != ',' || (ps >> rem) ||
                        !std::isfinite(cmd.posArg[0]) || !std::isfinite(cmd.posArg[1]) || !std::isfinite(cmd.posArg[2]))
                        return {};
                    cmd.hasPosArg = true;
                } else return {};
            }
            consumedRest = true;
            cmd.kind = CameraTestCommand::marker3d_add;
        } else if (verb=="director") {
            if (!(in >> state)) return {};
            auto parse_u64_any = [](const std::string& tok, uint64_t& out) {
                if (tok.empty()) return false;
                std::string_view sv(tok);
                int base = 10;
                if (sv.size() > 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
                    base = 16;
                    sv.remove_prefix(2);
                }
                if (sv.empty()) return false;
                uint64_t v = 0;
                auto r = std::from_chars(sv.data(), sv.data() + sv.size(), v, base);
                if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size()) return false;
                out = v;
                return true;
            };
            auto parse_dbl = [](const std::string& s, double& out) {
                std::istringstream ss(s);
                ss.imbue(std::locale::classic());
                char rem{};
                return bool(ss >> out) && !(ss >> rem) && std::isfinite(out);
            };
            auto parse_pos = [](const std::string& s, std::array<float,3>& out) {
                std::istringstream ps(s);
                ps.imbue(std::locale::classic());
                char c1{}, c2{}, rem{};
                return bool(ps >> out[0] >> c1 >> out[1] >> c2 >> out[2]) &&
                       c1 == ',' && c2 == ',' && !(ps >> rem) &&
                       std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
            };
            if (state == "new") {
                cmd.kind = CameraTestCommand::director_new;
                std::string nm;
                if (in >> nm) cmd.text = nm;
            } else if (state == "rehearse") {
                cmd.kind = CameraTestCommand::director_rehearse;
            } else if (state == "action") {
                cmd.kind = CameraTestCommand::director_action;
            } else if (state == "cut") {
                cmd.kind = CameraTestCommand::director_cut;
            } else if (state == "teardown") {
                cmd.kind = CameraTestCommand::director_teardown;
            } else if (state == "save" || state == "load") {
                if (!read_script_path(in, cmd.text)) return {};
                cmd.kind = (state == "save") ? CameraTestCommand::director_save : CameraTestCommand::director_load;
            } else if (state == "validate") {
                std::string kindTok, hashTok;
                if (!(in >> kindTok >> hashTok)) return {};
                if (kindTok != "ped" && kindTok != "vehicle" && kindTok != "prop") return {};
                if (!parse_u64_any(hashTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                cmd.key = kindTok;
                cmd.kind = CameraTestCommand::director_validate;
            } else if (state == "cast") {
                std::string kindTok;
                if (!(in >> kindTok)) return {};
                if (kindTok != "player" && kindTok != "ped" && kindTok != "vehicle" && kindTok != "prop") return {};
                cmd.key = kindTok;
                std::string tok;
                while (in >> tok) {
                    if (tok == "ground" && kindTok == "prop") { cmd.flag = true; continue; }
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (k == "model") {
                        if (!parse_u64_any(v, cmd.u64Arg)) return {};
                    } else if (k == "name") {
                        cmd.text = v;
                    } else if (k == "outfit") {
                        uint64_t o = 0;
                        if (!parse_u64_any(v, o)) return {};
                        cmd.u32Arg = static_cast<uint32_t>(o);
                    } else if (k == "pos") {
                        if (!parse_pos(v, cmd.posArg)) return {};
                        cmd.hasPosArg = true;
                    } else if (k == "heading") {
                        if (!parse_dbl(v, cmd.yawArg)) return {};
                        cmd.hasHeadingArg = true;
                    } else return {};
                }
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_cast;
            } else if (state == "pick") {
                cmd.kind = CameraTestCommand::director_pick;
            } else if (state == "snap" || state == "remove" || state == "turn" || state == "attach") {
                // snap|remove <actor>; turn <actor> [up=<m>] [rot=<pitch,roll,heading>];
                // attach <actor> <holder> <slot> [offset=<x,y,z>], attach <actor> none
                std::string actorTok, tok;
                if (!(in >> actorTok)) return {};
                if (actorTok != "selected" && (!parse_u64_any(actorTok, cmd.u64Arg) || !cmd.u64Arg)) return {};
                cmd.text = actorTok;
                cmd.kind = state == "snap" ? CameraTestCommand::director_snap
                         : state == "remove" ? CameraTestCommand::director_remove
                         : state == "turn" ? CameraTestCommand::director_turn
                         : CameraTestCommand::director_attach;
                if (state == "attach") {
                    if (!(in >> tok)) return {};
                    cmd.key = "none";
                    if (tok != "none" && (!parse_u64_any(tok, cmd.u64Arg2) || !cmd.u64Arg2 || !(in >> cmd.key))) return {};
                }
                while ((state == "turn" || state == "attach") && in >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq), v = tok.substr(eq + 1);
                    if (state == "turn" && k == "up") {
                        if (!parse_dbl(v, cmd.value)) return {};
                    } else if ((state == "turn" && k == "rot") || (state == "attach" && k == "offset")) {
                        if (!parse_pos(v, cmd.posArg)) return {};
                        cmd.hasPosArg = true;
                    } else return {};
                }
                consumedRest = state == "turn" || state == "attach";
            } else if (state == "place") {
                cmd.distArg = 3.5;
                std::string actorTok;
                if (!(in >> actorTok)) return {};
                if (actorTok != "selected") {
                    if (!parse_u64_any(actorTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                }
                cmd.text = actorTok;
                std::string tok;
                while (in >> tok) {
                    if (tok == "camera") {
                        cmd.flag = true;
                        continue;
                    }
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (k == "pos") {
                        if (!parse_pos(v, cmd.posArg)) return {};
                        cmd.hasPosArg = true;
                    } else if (k == "heading") {
                        if (!parse_dbl(v, cmd.yawArg)) return {};
                        cmd.hasHeadingArg = true;
                    } else if (k == "dist") {
                        if (!parse_dbl(v, cmd.distArg) || cmd.distArg < 0.5 || cmd.distArg > 50.0) return {};
                    } else return {};
                }
                if (!cmd.flag && !cmd.hasPosArg) cmd.flag = true; // default to free camera placement
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_place;
            } else if (state == "heading") {
                std::string actorTok, degTok;
                if (!(in >> actorTok >> degTok)) return {};
                if (actorTok != "selected") {
                    if (!parse_u64_any(actorTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                }
                if (!parse_dbl(degTok, cmd.yawArg)) return {};
                cmd.text = actorTok;
                cmd.hasHeadingArg = true;
                cmd.kind = CameraTestCommand::director_heading;
            } else if (state == "pose") {
                std::string actorTok, srcTok;
                if (!(in >> actorTok >> srcTok)) return {};
                if (actorTok != "selected") {
                    if (!parse_u64_any(actorTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                }
                cmd.text = actorTok;
                cmd.key = srcTok;
                if (srcTok != "player" && srcTok != "clear") {
                    if (!parse_u64_any(srcTok, cmd.u64Arg2) || cmd.u64Arg2 == 0) return {};
                }
                std::string tok;
                while (in >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (k == "time") {
                        if (!parse_dbl(v, cmd.value) || cmd.value < 0.0) return {};
                        cmd.hasTimeArg = true;
                    } else return {};
                }
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_pose;
            } else if (state == "animreport") {
                if (!(in >> cmd.text)) cmd.text = "animation-report";
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_anim_report;
            } else if (state == "anim") {
                // director anim <actor|selected> <choice|group/animation|any|stop> [rate=] [loop=0|1] [hold=0|1] [refuse=1: a refusal is what is wanted]
                std::string actorTok;
                if (!(in >> actorTok >> cmd.key)) return {};
                if (actorTok != "selected") {
                    if (!parse_u64_any(actorTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                }
                cmd.text = actorTok;
                cmd.value = 1.0;
                cmd.intArg = -1;
                std::string tok;
                while (in >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq), v = tok.substr(eq + 1);
                    if (k == "rate") {
                        if (!parse_dbl(v, cmd.value) || cmd.value < 0.05 || cmd.value > 4.0) return {};
                    } else if (k == "loop" && (v == "0" || v == "1")) {
                        cmd.intArg = v == "1";
                    } else if (k == "hold" && (v == "0" || v == "1")) {
                        cmd.flag = v == "1";
                    } else if (k == "refuse" && v == "1") {
                        cmd.u32Arg = 1;
                    } else return {};
                }
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_anim;
            } else if (state == "appearance") {
                std::string actorTok;
                if (!(in >> actorTok)) return {};
                if (actorTok != "selected") {
                    if (!parse_u64_any(actorTok, cmd.u64Arg) || cmd.u64Arg == 0) return {};
                }
                cmd.text = actorTok;
                cmd.intArg = -1; // primary unset
                cmd.beginMs = UINT32_MAX; // secondary unset
                cmd.value = -1.0; // dirt unset
                std::string tok;
                while (in >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (k == "outfit") {
                        uint64_t o = 0;
                        if (!parse_u64_any(v, o)) return {};
                        cmd.u32Arg = static_cast<uint32_t>(o);
                        cmd.flag = true;
                    } else if (k == "primary") {
                        uint64_t p = 0;
                        if (!parse_u64_any(v, p) || p > 255) return {};
                        cmd.intArg = static_cast<int32_t>(p);
                    } else if (k == "secondary") {
                        uint64_t s = 0;
                        if (!parse_u64_any(v, s) || s > 255) return {};
                        cmd.beginMs = static_cast<uint32_t>(s);
                    } else if (k == "dirt") {
                        if (!parse_dbl(v, cmd.value) || cmd.value < 0.0 || cmd.value > 1.0) return {};
                    } else return {};
                }
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_appearance;
            } else if (state == "weather") {
                std::string fromTok;
                if (!(in >> fromTok)) return {};
                cmd.key = fromTok;
                if (fromTok == "clear") {
                    cmd.flag = false;
                } else if (fromTok == "observed" || fromTok == "host") {
                    cmd.flag = true;
                } else {
                    uint64_t h = 0;
                    if (!parse_u64_any(fromTok, h) || h == 0 || h > 0xFFFFFFFFull) return {};
                    cmd.u32Arg = static_cast<uint32_t>(h);
                    cmd.flag = true;
                }
                std::string tok;
                while (in >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) return {};
                    const std::string k = tok.substr(0, eq);
                    const std::string v = tok.substr(eq + 1);
                    if (k == "to") {
                        uint64_t h = 0;
                        if (!parse_u64_any(v, h) || h > 0xFFFFFFFFull) return {};
                        cmd.u32Arg2 = static_cast<uint32_t>(h);
                    } else if (k == "blend") {
                        if (!parse_dbl(v, cmd.value) || cmd.value < 0.0 || cmd.value > 1.0) return {};
                    } else return {};
                }
                consumedRest = true;
                cmd.kind = CameraTestCommand::director_weather;
            } else if (state == "time") {
                std::string arg;
                if (!(in >> arg)) return {};
                if (arg == "clear") {
                    cmd.flag = false;
                } else {
                    const auto colon = arg.find(':');
                    if (colon == std::string::npos) return {};
                    uint64_t hh = 0, mm = 0;
                    if (!parse_u64_any(arg.substr(0, colon), hh) ||
                        !parse_u64_any(arg.substr(colon + 1), mm) ||
                        hh > 23 || mm > 59) return {};
                    cmd.flag = true;
                    cmd.u32Arg = static_cast<uint32_t>(hh);
                    cmd.u32Arg2 = static_cast<uint32_t>(mm);
                }
                cmd.kind = CameraTestCommand::director_time;
            } else return {};
        } else return {};
        if (!consumedRest && (in >> extra)) return {};
        commands.push_back(cmd);
    }
    if (commands.empty()) return {};
    return commands;
}
}
