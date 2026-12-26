#include "replay_editor/i18n.hpp"

#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace replay::i18n;

static void Check(bool ok, const std::string& context)
{
    if (!ok)
        throw std::runtime_error(context);
}

static void CheckPortCatalog(const Table& catalog, const std::string& code)
{
    catalog.Each([&](std::string_view key, const char* value) {
        const std::string_view message(value);
        for (const auto obsolete : {"RDR2.exe", "ReplayEditor.asi", ".addon64", "ReplayProbe",
                                    "ReShade", "ScriptHook", "WorldModel=gta", "Social Club",
                                    "Simple Camera", "Rockstar Editor", "Dead Eye", "Eagle Eye"})
            Check(message.find(obsolete) == std::string_view::npos,
                  code + "/" + std::string(key) + " mentions " + obsolete);
    });
    for (const auto& [key, expected] : {
        std::pair{"reshade.addon_missing", "mods/ReplayEditor.dll"},
        std::pair{"reshade.no_reshade", "XIAOHU_MOD_HOST_API=1"},
        std::pair{"export.problem.ffmpeg", "ReplayEditor/ffmpeg/ffmpeg.exe"}})
    {
        const auto message = catalog.Find(key);
        Check(message && std::string_view(message).find(expected) != std::string_view::npos,
              code + "/" + key + " missing " + expected);
    }
}

// Require feature keys even if an entry disappears from every catalog at once.
static void CheckEditorLabels(const Table& english)
{
    for (const auto key : {
        "audio.add_ambience", "audio.add_effect", "audio.add_key", "audio.add_music",
        "audio.ambience_file", "audio.ambience_lane", "audio.apply", "audio.cancel",
        "audio.crossfade", "audio.duck", "audio.duck_game", "audio.duration",
        "audio.effect_file", "audio.effects_lane", "audio.fade_in", "audio.fade_out",
        "audio.file", "audio.gain", "audio.game_curve", "audio.loop_end", "audio.loop_start",
        "audio.mute", "audio.project_mix", "audio.score_lane", "audio.solo", "audio.source_in",
        "audio.time", "camera.attached",
        "camera.back", "camera.front", "camera.look_at", "camera.preset_distance", "camera.side",
        "camera.top", "fx.cool", "fx.export_look", "fx.high_contrast", "fx.intensity", "fx.noir",
        "fx.original", "fx.preset", "fx.preview", "fx.vintage", "fx.warm", "marker.blend.dolly",
        "marker.blend.ease", "ui.archive", "ui.archive_confirm", "ui.back", "ui.clip_filter",
        "ui.continuous", "ui.custom_spline", "ui.delete_marker_confirm", "ui.dolly_hint",
        "ui.dolly_missing_target", "ui.dolly_preview", "ui.duplicate", "ui.earlier", "ui.favourite",
        "ui.home", "ui.hotkey_hint", "ui.later", "ui.library_order", "ui.longest_first",
        "ui.marker_time", "ui.name_order", "ui.natural", "ui.no_matches", "ui.per_segment",
        "ui.playhead", "ui.remove_segment_confirm", "ui.rotation", "ui.split_segment", "ui.trim_in",
        "ui.trim_out",
        "edit.save_still", "home.finished_movies", "movies.date", "movies.delete_confirm",
        "movies.empty", "movies.frames", "movies.no_matches", "movies.open_folder",
        "movies.preview_unavailable", "movies.refresh", "movies.resolution", "movies.sort.largest",
        "movies.title", "movies.type", "movies.type.png_sequence", "movies.type.video",
        "notice.still_saved",
        "actor.empty", "actor.focus", "actor.kind.ped", "actor.kind.player", "actor.kind.prop",
        "actor.kind.vehicle", "actor.panel_title", "actor.pick_attach", "actor.pick_look_at",
        "camera.orbit", "gallery.has_3d", "marker.dof_focus_target", "marker.orbit_pitch",
        "marker.orbit_yaw", "marker.roll", "marker.use_freecam",
        "scene.active", "scene.enter", "scene.exit", "scene.export", "scene.failed",
        "scene.fly", "guide.title", "now.record", "say.load_first", "scene.freecam_off", "scene.freecam_on", "scene.loading",
        "scene.no_host", "scene.no_track", "scene.puppets_failed_partial", "scene.puppets_loading",
        "scene.ready", "segment.badge_3d", "segment.badge_picture", "segment.export_as_3d",
        "segment.export_as_picture", "segment.host_lacks_3d", "segment.switch_3d",
        "segment.switch_picture",
        "scene.save_still", "shake.preset", "help.window_title", "help.show_button",
        "overlay.title_style", "overlay.dip_black", "overlay.wipe_left", "overlay.iris_in",
        "overlay.letterbox_in", "keys.undo", "keys.redo",
        "home.director", "director.title", "director.rehearse", "director.teardown",
        "director.action", "director.cut", "director.cast", "director.actors",
        "director.place_at_camera", "director.capture_pose", "director.save_scene",
        "director.load_scene", "director.world", "director.weather_override",
        "director.time_override", "director.theatre_locked",
        "director.anim_title", "director.anim_no.dict", "director.anim_no.host", "director.anim.wave",
        "help.section.director", "help.cmd.director_stage", "help.cmd.director_record",
        "help.cmd.director_place", "help.cmd.director_pose", "help.cmd.director_scenes",
        "settings.scene_max_props",
        "props.title", "props.place", "props.take_seen", "props.snap", "props.held_by",
        "props.slot.right_hand", "props.known.sprinkler"})
    {
        const auto value = english.Find(key);
        Check(value && *value, std::string("Missing editor label: ") + key);
    }
}

int main(int argc, char** argv)
{
    try
    {
        const std::filesystem::path folder = argc > 1 ? argv[1] : "editor/lang";
        std::ifstream source(folder / "en.lang", std::ios::binary);
        Table english;
        std::string text{std::istreambuf_iterator<char>(source), {}};
        Check(Parse(text, english) && english.Size() >= 1070, "English catalog");
        CheckEditorLabels(english);
        CheckPortCatalog(english, "en");
        for (const auto code : {"de","es","es-MX","fr","it","ja","ko","pl","pt-BR","ru","tr","zh-CN","zh-TW"})
        {
            auto table = Load(folder, code);
            Check(table && table->code == code && table->problems.empty() &&
                table->Size() == english.Size(), code);
            CheckPortCatalog(*table, code);
            english.Each([&](std::string_view key, const char* value) {
                const auto translation = table->Find(key.data());
                Check(translation && *translation, std::string(code) + "/" + key.data());
                auto expected = Placeholders(value);
                auto actual = Placeholders(translation);
                std::sort(expected.begin(), expected.end());
                std::sort(actual.begin(), actual.end());
                Check(expected == actual, std::string(code) + "/" + key.data());
            });
        }
        SetActive(Load(folder, Choose("auto", "FR_ca")));
        Check(std::string(ActiveCode()) == "fr", "regional fallback");
        const auto french = TR("alert.title", "Alert");
        Check(std::string(french) == "Alerte", "French title");
        Check(std::string(TR("missing", "English")) == "English", "missing key");
        Check(Choose("zh_hant", "fr") == "zh-TW", "explicit locale");
        Check(!Load(folder, "en-US") && !Load(folder, "unknown"), "English fallback");
        Check(FileCandidates("../outside").empty(), "unsafe code");
        SetActive(Load(folder, "pseudo"));
        Check(TRF("count", "{n} clips", {{"n","42"}}).find("42") != std::string::npos, "pseudo format");
        Check(std::string(french) == "Alerte", "pointer retained across switches");
        SetActive(nullptr);
        std::cout << "14 catalogs, " << english.Size() << " keys each; locale checks passed\n";
        return 0;
    }
    catch (const std::exception& problem)
    {
        std::cerr << problem.what() << '\n';
        return 1;
    }
}
