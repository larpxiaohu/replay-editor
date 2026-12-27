// SPDX-License-Identifier: GPL-3.0-only
#include "replay_editor/editor_ui.hpp"
#include "xiaohu_widgets.hpp"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <bitset>
#include <cstdio>
#include <string_view>
#include <utility>

namespace replay_editor::ui {
namespace {
constexpr ImU32 paper = xh::text, gold = xh::amberLight;
using xh::beside;
using xh::heading;

void exportLook(const Snapshot& s, Services& api) {
    if (!xh::CollapsingHeader(api.label("fx.export_look","Export colour look"))) return;
    bool live = s.liveLook;
    if (xh::Checkbox(api.label("fx.live","Show look, bars and grain in the picture"), &live)) {
        Command show{Action::setLiveLook};
        show.value = live ? 1 : 0;
        api.submit(show);
    }
    const char* names[] = {
        api.label("fx.original","Original"),
        api.label("fx.warm","Warm"),
        api.label("fx.cool","Cool"),
        api.label("fx.noir","Noir"),
        api.label("fx.vintage","Vintage"),
        api.label("fx.high_contrast","High contrast"),
        api.label("fx.sepia","Sepia"),
        api.label("fx.bleach_bypass","Bleach bypass"),
        api.label("fx.teal_orange","Teal & orange"),
        api.label("fx.vivid","Vivid"),
        api.label("fx.matte","Matte film"),
        api.label("fx.western","Western")
    };
    auto grade = s.exportGrade;
    int selected = std::clamp(static_cast<int>(grade.look), 0, static_cast<int>(IM_ARRAYSIZE(names) - 1));
    bool changed = xh::Combo(api.label("fx.preset","Preset"), &selected, names, IM_ARRAYSIZE(names));
    grade.look = static_cast<replay::fx::Look>(selected);
    float percent = grade.intensity * 100.f;
    if (xh::SliderFloat(api.label("fx.intensity","Intensity"), &percent, 0, 100, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.intensity = percent / 100.f;
        changed = true;
    }
    float satPct = grade.saturation * 100.f;
    if (xh::SliderFloat(api.label("fx.saturation","Saturation"), &satPct, 0, 200, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.saturation = satPct / 100.f;
        changed = true;
    }
    float conPct = grade.contrast * 100.f;
    if (xh::SliderFloat(api.label("fx.contrast","Contrast"), &conPct, 50, 150, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.contrast = conPct / 100.f;
        changed = true;
    }
    float briPct = grade.brightness * 100.f;
    if (xh::SliderFloat(api.label("fx.brightness","Brightness"), &briPct, -30, 30, "%+.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.brightness = briPct / 100.f;
        changed = true;
    }
    float vigPct = grade.vignette * 100.f;
    if (xh::SliderFloat(api.label("fx.vignette","Vignette"), &vigPct, 0, 100, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        grade.vignette = vigPct / 100.f;
        changed = true;
    }
    if (!replay::fx::gradeIsIdentity(grade) && xh::small_button(api.label("fx.reset","Reset colour look"))) {
        grade = replay::fx::Grade{};
        changed = true;
    }
    if (changed) {
        Command cmd{Action::setExportGrade};
        cmd.exportGrade = grade;
        api.submit(cmd);
    }
    xh::note(api.label("fx.preview","Swatches (original above, preview below)"));
    constexpr replay::fx::Rgb swatches[] = {{0,0,0},{.25f,.25f,.25f},{.5f,.5f,.5f},{1,1,1},
        {.75f,.5f,.375f},{.5f,.625f,.25f},{.25f,.5f,.75f},{.75f,.25f,.375f}};
    const auto pos = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x / IM_ARRAYSIZE(swatches);
    const float h = ImGui::GetTextLineHeight();
    for (int row=0; row<2; ++row) {
        for (int i=0; i<IM_ARRAYSIZE(swatches); ++i) {
            auto c = row ? replay::fx::gradeColor(swatches[i],grade) : swatches[i];
            ImGui::GetWindowDrawList()->AddRectFilled({pos.x+i*w,pos.y+row*h}, {pos.x+(i+1)*w,pos.y+(row+1)*h},
                ImGui::ColorConvertFloat4ToU32({c[0],c[1],c[2],1}));
        }
    }
    ImGui::Dummy({w*IM_ARRAYSIZE(swatches),2*h});
}

std::string formatChord(const replay::input::Binding& chord) { return first_run::chord_name(chord); }

const replay::input::Bindings& bindingsOf(Services& api) {
    const auto* draft = api.settingsDraft();
    return draft ? draft->bindings : replay::input::default_bindings;
}
std::string filled(const Snapshot& s, Services& api, first_run::Text text) {
    return first_run::fill(api.label(text.key, text.english),
        s.padInUse ? first_run::Device::pad : first_run::Device::keyboard, bindingsOf(api));
}
std::string filled(const Snapshot& s, Services& api, const char* key, const char* english) {
    return filled(s, api, first_run::Text{key, english});
}
// The log's wording is not the player's.
std::string sayStatus(Services& api, const std::string& status) {
    return first_run::spoken(status, [&](const char* key, const char* english) { return api.label(key, english); });
}

void statusLine(const Snapshot& s, Services& api) {
    const auto words = sayStatus(api, s.status);
    if (!words.empty()) ImGui::TextWrapped("%s", words.c_str());
}

// The choices of the film's settings, in the player's language.
struct Choices {
    std::vector<std::string> words;
    std::vector<const char*> list;
    Choices(std::initializer_list<std::string> all) : words(all) { for (const auto& one : words) list.push_back(one.c_str()); }
    Choices(const Choices&) = delete;
    int count() const { return static_cast<int>(list.size()); }
};
// The order is that of replay::settings::codecs.
Choices codecChoices(Services& api) {
    const std::string cpu = std::string(" - ") + api.label("export.encoder.cpu", "CPU (slower)");
    return {"H.264 (NVIDIA)", "HEVC (NVIDIA)", "AV1 (NVIDIA)", "H.264 (AMD)", "HEVC (AMD)", "AV1 (AMD)",
            "H.264 (Intel)", "HEVC (Intel)", "AV1 (Intel)", "H.264" + cpu, "HEVC" + cpu, "AV1" + cpu, "ProRes (.mov)", "DNxHR (.mov)",
            api.label("export.preset.ffv1", "FFV1 lossless (master)"), api.label("export.preset.png", "PNG sequence")};
}
Choices qualityChoices(Services& api) {
    return {api.label("quality.low", "Low"), api.label("export.grain.medium", "Medium"), api.label("quality.high", "High"), "Ultra"};
}
Choices blurChoices(Services& api) {
    const std::string light = api.label("export.grain.light", "Light"), medium = api.label("export.grain.medium", "Medium"),
        heavy = api.label("export.grain.heavy", "Heavy");
    return {api.label("common.off_cap", "Off"), light + " (90°)", medium + " (180°)", heavy + " (270°)", heavy + " (360°)"};
}
Choices barChoices(Services& api) { return {api.label("common.off_cap", "Off"), "2.39:1", "2.00:1", "1.85:1"}; }
Choices grainChoices(Services& api) {
    return {api.label("common.off_cap", "Off"), api.label("export.grain.light", "Light"), api.label("export.grain.medium", "Medium"),
            api.label("export.grain.heavy", "Heavy")};
}
std::string presetName(Services& api, std::size_t which) {
    using replay::exporting::Preset;
    switch (static_cast<Preset>(which)) {
    case Preset::original: return api.label("export.size.recorded", "Size of the recording");
    case Preset::vertical: return api.label("export.size.upright", "Upright, for phones: 1080 x 1920, 60 fps");
    case Preset::archive: return api.label("export.size.lossless", "Lossless, size of the recording (very large)");
    case Preset::hevcHdr10: return std::string("HDR10 HEVC - ") + api.label("export.size.recorded", "Size of the recording");
    case Preset::av1Hdr10: return std::string("HDR10 AV1 - ") + api.label("export.size.recorded", "Size of the recording");
    default: return replay::exporting::presets[which].label;
    }
}
// Every language by its own name, so that it is found from any other.
constexpr const char* languageNames[] = {
    "English", "Deutsch", "Español (España)", "Español (México)", "Français", "Italiano",
    "日本語 (Japanese)", "한국어 (Korean)", "Polski", "Português (Brasil)", "Русский",
    "Türkçe", "简体中文 (Chinese, Simplified)", "繁體中文 (Chinese, Traditional)"};
static_assert(std::size(languageNames) == std::size(replay::settings::languages));

// White, with a grip at its top.
void playhead(ImDrawList* draw, float x, float top, float bottom) {
    const float u = xh::unit();
    draw->AddLine({x+u, top}, {x+u, bottom}, IM_COL32(0, 0, 0, 120), 3*u);
    draw->AddLine({x, top}, {x, bottom}, IM_COL32_WHITE, 1.8f*u);
    const ImVec2 grip[] = {{x-6*u, top}, {x+6*u, top}, {x+6*u, top+4*u}, {x, top+10*u}, {x-6*u, top+4*u}};
    draw->AddConvexPolyFilled(grip, 5, IM_COL32_WHITE);
}

void pushStableId(Id id) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(id));
    ImGui::PushID(buffer);
}

void timeText(double seconds, char (&buffer)[48]) {
    seconds = std::clamp(std::isfinite(seconds) ? seconds : 0., 0., 35999999.);
    const auto ms = static_cast<long long>(std::round(seconds*1000));
    std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld.%03lld", ms/60000, (ms/1000)%60, ms%1000);
}

void sizeText(std::uintmax_t bytes, char (&buffer)[48]) {
    const double kb = 1024.0;
    const double mb = kb * 1024.0;
    const double gb = mb * 1024.0;
    if (bytes >= static_cast<std::uintmax_t>(gb))
        std::snprintf(buffer, sizeof(buffer), "%.2f GB", static_cast<double>(bytes) / gb);
    else if (bytes >= static_cast<std::uintmax_t>(mb))
        std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(bytes) / mb);
    else if (bytes >= 1024u)
        std::snprintf(buffer, sizeof(buffer), "%.1f KB", static_cast<double>(bytes) / kb);
    else
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
}

// The small picture of a clip or film, or a quiet sign where there is none.
void thumbnail(ImDrawList* draw, ImVec2 at, ImVec2 size, std::uint64_t texture, const GalleryPreview* image) {
    const float r = 5 * xh::unit();
    const ImVec2 end{at.x + size.x, at.y + size.y};
    if (!ImGui::IsRectVisible(at, end)) return; // up to 720 small rectangles each
    draw->AddRectFilled(at, end, xh::bed, r);
    if (texture) draw->AddImageRounded(static_cast<ImTextureID>(texture), at, end, {0, 0}, {1, 1}, IM_COL32_WHITE, r);
    else if (image && image->width > 0 && image->height > 0) {
        const float w = size.x / static_cast<float>(image->width), h = size.y / static_cast<float>(image->height);
        for (int y = 0; y < image->height; ++y) for (int x = 0; x < image->width; ++x)
            draw->AddRectFilled({at.x + x * w, at.y + y * h}, {at.x + (x + 1) * w, at.y + (y + 1) * h}, image->rgba[y * image->width + x]);
    } else {
        const ImVec2 c{(at.x + end.x) / 2, (at.y + end.y) / 2};
        const float s = size.y * .17f;
        draw->AddTriangleFilled({c.x - s * .7f, c.y - s}, {c.x + s, c.y}, {c.x - s * .7f, c.y + s}, xh::edgeHover);
    }
    draw->AddRect(at, end, xh::edgeStrong, r);
}

void drawPreviewPixels(const GalleryPreview& image, ImVec2 size) {
    const auto pos = ImGui::GetCursorScreenPos();
    if (ImGui::IsRectVisible(size)) {
        auto* draw = ImGui::GetWindowDrawList();
        const float cw = size.x / static_cast<float>(image.width);
        const float ch = size.y / static_cast<float>(image.height);
        for (int y = 0; y < image.height; ++y) {
            for (int x = 0; x < image.width; ++x) {
                const ImVec2 a{pos.x + x * cw, pos.y + y * ch};
                draw->AddRectFilled(a, {pos.x + (x + 1) * cw, pos.y + (y + 1) * ch},
                                    image.rgba[y * image.width + x]);
            }
        }
    }
    ImGui::Dummy(size);
}

bool row(const char* label) {
    return xh::row(label, false, label, nullptr, nullptr, 0, xh::text, true);
}

bool confirmRemoval(Id owner, Id item, const char* action, const char* question, Services& api, ImVec2 size = {0, 0}) {
    ImGui::PushID(std::to_string(owner).c_str());
    ImGui::PushID(std::to_string(item).c_str());
    if (xh::button(action, size)) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    if (ImGui::BeginPopupModal("##confirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize | xh::bare)) {
        ImGui::TextUnformatted(question);
        const bool cancel = xh::button(api.label("help.cancel", "Cancel"));
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        confirmed = xh::danger(action);
        if (cancel || confirmed || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::PopID();
    return confirmed;
}

void padHint(const char* glyph, ImU32 color, const char* caption) {
    const float size = ImGui::GetTextLineHeight();
    const auto pos = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddCircleFilled({pos.x + size/2, pos.y + size/2}, size/2, color);
    draw->AddText({pos.x + (size-ImGui::CalcTextSize(glyph).x)/2, pos.y}, IM_COL32_WHITE, glyph);
    ImGui::Dummy({size,size});
    ImGui::SameLine();
    ImGui::TextUnformatted(caption);
}

template<typename Range, typename Entry>
bool targetPicker(const char* label, Id& selected, const Range& choices, Entry entry, Services& api) {
    char unresolved[24];
    std::snprintf(unresolved, sizeof(unresolved), "#%llu", static_cast<unsigned long long>(selected));
    const char* none = api.label("common.none", "None");
    const char* preview = selected ? unresolved : none;
    for (const auto& choice : choices) {
        if (selected && entry(choice).id == selected) preview = entry(choice).name.c_str();
    }
    if (!xh::BeginCombo(label, preview)) return false;
    const Id previous = selected;
    if (ImGui::Selectable(none, !selected)) selected = 0;
    for (const auto& choice : choices) {
        const auto& item = entry(choice);
        if (!item.id) continue;
        pushStableId(item.id);
        const auto pos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##target", selected == item.id)) selected = item.id;
        ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), item.name.c_str());
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return previous != selected;
}

bool targetBinding(TargetBinding& binding, const char* label, const char* boneLabel,
                   const Snapshot& snapshot, Services& api) {
    bool changed = targetPicker(label, binding.entity, snapshot.cameraTargets,
        [](const CameraTarget& target) -> const NamedTarget& { return target.entity; }, api);
    if (changed) binding.bone = 0;
    for (const auto& target : snapshot.cameraTargets) {
        if (!binding.entity || target.entity.id != binding.entity) continue;
        if (!target.bones.empty() || binding.bone)
            changed |= targetPicker(boneLabel, binding.bone, target.bones,
                [](const NamedTarget& bone) -> const NamedTarget& { return bone; }, api);
        break;
    }
    return changed;
}

bool splineInspector(Marker& marker, const Snapshot& snapshot, Services& api) {
    if (!xh::TreeNode(api.label("marker.spline_options", "Spline Options"))) return false;
    bool own = marker.spline.has_value();
    bool changed = xh::Checkbox(api.label("ui.custom_spline", "Override spline defaults"), &own);
    auto settings = marker.spline.value_or(snapshot.splineDefaults);
    ImGui::BeginDisabled(!own);
    int profile = static_cast<int>(settings.profile);
    const char* profiles[] = {api.label("ui.natural", "Natural"), api.label("ui.continuous", "Continuous"),
                              api.label("ui.per_segment", "Per Segment")};
    if (xh::Combo(api.label("spline.profile", "Speed Profile"), &profile, profiles, 3)) {
        settings.profile = static_cast<SplineProfile>(profile);
        changed = true;
    }
    const auto slider = [&](const char* key, const char* fallback, float& value) {
        return xh::SliderFloat(api.label(key, fallback), &value, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    };
    ImGui::BeginDisabled(settings.profile == SplineProfile::natural);
    changed |= slider("spline.curve_shape", "Curve Shape", settings.curveShape);
    ImGui::EndDisabled();
    changed |= slider("spline.ease_in", "Ease In", settings.easeIn);
    changed |= slider("spline.ease_out", "Ease Out", settings.easeOut);
    changed |= slider("spline.weight", "Camera Weight", settings.weight);
    ImGui::EndDisabled();
    ImGui::TreePop();
    if (changed) marker.spline = own ? std::optional<SplineSettings>(settings) : std::nullopt;
    return changed;
}
}

void EditorUi::drawCaptureHud(bool recording, bool bufferSaved, Services& api, bool stillSaved,
                              double recordingSeconds) {
    // The open editor's bar tells about the recording itself; the rest goes below it.
    const bool bar = barFrame_ && barFrame_ + 1 >= ImGui::GetFrameCount();
    recording = recording && !bar;
    if (!recording && !bufferSaved && !stillSaved) return;
    const auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(bar ? ImVec2{hudRight_, barBottom_ + 12} : ImVec2{view->WorkPos.x + view->WorkSize.x - 12, view->WorkPos.y + 12},
                            ImGuiCond_Always, {1, 0});
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                           ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##capture_status", nullptr, flags)) {
        xh::shell();
        const float em = ImGui::GetFontSize(), u = xh::unit(), size = em * 1.1f;
        auto* draw = ImGui::GetWindowDrawList();
        if (recording) {
            const int whole = static_cast<int>(std::clamp(std::isfinite(recordingSeconds) ? recordingSeconds : 0., 0., 359999.));
            char clock[24];
            std::snprintf(clock, sizeof(clock), "%d:%02d", whole / 60, whole % 60);
            const char* word = api.label("notice.rec", "REC");
            const auto at = ImGui::GetCursorScreenPos();
            const ImVec2 dot{at.x + 7 * u, at.y + size * .56f};
            for (int i = 3; i > 0; --i) draw->AddCircleFilled(dot, (4.5f + 1.6f * float(i)) * u, xh::fade(xh::live, 20));
            draw->AddCircleFilled(dot, 4.5f * u, xh::live);
            const float from = at.x + 21 * u, time = from + xh::text_size(word).x * 1.1f + 9 * u;
            xh::strong(draw, size, {from, at.y}, xh::bad, word);
            const float wide = xh::figures(draw, size, {time, at.y}, xh::text, clock);
            ImGui::Dummy({time + wide - at.x, size * 1.1f});
        }
        const auto done = [&](const char* words) {
            const auto at = ImGui::GetCursorScreenPos();
            const ImVec2 tick[] = {{at.x + 2 * u, at.y + em * .55f}, {at.x + 6 * u, at.y + em * .82f}, {at.x + 13 * u, at.y + em * .25f}};
            draw->AddPolyline(tick, 3, xh::good, 0, 2 * u);
            draw->AddText({at.x + 20 * u, at.y}, xh::text, words);
            ImGui::Dummy({20 * u + ImGui::CalcTextSize(words).x, em * 1.1f});
        };
        if (bufferSaved) done(api.label("notice.clip_saved", "CLIP SAVED"));
        if (stillSaved) done(api.label("notice.still_saved", "STILL SAVED"));
    }
    ImGui::End();
}

std::size_t cameraKeyCount(const Snapshot& s) noexcept {
    return static_cast<std::size_t>(std::count_if(s.markers.begin(), s.markers.end(),
        [](const Marker& m) { return m.camera != Camera::recorded; }));
}

first_run::Step guideStep(const Snapshot& s) noexcept {
    first_run::Facts f;
    f.canRecord = s.canRecord;
    f.recording = s.recording;
    f.saving = s.saving;
    f.hasClips = !s.clips.empty();
    f.clipOpen = s.activeClip != 0;
    f.clip3d = s.clipHasSceneTrack;
    f.host3d = s.hostHasSceneReplay;
    f.in3d = s.sceneReplayActive;
    f.loading3d = s.scenePuppetsPending > 0 && s.scenePuppetsReady == 0;
    f.cameraKeys = cameraKeyCount(s);
    f.played = s.shotPlayed;
    f.exporting = s.exporting;
    f.exported = s.exportedOnce;
    return first_run::next_step(f);
}

void EditorUi::drawToast(const std::string& text) {
    if (text.empty()) return;
    const auto* view = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    const bool bar = barFrame_ && barFrame_ + 1 >= ImGui::GetFrameCount();
    ImGui::SetNextWindowPos({view->WorkPos.x + view->WorkSize.x * .5f, bar ? barBottom_ + em : view->WorkPos.y + em * 2.f},
                            ImGuiCond_Always, {.5f, 0.f});
    if (ImGui::Begin("##replay_toast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav)) {
        xh::shell();
        const auto at = ImGui::GetCursorScreenPos();
        ImGui::Indent(em * .7f);
        ImGui::PushTextWrapPos(std::min(em * 46.f, view->WorkSize.x * .8f));
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::GetWindowDrawList()->AddRectFilled({at.x, at.y + em * .1f}, {at.x + 3 * xh::unit(), ImGui::GetItemRectMax().y - em * .1f},
                                                  xh::amber, 1.5f * xh::unit());
        ImGui::Unindent(em * .7f);
    }
    ImGui::End();
}

void EditorUi::drawNowLine(const Snapshot& s, Services& api, bool editorOpen) {
    // The steps from the first recording to the first film say nothing on the other pages.
    const char* own = nullptr;
    if (editorOpen && !s.exporting && !s.recording && !s.saving) {
        if (page_ == Page::projects && s.activeProject)
            own = s.segments.empty() ? api.label("film.empty", "Add your first clip. Clips are laid one behind the other.")
                : s.padInUse ? api.label("film.what", "A project puts several clips into one film: in the order you like, cut to the beat of a song.")
                : api.label("film.hint", "Pull the ends of a clip to trim it, its middle to move it. Ctrl + wheel zooms.");
        else if (page_ == Page::director || page_ == Page::settings || page_ == Page::movies) own = "";
    }
    const bool pages = editorOpen && s.padInUse && barFrame_ && barFrame_ + 1 >= ImGui::GetFrameCount();
    if (own && !*own && !pages) return;
    const auto* view = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    // Over the time line, at its left end, while that takes the lower edge.
    const bool above = editorOpen && nowTop_ > 0 && barFrame_ && barFrame_ + 1 >= ImGui::GetFrameCount();
    if (above) ImGui::SetNextWindowPos({view->WorkPos.x + em * .75f, nowTop_ - em * .6f}, ImGuiCond_Always, {0.f, 1.f});
    else ImGui::SetNextWindowPos({view->WorkPos.x + view->WorkSize.x * .5f, view->WorkPos.y + view->WorkSize.y - em * .5f},
                                 ImGuiCond_Always, {.5f, 1.f});
    if (ImGui::Begin("##replay_now", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav)) {
        // The middle of an ultrawide picture, never a line across all of it.
        xh::shell();
        const float most = std::min(em * 64.f, above ? std::max(em * 20.f, hudRight_ - view->WorkPos.x - em * 3.f) : view->WorkSize.x * .92f);
        ImGui::PushTextWrapPos(most);
        const auto step = guideStep(s);
        ImGui::PushStyleColor(ImGuiCol_Text, gold);
        if (own) { if (*own) ImGui::TextUnformatted(own); }
        else if (s.shotPreview && !editorOpen)
            ImGui::TextUnformatted(filled(s, api, "now.playing", "Playing your shot. {play} goes back to flying.").c_str());
        else if (!editorOpen && s.director.rehearsing && s.recording)
            ImGui::TextUnformatted(filled(s, api, "now.stop", "Recording. {record} stops and saves the clip.").c_str());
        else if (!editorOpen && !s.sceneFreecamActive && !s.exporting)
            ImGui::TextUnformatted((filled(s, api, "", "{open}: ") + api.label("help.fly.editor", "Back to the editor")).c_str());
        else
            ImGui::TextUnformatted(filled(s, api, first_run::line(step, editorOpen)).c_str());
        ImGui::PopStyleColor();
        if (pages) // nothing else on the picture names these buttons
            xh::key_line((std::string("A: ") + api.label("help.pad.select", "Choose") + "    B: " + api.label("help.pad.back", "Back") +
                          "    LB / RB: " + api.label("help.pad.pages", "The page before / after")).c_str(), most);
        if (!editorOpen && s.director.freecamActive && !s.exporting) {
            std::string keys = s.padInUse ? "A: " : "M: ";
            if (s.director.actors.empty()) keys.clear();
            else keys += api.label("director.place_at_camera", "Place at Free Camera");
            keys += "    " + filled(s, api, "", "{still}: ") + api.label("help.cmd.save_still", "Save a photo");
            xh::key_line(keys.c_str(), most);
            xh::key_line(s.padInUse
                ? api.label("fly.move_pad", "Sticks move and look    LT / RT down / up    LB / RB slower / faster    D-pad up / down zoom")
                : api.label("fly.move_keys", "WASD move    Mouse look    Q / E down / up    Shift / Ctrl faster / slower    Wheel speed    Alt + wheel zoom"), most);
        }
        if (!editorOpen && s.sceneFreecamActive && !s.exporting) {
            char now[48], end[48];
            timeText(s.playheadSeconds, now);
            double length = s.trimEndSeconds;
            for (const auto& clip : s.clips)
                if (length < 0. && clip.id == s.activeClip) length = clip.durationSeconds;
            timeText(length, end);
            ImGui::Text("%s / %s    %s: %zu", now, end, api.label("edit.markers", "Camera keys"), cameraKeyCount(s));
            xh::key_line(filled(s, api, "fly.keys",
                "{key} camera key    {time} time    {play} play the shot    {undo} undo    {still} photo    {back} editor").c_str(), most);
            xh::key_line(s.padInUse
                ? api.label("fly.move_pad", "Sticks move and look    LT / RT down / up    LB / RB slower / faster    D-pad up / down zoom")
                : api.label("fly.move_keys", "WASD move    Mouse look    Q / E down / up    Shift / Ctrl faster / slower    Wheel speed    Alt + wheel zoom"), most);
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

void EditorUi::guide(const Snapshot& s, Services& api) {
    if (!s.guideVisible) return;
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto step = guideStep(s);
    const auto done = first_run::rows_done(step);
    heading(t("guide.title", "YOUR FIRST CLIP"));
    for (std::size_t i = 0; i < first_run::row_count; ++i) {
        const auto text = first_run::row(i);
        const auto pos = ImGui::GetCursorScreenPos();
        const float size = ImGui::GetTextLineHeight();
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 middle{pos.x + size * .5f, pos.y + size * .5f};
        if (i < done) draw->AddCircleFilled(middle, size * .28f, gold);
        else draw->AddCircle(middle, size * .28f, i == done ? gold : xh::quiet, 0, i == done ? 2.f : 1.f);
        ImGui::Dummy({size, size});
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, i == done ? gold : i < done ? xh::quiet : paper);
        ImGui::Text("%zu. %s", i + 1, t(text.key, text.english));
        ImGui::PopStyleColor();
    }
    ImGui::PushID("guide");
    using first_run::Step;
    const auto send = [&](Action action, Id clip = 0) {
        api.submit({action, clip, 0, 0., {}, s.activeProject, s.activeSegment});
    };
    switch (step) {
    case Step::record: if (xh::primary(t("home.start_recording", "Start Recording"))) send(Action::toggleRecording); break;
    case Step::stop: if (xh::primary(t("home.stop_recording", "Stop Recording"))) send(Action::toggleRecording); break;
    case Step::open:
        if (xh::primary(t("guide.open_newest", "Open the newest clip")) && !s.clips.empty())
            api.submit({Action::openClip, s.clips.front().id});
        break;
    case Step::enter: case Step::loading: case Step::firstKey: case Step::secondKey:
        if (xh::primary(t("scene.fly", "Fly the camera"))) send(Action::flyCamera, s.activeClip);
        break;
    case Step::play:
        if (xh::primary(t("guide.play_shot", "Play my shot"))) send(Action::scenePlayShot, s.activeClip);
        break;
    case Step::flat: case Step::exportVideo:
        if (xh::primary(t("edit.export", "Export video"))) send(Action::exportClip, s.activeClip);
        break;
    case Step::done:
        if (xh::primary(t("home.finished_movies", "Finished Movies"))) {
            page_ = Page::movies;
            api.submit({Action::refreshMovies});
        }
        break;
    default: break;
    }
    if (step != Step::loadGame && step != Step::saving && step != Step::exporting) beside(t("guide.close", "Close the guide"));
    if (xh::button(t("guide.close", "Close the guide"))) api.submit({Action::toggleGuide});
    ImGui::PopID();
    ImGui::Separator();
}
} // the panel is a file of its own
#include "camera_panel.hpp"
#include "clip_world_panel.hpp"
namespace replay_editor::ui {

bool EditorUi::stopExport(Services& api, bool exporting, bool pressed) {
    if (pressed) ImGui::OpenPopup("##stop_export");
    if (!ImGui::BeginPopupModal("##stop_export", nullptr, ImGuiWindowFlags_AlwaysAutoResize | xh::bare)) return false;
    ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 26.f, ImGui::GetMainViewport()->WorkSize.x * .8f));
    ImGui::TextUnformatted(api.label("export.stop_ask", "Stop writing the film? What is written so far is thrown away."));
    ImGui::PopTextWrapPos();
    const bool on = xh::button(api.label("export.go_on", "Go on writing"));
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    const bool stop = xh::danger(api.label("export.cancel", "Cancel export"));
    if (on || stop || !exporting || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return stop && exporting;
}

void EditorUi::drawFrozenShotHud(const Snapshot& s, Services& api, bool open) {
    const auto& f = s.frozen;
    const bool opens = open && !frozenOpen_;
    frozenOpen_ = open;
    if (!f.active || f.exporting) return;
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({view->WorkPos.x + 12, view->WorkPos.y + 12}, ImGuiCond_Always, {0, 0});
    if (!f.bannerVisible && !open) {
        constexpr auto pillFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
        if (ImGui::Begin("##frozen_shot_pill", nullptr, pillFlags)) {
            xh::shell();
            ImGui::TextUnformatted(filled(s, api, "frozen.pill_keys", "FROZEN SHOT  |  {hide}: Show the controls  |  {open}: Use the buttons").c_str());
            if (!f.hasTitlePublisher) {
                ImGui::PushStyleColor(ImGuiCol_Text, xh::warn);
                ImGui::TextUnformatted(t("frozen.no_title_publisher_short",
                    "Far from where you stand, objects may be missing."));
                ImGui::PopStyleColor();
            }
        }
        ImGui::End();
        return;
    }

    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowSizeConstraints({std::min(em * 28.f, view->WorkSize.x - 24.f), 0.f}, {std::min(em * 37.f, view->WorkSize.x - 24.f),
                                                       std::max(120.f, view->WorkSize.y - 24.f)});
    const auto flags = xh::bare | ImGuiWindowFlags_AlwaysAutoResize |
                       ImGuiWindowFlags_NoSavedSettings | (open ? 0 : ImGuiWindowFlags_NoFocusOnAppearing);
    if (opens) ImGui::SetNextWindowFocus();
    if (ImGui::Begin("Frozen Shot###victory_frozen_shot", nullptr, flags)) {
        xh::shell();
        bool shut = xh::title_band("Replay", open);
        heading(t("frozen.title", "FROZEN SHOT"));
        if (!f.hasTitlePublisher) {
            ImGui::PushStyleColor(ImGuiCol_Text, xh::warn);
            ImGui::TextWrapped("%s", t("frozen.no_title_publisher",
                "Far from where you stand, objects may be missing from the picture."));
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
        const float line = std::max(em * 24.f, ImGui::GetContentRegionAvail().x);
        // The keys fly the camera while this window is only looked at.
        if (open) {}
        else if (s.padInUse) {
            xh::key_line(t("frozen.controls_pad",
                "Left stick: Move  |  Right stick: Look  |  LT / RT: Down / Up  |  LB / RB: Slower / Faster  |  D-pad: Speed and zoom"), line);
            xh::key_line(t("frozen.actions_pad",
                "A: Set a camera point  |  B: Remove the last  |  X: Play  |  Y: Photo  |  View: Hide this"), line);
        } else {
            xh::key_line(t("frozen.controls_kb",
                "Mouse: Look  |  WASD: Move  |  Q / E: Down / Up  |  Shift / Ctrl: Faster / Slower  |  Wheel: Speed  |  Page Up / Down: Zoom"), line);
            xh::key_line(filled(s, api, "frozen.actions_keys",
                "M: Set a camera point  |  V: Play  |  {still}: Photo  |  {export}: Export  |  H: Hide this  |  {fly}: Back to the game").c_str(), line);
        }
        if (!open) {
            xh::key_line(filled(s, api, "frozen.use_buttons", "{open}: Use the buttons in this window").c_str(), line);
            ImGui::Separator();
        }

        ImGui::Text("%s %.0f deg  |  %s %.1f m/s", t("marker.fov", "Field of View"), f.fov,
            t("marker.speed", "Speed"), f.baseSpeed * f.speedScale);

        float speedScale = f.speedScale;
        if (xh::SliderFloat(t("frozen.speed_scale", "Flying speed"), &speedScale, 0.05f, 4.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
            Command cmd{Action::frozenSetSpeedScale};
            cmd.value = speedScale;
            api.submit(cmd);
        }
        float fov = f.fov;
        if (xh::SliderFloat(t("marker.fov", "Field of View"), &fov, 10.0f, 100.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp)) {
            Command cmd{Action::frozenSetFov};
            cmd.value = fov;
            api.submit(cmd);
        }
        if (xh::TreeNode(t("frozen.tuning", "Camera tuning"))) {
            float sens = f.lookSensitivity;
            if (xh::SliderFloat(t("settings.look_sensitivity", "Look sensitivity"), &sens, 0.1f, 5.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
                Command cmd{Action::frozenSetSensitivity};
                cmd.value = sens;
                api.submit(cmd);
            }
            float smooth = f.smoothing;
            if (xh::SliderFloat(t("settings.flight_smoothing", "Smooth flying"), &smooth, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
                Command cmd{Action::frozenSetSmoothing};
                cmd.value = smooth;
                api.submit(cmd);
            }
            bool invY = f.invertLookY;
            if (xh::Checkbox(t("settings.invert_look_y", "Invert up and down"), &invY)) {
                Command cmd{Action::frozenSetInvertY};
                cmd.value = invY ? 1.0 : 0.0;
                api.submit(cmd);
            }
            ImGui::TreePop();
        }

        ImGui::Separator();
        ImGui::Text("%s: %zu", t("frozen.dolly_markers", "Camera points"), f.markerCount);
        if (f.markerCount < 2) {
            xh::note(t("frozen.dolly_need_two",
                "Set two or more points. The camera then moves from one to the next while the world stands still."));
        }
        double duration = f.durationSeconds;
        double minDur = 0.5, maxDur = 30.0;
        if (xh::SliderScalar(t("frozen.duration", "Shot duration"), ImGuiDataType_Double,
                &duration, &minDur, &maxDur, "%.1f s", ImGuiSliderFlags_AlwaysClamp)) {
            Command cmd{Action::frozenSetDuration};
            cmd.value = duration;
            api.submit(cmd);
        }
        if (f.canSlow) {
            std::array<std::string, std::size(worldSpeeds)> speedNames;
            std::array<const char*, std::size(worldSpeeds)> speeds;
            int speed = 0;
            for (int i = 0; i < int(speeds.size()); ++i) {
                speedNames[i] = i ? std::to_string(std::lround(worldSpeeds[i] * 100)) + " %"
                                  : t("frozen.world_stands", "0 % (stands still)");
                speeds[i] = speedNames[i].c_str();
                if (worldSpeeds[i] <= f.worldSpeed + 1e-4f) speed = i;
            }
            if (xh::Combo(t("frozen.world_speed", "World speed"), &speed, speeds.data(), int(speeds.size()))) {
                Command cmd{Action::frozenSetWorldSpeed};
                cmd.value = worldSpeeds[speed];
                api.submit(cmd);
            }
            if (f.worldSpeed > 0)
                xh::note(t("frozen.world_note",
                    "Only while the video is made: what has begun goes on this slowly, and you keep holding "
                    "what you held when the world stopped (aim, fire, walk, gas). "
                    "Play shows the camera path alone. The next video begins where this one ended."));
        }
        if (xh::button(t("frozen.add_marker", "Set a camera point")))
            api.submit({Action::frozenAddMarker});
        beside(t("frozen.remove_marker", "Remove Last"));
        ImGui::BeginDisabled(f.markerCount == 0);
        if (xh::button(t("frozen.remove_marker", "Remove Last")))
            api.submit({Action::frozenRemoveMarker});
        beside(t("frozen.clear_markers", "Clear"));
        // These cannot be brought back, so ask once there is something to lose.
        if (f.markerCount < 2) {
            if (xh::button(t("frozen.clear_markers", "Clear"))) api.submit({Action::frozenClearMarkers});
        } else if (confirmRemoval(1, 1, t("frozen.clear_markers", "Clear"),
                                  t("frozen.clear_confirm", "Remove all camera points?"), api))
            api.submit({Action::frozenClearMarkers});
        ImGui::EndDisabled();

        ImGui::BeginDisabled(f.markerCount < 2);
        if (xh::button(f.previewing ? t("frozen.stop_preview", "Stop")
                                       : t("frozen.preview_dolly", "Play")))
            api.submit({Action::frozenTogglePreview});
        beside(t("frozen.export_dolly", "Export video"));
        if (xh::primary(t("frozen.export_dolly", "Export video")))
            api.submit({Action::frozenExportDolly});
        ImGui::EndDisabled();
        beside(t("frozen.save_still", "Save Still"));
        ImGui::BeginDisabled(!f.canSaveStill);
        if (xh::button(t("frozen.save_still", "Save Still")))
            api.submit({Action::captureStill});
        ImGui::EndDisabled();
        if (!f.canSaveStill && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", t("frozen.save_still_unavailable",
                "Photos cannot be saved here."));
        }

        if (f.previewing && f.durationSeconds > 0.0) {
            double pos = std::clamp(f.previewSeconds, 0.0, f.durationSeconds);
            double zero = 0.0, total = f.durationSeconds;
            if (xh::SliderScalar(t("frozen.preview_playhead", "Time"), ImGuiDataType_Double,
                    &pos, &zero, &total, "%.2f s", ImGuiSliderFlags_AlwaysClamp)) {
                Command cmd{Action::frozenScrubPreview};
                cmd.value = pos;
                api.submit(cmd);
            }
        }

        ImGui::Separator();
        if (open) {
            exportOptionsPanel(s, api);
            exportLook(s, api);
            if (xh::button(t("frozen.fly_on", "Go on flying"))) shut = true;
        } else if (xh::button(t("frozen.hide_banner", "Hide Controls (H)"))) api.submit({Action::frozenToggleBanner});
        beside(t("frozen.exit", "Back to the game"));
        if (xh::button(t("frozen.exit", "Back to the game")))
            api.submit({Action::toggleFreecam});
        statusLine(s, api);
        if (open) {
            const bool back = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy) && !widgetOwnedCancel_ &&
                (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false));
            if (shut || back) api.submit({Action::closeEditor});
            widgetOwnedCancel_ = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        }
    }
    ImGui::End();
}

void EditorUi::drawHelpOverlay(const Snapshot& s, Services& api, bool& open) {
    if (!open) return;
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto* view = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    // Placed again when the picture changes its size, so that it is never out of reach.
    const bool resized = std::exchange(helpWidth_, view->WorkSize.x) != view->WorkSize.x;
    const auto placed = resized || std::exchange(helpHeight_, view->WorkSize.y) != view->WorkSize.y ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
    helpHeight_ = view->WorkSize.y;
    ImGui::SetNextWindowSize({std::min(em * 44.f, view->WorkSize.x - 32.f),
                              std::min(em * 40.f, view->WorkSize.y - 32.f)}, placed);
    ImGui::SetNextWindowPos({view->WorkPos.x + view->WorkSize.x * .5f, view->WorkPos.y + view->WorkSize.y * .5f},
                            placed, {.5f, .5f});
    const std::string helpWinTitle = std::string(t("help.window_title", "Replay Editor Controls & Help")) + "###victory_replay_help";
    if (ImGui::Begin(helpWinTitle.c_str(), &open, xh::bare)) {
        xh::shell();
        if (xh::title_band("Replay")) open = false;
        heading(t("help.heading", "CONTROLS & SHORTCUTS"));
        const auto& bindings = bindingsOf(api);
        const float column = ImGui::GetContentRegionAvail().x * .52f;
        auto keyRow = [&](const char* actionLabel, const std::string& keysText) {
            ImGui::Indent(em * .6f);
            ImGui::PushStyleColor(ImGuiCol_Text, xh::quiet);
            ImGui::PushTextWrapPos(column);
            ImGui::TextUnformatted(actionLabel);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::SameLine(column + em * .6f);
            ImGui::PushStyleColor(ImGuiCol_Text, gold);
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(keysText.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::Unindent(em * .6f);
        };
        // The device in the player's hands comes unfolded.
        const ImGuiTreeNodeFlags keyboardFirst = s.padInUse ? 0 : ImGuiTreeNodeFlags_DefaultOpen;
        const char* contextName = s.frozen.active ? t("frozen.title", "FROZEN SHOT")
            : page_ == Page::gallery ? t("gallery.title", "RECORDED CLIPS")
            : page_ == Page::projects ? t("home.projects", "Projects")
            : page_ == Page::movies ? t("movies.title", "FINISHED MOVIES")
            : page_ == Page::director ? t("home.director", "Director Mode")
            : page_ == Page::settings ? t("home.replay_settings", "Replay Settings")
            : page_ == Page::edit ? (s.sceneReplayActive ? t("scene.active", "In the clip")
                                                         : t("home.edit_clip", "Edit Clip"))
            : t("ui.home", "Home");
        ImGui::TextDisabled("%s: %s", t("help.current_screen", "Current screen"), contextName);
        ImGui::Separator();

        if (ImGui::BeginChild("##help_scroll", {0.f, -ImGui::GetFrameHeightWithSpacing() * 1.4f},
                              ImGuiChildFlags_NavFlattened)) {
            const auto padSection = [&] {
                if (!xh::CollapsingHeader(t("help.section.gamepad", "Controller"), ImGuiTreeNodeFlags_DefaultOpen)) return;
                keyRow(t("help.cmd.editor", "Open / close the editor"), "View + Y");
                keyRow(t("help.cmd.record", "Start / stop recording"), "View + X");
                keyRow(t("help.pad.nav", "Move in the menus"), "D-pad / left stick");
                keyRow(t("help.pad.select", "Choose"), "A");
                keyRow(t("help.pad.back", "Back"), "B");
                keyRow(t("help.pad.pages", "The page before / after"), "LB / RB");
                keyRow(t("help.pad.flight", "Fly: move / look / down, up"), "Sticks / LT, RT");
                keyRow(t("help.pad.flight_tune", "Fly: slower, faster / zoom"), "LB, RB / D-pad up, down");
                keyRow(t("help.fly.key", "Set a camera key"), "A");
                keyRow(t("help.fly.time", "One second back / on"), "D-pad left / right");
                keyRow(t("help.fly.play", "Play the shot"), "X");
                keyRow(t("help.fly.undo", "Take the last change back"), "B");
                keyRow(t("help.fly.editor", "Back to the editor"), "View");
            };
            if (s.padInUse) padSection();
            if (xh::CollapsingHeader(t("help.section.global", "While you play"), keyboardFirst)) {
                keyRow(t("help.cmd.editor", "Open / close the editor"), formatChord(bindings[0]));
                keyRow(t("help.cmd.help", "Show / hide this help"), formatChord(bindings[1]));
                keyRow(t("help.cmd.record", "Start / stop recording"), formatChord(bindings[2]));
                keyRow(t("help.cmd.save_buffer", "Save the last seconds"), formatChord(bindings[3]));
                keyRow(t("help.cmd.freecam", "Stop time and fly (Frozen Shot)"), formatChord(bindings[4]));
                keyRow(t("help.cmd.export", "Export video"), formatChord(bindings[5]));
                keyRow(t("help.cmd.save_still", "Save a photo"), formatChord(bindings[13]));
            }
            if (xh::CollapsingHeader(t("help.section.playback", "Playback and editing"), keyboardFirst)) {
                keyRow(t("help.cmd.play_pause", "Play / pause"), formatChord(bindings[6]));
                keyRow(t("help.cmd.step_frame", "One frame back / on"),
                       formatChord(bindings[7]) + " / " + formatChord(bindings[8]));
                keyRow(t("help.cmd.speed", "Playback speed down / up"),
                       formatChord(bindings[9]) + " / " + formatChord(bindings[10]));
                keyRow(t("help.cmd.hide_ui", "Hide the editor"), formatChord(bindings[11]));
                keyRow(t("help.cmd.stop", "Stop playback / cancel export"), formatChord(bindings[12]));
                keyRow(t("help.cmd.copy_paste", "Copy / paste marker"), "Ctrl+C / Ctrl+V");
                keyRow(t("help.cmd.undo_redo", "Undo / redo"), "Ctrl+Z / Ctrl+Y");
                keyRow(std::string(std::string(t("tab.film", "Film")) + ": " + t("film.cut_here", "Cut here")).c_str(), "S");
                keyRow(std::string(std::string(t("tab.film", "Film")) + ": " + t("film.mark", "Set a mark")).c_str(), "M");
                keyRow(std::string(std::string(t("tab.film", "Film")) + ": " + t("keys.remove", "Remove")).c_str(), "Delete");
            }
            if (xh::CollapsingHeader(t("help.section.scene3d", "Flying in a clip"), keyboardFirst)) {
                keyRow(t("help.fly.key", "Set a camera key"), "M");
                keyRow(t("help.fly.time", "One second back / on"), "Left / Right");
                keyRow(t("help.fly.play", "Play the shot"), "V");
                keyRow(t("help.fly.undo", "Take the last change back"), "Ctrl+Z");
                keyRow(t("help.fly.editor", "Back to the editor"), formatChord(bindings[0]));
                keyRow(t("help.cmd.flight_move", "Move / down, up"), "WASD / Q, E");
                keyRow(t("help.cmd.flight_look", "Look around"), "Mouse");
                keyRow(t("help.cmd.flight_speed", "Faster / slower / speed"), "Shift / Ctrl / wheel");
                keyRow(t("help.cmd.flight_fov", "Zoom"), "Page Up, Down / Alt + wheel");
                keyRow(t("help.cmd.scene_still", "Save a photo"), formatChord(bindings[13]));
            }
            if (xh::CollapsingHeader(t("help.section.frozen", "Frozen Shot (time stands still)"))) {
                keyRow(t("help.cmd.dolly_add", "Set a camera point"), "M / A");
                keyRow(t("help.cmd.dolly_remove", "Remove the last point"), "B (controller)");
                keyRow(t("help.cmd.dolly_preview", "Play the camera path"), "V / X");
                keyRow(t("help.cmd.dolly_still", "Save a photo"), "P / Y");
                if (s.frozen.canSlow)
                    keyRow(t("help.cmd.dolly_slow", "Let the world go on slowly in the video"), t("frozen.world_speed", "World speed"));
                keyRow(t("help.cmd.dolly_banner", "Show / hide the controls"), "H / View");
            }
            if (xh::CollapsingHeader(t("help.section.director", "Director Mode"),
                                        page_ == Page::director ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
                keyRow(t("help.cmd.director_stage", "Rehearse / Teardown"),
                       std::string(t("director.rehearse", "Rehearse")) + " / " + t("director.teardown", "Teardown"));
                keyRow(t("help.cmd.director_record", "Action! / Cut (Record Take)"),
                       std::string(t("director.action", "Action! (Record)")) + " / " + t("director.cut", "Cut (Stop Recording)"));
                keyRow(t("help.cmd.director_place", "Free Camera & Place Actor"),
                       formatChord(bindings[4]) + " + " + t("director.place_at_camera", "Place at Free Camera"));
                keyRow(t("help.cmd.director_pose", "Pose from Clip Frame"),
                       t("director.capture_pose", "Pose from Clip Frame"));
                keyRow(t("help.cmd.director_scenes", "Save / Load Scene (.vdir)"),
                       std::string(t("director.save_scene", "Save Scene")) + " / " + t("director.load_scene", "Load Scene"));
            }
            if (!s.padInUse) padSection();
        }
        ImGui::EndChild();
        ImGui::Separator();
        if (xh::button(s.guideVisible ? t("guide.close", "Close the guide") : t("guide.show", "Show the guide")))
            api.submit({Action::toggleGuide});
        ImGui::SameLine();
        if (xh::button(t("help.close_button", "Close")) ||
            (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
             (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
              ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)))) {
            open = false;
        }
    }
    ImGui::End();
}

void EditorUi::exportOptionsPanel(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    if (!xh::CollapsingHeader(t("export.options_panel", "Export format & quality"))) return;

    const auto& presets = replay::exporting::presets;
    const size_t presetIdx = std::min(static_cast<size_t>(s.exportPreset), presets.size() - 1);
    if (xh::BeginCombo(t("export.preset", "Size and speed"), presetName(api, presetIdx).c_str())) {
        for (size_t i = 0; i < presets.size(); ++i) {
            const auto preset = static_cast<replay::exporting::Preset>(i);
            if (ImGui::Selectable(presetName(api, i).c_str(), preset == s.exportPreset)) {
                Command command{Action::selectExportPreset};
                command.preset = preset;
                api.submit(command);
            }
            if (preset == s.exportPreset) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    int codec = std::clamp(s.exportCodec, 0, static_cast<int>(std::size(replay::settings::codecs) - 1));
    int quality = std::clamp(s.exportQuality, 0, static_cast<int>(std::size(replay::settings::qualities) - 1));
    int blur = std::clamp(s.exportMotionBlur, 0, static_cast<int>(std::size(replay::settings::motionBlurs) - 1));
    int lb = std::clamp(s.exportLetterbox, 0, static_cast<int>(std::size(replay::settings::letterboxes) - 1));
    int grain = std::clamp(s.exportFilmGrain, 0, static_cast<int>(std::size(replay::settings::filmGrains) - 1));
    bool chapters = s.exportChapters;
    bool changed = false;

    const auto codecs = codecChoices(api), qualities = qualityChoices(api), blurs = blurChoices(api), bars = barChoices(api), grains = grainChoices(api);
    changed |= xh::Combo(t("settings.codec", "Video format"), &codec, codecs.list.data(), codecs.count());
    changed |= xh::Combo(t("export.quality", "Quality"), &quality, qualities.list.data(), qualities.count());
    changed |= xh::Combo(t("export.motion_blur", "Motion blur"), &blur, blurs.list.data(), blurs.count());
    changed |= xh::Combo(t("export.letterbox_label", "Letterbox"), &lb, bars.list.data(), bars.count());
    changed |= xh::Combo(t("export.grain_label", "Film grain"), &grain, grains.list.data(), grains.count());
    changed |= xh::Checkbox(t("export.chapters_label", "Write markers as chapters"), &chapters);

    // Time-lapse. Slow motion belongs to the camera markers, which can change it on the way.
    static constexpr int speeds[] = {1, 2, 4, 8, 16, 30, 60, 120};
    static constexpr const char* speedNames[] = {"1x", "2x", "4x", "8x", "16x", "30x", "60x", "120x"};
    int speed = 0;
    while (speed + 1 < static_cast<int>(std::size(speeds)) && speeds[speed + 1] <= s.exportSpeed) ++speed;
    if (xh::Combo(t("export.speed", "Time-lapse"), &speed, speedNames, static_cast<int>(std::size(speeds)))) {
        Command cmd{Action::setExportOptions};
        cmd.exportSpeed = speeds[speed];
        api.submit(cmd);
    }
    if (speeds[speed] > 2)
        xh::note(t("export.speed.silent", "Recorded sound is left out above 2x. Music stays."));

    if (changed) {
        Command cmd{Action::setExportOptions};
        cmd.exportCodec = codec;
        cmd.exportQuality = quality;
        cmd.exportMotionBlur = blur;
        cmd.exportLetterbox = lb;
        cmd.exportFilmGrain = grain;
        cmd.exportChapters = chapters ? 1 : 0;
        api.submit(cmd);
    }

    const char* container = (codec == 12 || codec == 13) ? ".mov"
        : codec == 14 ? ".mkv"
        : codec == 15 ? ".png"
        : ".mp4";
    const int effectiveFps = presets[presetIdx].fps ? int(presets[presetIdx].fps) : std::max(1, s.exportFps);
    xh::say(xh::quiet, "%s: %s (%s)  |  %s  |  %d fps",
        t("export.output_summary", "Output"),
        container, codecs.list[codec], qualities.list[quality], effectiveFps);
    if (codec < 9)
        xh::note(t("export.any_card", "A card without this encoder takes its own, or the processor."));
}

void EditorUi::draw(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const Clip* clip = activeClipIndex_.find(s.clips, s.activeClip);
    if (observedClip_ != s.activeClip) {
        observedClip_ = s.activeClip;
        draggingMarker_ = selectedMarker_ = 0;
        if (clip && (page_ != Page::projects || !s.activeProject)) page_ = Page::edit;
    }
    if (observedProject_ != s.activeProject) {
        observedProject_ = s.activeProject;
        selectedSegment_ = 0;
        pendingEditSegment_ = 0;
        if (s.activeProject) page_ = Page::projects;
    }
    if (observedSegment_ != s.activeSegment) {
        observedSegment_ = s.activeSegment;
        if (clip && s.activeSegment && (page_ != Page::projects || pendingEditSegment_ == s.activeSegment)) {
            pendingEditSegment_ = 0;
            page_ = Page::edit;
        }
    }
    if (page_ != Page::projects) pendingEditSegment_ = 0;
    if (!clip && page_ == Page::edit) page_ = Page::gallery;
    const auto* view = ImGui::GetMainViewport();
    // Left of the picture's middle, clear of the line at the bottom. Placed
    // again when the picture changes its size, so it is never out of reach.
    const float em = ImGui::GetFontSize();
    const bool resized = placedWidth_ != view->WorkSize.x || placedHeight_ != view->WorkSize.y;
    placedWidth_ = view->WorkSize.x;
    placedHeight_ = view->WorkSize.y;
    const float margin = em * .75f;
    if (wideFits(api)) { drawWide(s, api, clip); return; }
    if (barFrame_) { barFrame_ = 0; wantedHeight_ = 0; }
    ImGui::SetNextWindowPos({view->WorkPos.x + margin, view->WorkPos.y + margin},
                            resized || wasWide_ ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
    wasWide_ = false;
    // As high as the page needs, up to the line at the bottom. The width is the player's.
    const float width = resized || width_ <= 0 ? std::min(em * 40.f, view->WorkSize.x - 2.f * margin) : width_;
    const float height = std::min(wantedHeight_ > 0 ? wantedHeight_ : FLT_MAX, view->WorkSize.y - margin - em * 4.6f);
    ImGui::SetNextWindowSize({width, height}, ImGuiCond_Always);
    bool open = true;
    if (ImGui::Begin("Replay Editor###victory_replay_editor", &open, xh::bare)) {
        xh::shell();
        width_ = ImGui::GetWindowWidth();
        if (xh::title_band("Replay")) open = false;
        const Page previous = turnPage(s, api, open);
        const bool focusPage = ImGui::GetIO().NavVisible && previous != page_;
        if (page_ == Page::home) xh::key_line(keyHint(s, api), ImGui::GetContentRegionAvail().x);
        if (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) {
            padHint("A", IM_COL32(40,105,53,255), t("keys.select", "Select"));
            ImGui::SameLine();
            padHint("B", IM_COL32(176, 44, 44, 255), t("ui.back", "Back"));
        }
        if (focusPage && page_ != Page::home) ImGui::SetKeyboardFocusHere();
        if (page_ != Page::home && xh::button(t("ui.home", "Home"))) {
            if (page_ == Page::movies && s.activeMovie) api.submit({Action::closeMovie});
            page_ = Page::home;
        }
        if (page_ != Page::home) ImGui::SameLine(0, 12 * xh::unit()); // the page's name stands beside it
        pageBody(s, api, clip, focusPage, previous, open);
        ImGui::Separator();
        if (xh::button(s.helpVisible ? t("help.hide_button", "Hide Help (F1)")
                                             : t("help.show_button", "Help / Controls (F1)"))) {
            api.submit({Action::toggleHelp});
        }
        if (s.exporting) beside(t("export.cancel", "Cancel export"));
        if (stopExport(api, s.exporting, s.exporting && xh::danger(t("export.cancel", "Cancel export")))) api.submit({Action::stop});
        widgetOwnedCancel_ = ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        statusLine(s, api);
        const auto& laid = ImGui::GetCurrentWindow()->DC;
        wantedHeight_ = laid.CursorMaxPos.y - laid.CursorStartPos.y + ImGui::GetStyle().WindowPadding.y * 2 + 2;
    }
    ImGui::End();
    if (!open) leave(s, api);
}

void EditorUi::leave(const Snapshot&, Services& api) {
    if (capturingBinding_ >= 0) { api.cancelKeyCapture(); capturingBinding_ = -1; }
    if (page_ == Page::settings && api.settingsChanged()) api.saveSettings();
    api.submit({Action::closeEditor});
}

// B and Esc, and what has to be put away when a page is left. Returns the page before.
EditorUi::Page EditorUi::turnPage(const Snapshot& s, Services& api, bool& open) {
    // ImGui processes cancel before draw. Let an active editor or popup from
    // the preceding frame handle B without also navigating out of its page.
    const bool back = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy) && !widgetOwnedCancel_ &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
         (capturingBinding_ < 0 && ImGui::IsKeyPressed(ImGuiKey_Escape, false)));
    if (back) {
        // The help stands over the page also when a click has put the page in front of the keys.
        if (s.helpVisible) api.submit({Action::toggleHelp});
        else if (page_ == Page::home) open = false;
        else page_ = Page::home;
    }
    const Page previous = drawnPage_;
    if (previous == Page::movies && page_ != Page::movies && s.activeMovie)
        api.submit({Action::closeMovie});
    // Nothing changed on the settings page is lost by walking away from it.
    if (previous == Page::settings && page_ != Page::settings) {
        if (capturingBinding_ >= 0) { api.cancelKeyCapture(); capturingBinding_ = -1; }
        bindingNote_.clear();
        if (api.settingsChanged()) api.saveSettings();
    }
    drawnPage_ = page_;
    return previous;
}

void EditorUi::pageBody(const Snapshot& s, Services& api, const Clip* clip, bool focusPage, Page previous, bool& open) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const float em = ImGui::GetFontSize();
        if (page_ == Page::home) {
            guide(s, api);
            ImGui::BeginDisabled(!s.canRecord && !s.recording);
            const char* record = s.recording ? t("home.stop_recording","Stop Recording") : t("home.start_recording","Start Recording");
            const float u = xh::unit(), round = em * 3.1f;
            ImGui::Dummy({0, 2 * u});
            const auto top = ImGui::GetCursorScreenPos();
            const float room = ImGui::GetContentRegionAvail().x;
            if (xh::round_button(record, s.recording ? xh::Face::stop : xh::Face::record, round, s.recording || s.guideVisible)) api.submit({Action::toggleRecording});
            {
                auto* draw = ImGui::GetWindowDrawList();
                const float x = top.x + round + em * .9f, y = top.y + round / 2 - em * 1.35f;
                xh::strong(draw, em * 1.2f, {x, y}, xh::text, record);
                char clock[32];
                const int whole = static_cast<int>(std::clamp(std::isfinite(s.recordingSeconds) ? s.recordingSeconds : 0., 0., 359999.));
                std::snprintf(clock, sizeof(clock), "%d:%02d", whole / 60, whole % 60);
                const auto key = filled(s, api, "", "{record}");
                xh::figures(draw, em, {x, y + em * 1.6f}, s.recording ? xh::bad : gold, s.recording ? clock : key.c_str());
            }
            ImGui::EndDisabled();
            const char* keep = t("home.save_buffer","Save the last seconds");
            const float wide = xh::text_size(keep).x + ImGui::GetStyle().FramePadding.x * 2;
            if (round + em * 2 + xh::text_size(record).x * 1.25f + wide < room)
                ImGui::SetCursorScreenPos({top.x + room - wide, top.y + (round - ImGui::GetFrameHeight()) / 2});
            else ImGui::SetCursorScreenPos({top.x, top.y + round + 6 * u});
            ImGui::BeginDisabled(!s.canSaveBuffer);
            if (xh::button(keep)) api.submit({Action::saveBuffer});
            ImGui::EndDisabled();
            ImGui::SetCursorScreenPos({top.x, std::max(top.y + round + 9 * u, ImGui::GetItemRectMax().y + 9 * u)});
            if (!s.canRecord && !s.recording)
                ImGui::TextWrapped("%s", t("say.load_first", "Load a story save first. Recording works in story mode only."));
            if (!s.clips.empty() && !s.guideVisible) { // the last one, one press away
                const auto& last = s.clips.front();
                const float height = em * 3.7f, inset = em * .4f;
                const auto at = ImGui::GetCursorScreenPos();
                if (xh::card_row("##newest", false, height)) {
                    if (last.id == s.activeClip && !s.activeProject && !s.activeSegment) page_ = Page::edit;
                    else { api.submit({Action::openClip, last.id}); observedClip_ = 0; }
                }
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 size{(height - 2 * inset) * 1.8f, height - 2 * inset};
                thumbnail(draw, {at.x + inset, at.y + inset}, size, last.thumbnail, last.preview ? &*last.preview : nullptr);
                const float words = at.x + inset + size.x + em * .8f, first = at.y + height * .5f - em * 1.28f;
                draw->PushClipRect(at, {at.x + room - inset, at.y + height}, true);
                xh::strong(draw, em * 1.05f, {words, first}, xh::text, first_run::clip_title(last.name).c_str());
                char length[48]; timeText(last.durationSeconds, length);
                const float x = words + xh::figures(draw, em, {words, first + em * 1.42f}, xh::quiet, length) + em * .8f;
                draw->AddText({x, first + em * 1.42f}, gold, t("guide.open_newest", "Open the newest clip"));
                draw->PopClipRect();
            }
            if (focusPage && previous == Page::gallery) ImGui::SetKeyboardFocusHere();
            if (xh::page_row(t("home.recorded_clips","Recorded Clips"), xh::Sign::film, t("home.clips.line", "Look through your recordings"))) page_ = Page::gallery;
            if (focusPage && previous == Page::projects) ImGui::SetKeyboardFocusHere();
            if (xh::page_row(t("home.projects","Projects"), xh::Sign::layers, t("home.projects.line", "Several clips as one film, cut to a song"))) page_ = Page::projects;
            if (focusPage && previous == Page::edit && clip) ImGui::SetKeyboardFocusHere();
            if (clip && xh::page_row(t("home.edit_clip","Edit Clip"), xh::Sign::camera, t("home.edit_clip.line", "Camera, speed and titles of the open clip"))) page_ = Page::edit;
            if (focusPage && previous == Page::settings && api.settingsDraft()) ImGui::SetKeyboardFocusHere();
            if (api.settingsDraft() && xh::page_row(t("home.replay_settings","Replay Settings"), xh::Sign::sliders, t("home.settings.line", "Language, film quality and keys"))) page_ = Page::settings;
            if (focusPage && previous == Page::movies) ImGui::SetKeyboardFocusHere();
            if (xh::page_row(t("home.finished_movies","Finished Movies"), xh::Sign::frame, t("home.movies.line", "Watch, find and delete your films"))) {
                page_ = Page::movies;
                api.submit({Action::refreshMovies});
            }
            if (focusPage && previous == Page::director) ImGui::SetKeyboardFocusHere();
            if (xh::page_row(t("home.director","Director Mode"), xh::Sign::people, t("home.director.line", "Place people and props and film your own scene"))) {
                page_ = Page::director;
                api.submit({Action::directorRefreshScenes});
            }
            ImGui::BeginDisabled(!s.canRecord || s.exporting);
            if (xh::page_row(t("help.cmd.freecam", "Stop time and fly (Frozen Shot)"), xh::Sign::pause, t("home.frozen.line", "Fly round a moment that stands still, and film it")))
                api.submit({Action::toggleFreecam});
            ImGui::EndDisabled();
            if (!s.finishedExport.empty() && row(t("export.show_last","Show the last film in its folder"))) {
                Command command{Action::showMovieInFolder};
                command.text = s.finishedExport;
                api.submit(command);
            }
            if (xh::page_row(t("home.back_to_game","Back to Game"), xh::Sign::leave, t("home.back.body", "Close the editor and return to the game."))) open = false;
        } else if (page_ == Page::settings) {
            settingsPage(s, api);
        } else if (page_ == Page::projects) {
            projects(s, api);
            if (s.activeProject) {
                exportOptionsPanel(s, api);
                exportLook(s, api);
            }
        } else if (page_ == Page::gallery) {
            gallery(s, api);
        } else if (page_ == Page::movies) {
            movies(s, api);
        } else if (page_ == Page::director) {
            directorPanel(s, api);
            exportOptionsPanel(s, api);
            exportLook(s, api);
        } else if (clip) {
            guide(s, api);
            if (titleOf_ != clip->name) { // made once for a clip, not in every frame
                titleOf_ = clip->name;
                title_ = first_run::clip_title(clip->name);
            }
            heading(title_.c_str());
            timeline(*clip, s, api);
            exportOptionsPanel(s, api);
            exportLook(s, api);
            clipWorldPanel(s, api);
        }
}

// The keys at the top. The one for the last seconds only while those are kept.
// Made anew when the language, the device or a key changes, not in every frame.
const char* EditorUi::keyHint(const Snapshot& s, Services& api) {
    const char* text = s.padInUse ? api.label("ui.pad_hint", "{record} Record / stop    {open} Editor")
        : api.label("ui.hotkey_hint", "{record} Record / stop    {save} Save the last seconds    {fly} Free camera    {export} Export");
    const auto* settings = api.settingsDraft();
    const bool buffer = !settings || settings->bufferSeconds > 0;
    const auto& bindings = bindingsOf(api);
    const bool sameKeys = std::equal(bindings.begin(), bindings.end(), hintKeys_.begin(), [](const auto& a, const auto& b) {
        return a.vk == b.vk && a.modifiers == b.modifiers;
    });
    if (text == hintFrom_ && s.padInUse == hintPad_ && buffer == hintBuffer_ && sameKeys) return hint_.c_str();
    hintFrom_ = text;
    hintPad_ = s.padInUse;
    hintBuffer_ = buffer;
    hintKeys_ = bindings;
    std::string shown = text;
    if (!buffer) {
        const auto from = shown.find("{save}");
        const auto to = from == std::string::npos ? from : shown.find('{', from + 1);
        if (to != std::string::npos) shown.erase(from, to - from);
    }
    hint_ = filled(s, api, "", shown.c_str());
    return hint_.c_str();
}

void EditorUi::settingsPage(const Snapshot& s, Services& api) {
    using namespace replay::settings;
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    auto* draft = api.settingsDraft();
    if (!draft) return;
    heading(t("home.replay_settings","Replay Settings"));
    std::size_t spoken = 0;
    while (spoken + 1 < std::size(languages) && draft->language != languages[spoken]) ++spoken;
    if (xh::BeginCombo(t("settings.language","Language"), languageNames[spoken])) {
        for (std::size_t i = 0; i < std::size(languages); ++i)
            if (ImGui::Selectable(languageNames[i], i == spoken)) draft->language = languages[i];
        ImGui::EndCombo();
    }
    const auto& presets = replay::exporting::presets;
    const auto chosen = std::min(static_cast<std::size_t>(std::max(0, draft->exportPreset)), presets.size() - 1);
    if (xh::BeginCombo(t("export.preset","Size and speed"), presetName(api, chosen).c_str())) {
        for (std::size_t i = 0; i < presets.size(); ++i)
            if (ImGui::Selectable(presetName(api, i).c_str(), i == chosen)) draft->exportPreset = static_cast<int>(i);
        ImGui::EndCombo();
    }
    const auto codecs = codecChoices(api), levels = qualityChoices(api), blurs = blurChoices(api), bars = barChoices(api), grains = grainChoices(api);
    xh::Combo(t("settings.codec","Video format"),&draft->codec,codecs.list.data(),codecs.count());
    if (draft->codec < 9) xh::note(t("export.any_card", "A card without this encoder takes its own, or the processor."));
    xh::Combo(t("export.quality","Quality"),&draft->quality,levels.list.data(),levels.count());
    // A preset brings its own frame rate.
    ImGui::BeginDisabled(presets[chosen].fps != 0);
    xh::SliderInt(t("settings.fps","Frames per second"),&draft->fps,1,240);
    ImGui::EndDisabled();
    xh::Combo(t("export.motion_blur","Motion blur"),&draft->motionBlur,blurs.list.data(),blurs.count());
    xh::Combo(t("export.letterbox_label","Letterbox"),&draft->letterbox,bars.list.data(),bars.count());
    xh::Combo(t("export.grain_label","Film grain"),&draft->filmGrain,grains.list.data(),grains.count());
    xh::Checkbox(t("export.chapters_label","Write markers as chapters"),&draft->exportChapters);
    xh::SliderInt(t("settings.buffer_seconds","Always keep the last (seconds)"),&draft->bufferSeconds,0,600,draft->bufferSeconds ? "%d" : t("common.off_cap", "Off"));
    // Nothing is possible between 0 (by the PC's memory) and 64. With pad and keys
    // the slider goes in small steps, so the way it moves decides, not the half.
    const int memoryBefore = draft->bufferMegabytes;
    if (xh::SliderInt(t("settings.memory.label","Memory"),&draft->bufferMegabytes,0,440,draft->bufferMegabytes ? "%d MB" : t("film.handles.auto", "Automatic")) &&
        draft->bufferMegabytes && draft->bufferMegabytes < 64) draft->bufferMegabytes = draft->bufferMegabytes > memoryBefore ? 64 : 0;
    xh::SliderInt(t("settings.capture","Recording volume"),&draft->capturePercent,0,100,"%d%%");
    xh::SliderInt(t("settings.preview","Preview volume"),&draft->previewPercent,0,100,"%d%%");
    xh::SliderInt(t("settings.interface_scale.label","Interface scale"),&draft->uiScalePercent,80,125,"%d%%");
    const char* signs[] = {t("settings.rec_indicator.normal", "Normal"), t("settings.rec_indicator.brief", "Brief"), t("common.off_cap", "Off")};
    static_assert(std::size(signs) == std::size(recIndicators));
    xh::Segmented(t("settings.rec_indicator.label","Recording indicator"),&draft->recIndicator,signs,static_cast<int>(std::size(signs)));
    if (xh::TreeNode(t("settings.bindings","Key bindings"))) {
        const char* names[] = {
            t("help.cmd.editor", "Open / close the editor"), t("help.cmd.help", "Show / hide this help"),
            t("help.cmd.record", "Start / stop recording"), t("help.cmd.save_buffer", "Save the last seconds"),
            t("help.cmd.freecam", "Stop time and fly (Frozen Shot)"), t("help.cmd.export", "Export video"),
            t("help.cmd.play_pause", "Play / pause"), t("settings.frame_back", "One frame back"),
            t("settings.frame_forward", "One frame on"), t("settings.speed_down", "Play slower"),
            t("settings.speed_up", "Play faster"), t("help.cmd.hide_ui", "Hide the editor"),
            t("help.cmd.stop", "Stop playback / cancel export"), t("help.cmd.save_still", "Save a photo")};
        static_assert(std::size(names) == std::size(commands));
        if (capturingBinding_ >= 0) {
            if (const unsigned pressed = api.capturedKey()) {
                auto next = draft->bindings[capturingBinding_];
                next.vk = pressed & 0xffu;
                next.modifiers = (pressed >> 8) & 0xfu;
                if (next.vk == 0x1b) {
                    // Esc leaves the key as it was.
                } else {
                    if (next.vk == 0x2e || next.vk == 0x08) next.vk = next.modifiers = 0; // Delete: no key
                    int taken = -1;
                    for (int i = 0; i < static_cast<int>(draft->bindings.size()); ++i)
                        if (i != capturingBinding_ && next.vk && draft->bindings[i].vk == next.vk &&
                            draft->bindings[i].modifiers == next.modifiers) taken = i;
                    if (taken >= 0) {
                        bindingNote_ = first_run::chord_name(next) + ": " + names[taken];
                    } else {
                        draft->bindings[capturingBinding_] = next;
                        bindingNote_.clear();
                    }
                }
                capturingBinding_ = -1;
            } else if (!api.keyCaptureActive()) capturingBinding_ = -1; // the window was closed meanwhile
        }
        ImGui::TextWrapped("%s", t("settings.press_hint", "Choose a line, then press the new key. Esc keeps the old one, Delete takes the key away."));
        const float column = ImGui::GetContentRegionAvail().x * .55f;
        static const Values usual{};
        for (int i = 0; i < static_cast<int>(draft->bindings.size()); ++i) {
            ImGui::PushID(i);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(names[i]);
            ImGui::SameLine(column);
            const auto& mine = draft->bindings[i];
            // Two lines can still share a key when the settings file was written by hand.
            const bool clash = mine.vk && std::any_of(draft->bindings.begin(), draft->bindings.end(), [&](const auto& other) {
                return &other != &mine && other.vk == mine.vk && other.modifiers == mine.modifiers; });
            const bool changed = mine.vk != usual.bindings[i].vk || mine.modifiers != usual.bindings[i].modifiers;
            const std::string shown = (capturingBinding_ == i ? std::string(t("settings.press_key", "Press a key..."))
                                                              : first_run::chord_name(mine)) + "###binding";
            const char* back = t("settings.key_back", "Reset");
            const float room = changed ? ImGui::CalcTextSize(back).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x : 0.f;
            if (clash) ImGui::PushStyleColor(ImGuiCol_Text, xh::bad);
            if (xh::button(shown.c_str(), {std::max(60.f, ImGui::GetContentRegionAvail().x - room), 0})) {
                capturingBinding_ = i;
                bindingNote_.clear();
                api.beginKeyCapture();
            }
            if (clash) ImGui::PopStyleColor();
            if (changed) {
                ImGui::SameLine();
                if (xh::button(back)) {
                    int taken = -1;
                    for (int k = 0; k < static_cast<int>(draft->bindings.size()); ++k)
                        if (k != i && usual.bindings[i].vk && draft->bindings[k].vk == usual.bindings[i].vk &&
                            draft->bindings[k].modifiers == usual.bindings[i].modifiers) taken = k;
                    if (taken >= 0) bindingNote_ = first_run::chord_name(usual.bindings[i]) + ": " + names[taken];
                    else { draft->bindings[i] = usual.bindings[i]; bindingNote_.clear(); }
                }
            }
            ImGui::PopID();
        }
        if (!bindingNote_.empty())
            ImGui::TextWrapped("%s %s", t("settings.key_taken", "This key is taken."), bindingNote_.c_str());
        if (xh::button(t("settings.keys_back", "Reset all keys"))) {
            draft->bindings = usual.bindings;
            bindingNote_.clear();
        }
        ImGui::TreePop();
    } else if (capturingBinding_ >= 0) {
        api.cancelKeyCapture();
        capturingBinding_ = -1;
    }
    if (xh::TreeNode(t("settings.freecam","Free camera"))) {
        xh::SliderFloat(t("settings.look_sensitivity","Look sensitivity"),
            &draft->lookSensitivity,0.1f,5.0f,"%.2fx",ImGuiSliderFlags_AlwaysClamp);
        xh::Checkbox(t("settings.invert_look_y","Invert up and down"),&draft->invertLookY);
        xh::SliderFloat(t("settings.flight_speed","Flying speed (m/s)"),
            &draft->flightSpeed,0.5f,50.0f,"%.1f m/s",ImGuiSliderFlags_AlwaysClamp);
        xh::SliderFloat(t("settings.flight_smoothing","Smooth flying"),
            &draft->flightSmoothing,0.0f,2.0f,"%.2f",ImGuiSliderFlags_AlwaysClamp);
        ImGui::TreePop();
    }
    if (xh::TreeNode(t("settings.scene_replay","3D Replay"))) {
        const int hostCap = std::clamp(s.sceneHostPuppetCap, 32, 128);
        xh::SliderInt(t("settings.scene_max_peds","People near the camera"),
            &draft->sceneMaxPeds,0,hostCap);
        xh::SliderInt(t("settings.scene_max_vehicles","Cars near the camera"),
            &draft->sceneMaxVehicles,0,hostCap);
        xh::SliderInt(t("settings.scene_max_props","Objects near the camera"),
            &draft->sceneMaxProps,0,std::min(hostCap,64)); // props::max_host_props
        ImGui::TreePop();
    }
    ImGui::Dummy({0, 2});
    if (confirmRemoval(1, 1, t("settings.defaults","Restore defaults"), t("settings.defaults_ask", "Set everything back? Your own keys go, too."), api, {-1, 0})) {
        const bool guideDone = draft->guideDone;
        const int greetings = draft->greetings;
        const auto language = draft->language;
        *draft = Values{};
        draft->guideDone = guideDone;
        draft->greetings = greetings;
        draft->language = language;
    }
    if (xh::primary(t("settings.save","Save and apply"), {-1, ImGui::GetFontSize() * 2.2f})) api.saveSettings();
}

} // the project page is a file of its own
#include "project_panel.hpp"
#include "wide_layout.hpp"
namespace replay_editor::ui {

void EditorUi::gallery(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    heading(t("gallery.title","RECORDED CLIPS"));
    if (s.clips.empty()) ImGui::TextWrapped("%s", filled(s, api, "gallery.empty_keys","No clips yet. Go back to the game and press {record}.").c_str());
    xh::InputText(t("ui.clip_filter","Filter by name"), clipFilter_, sizeof(clipFilter_));
    const char* orders[] = {t("ui.library_order","Newest first"), t("ui.name_order","Name (A-Z)"),
                            t("ui.longest_first","Longest first")};
    xh::Combo(t("gallery.sort_by","Sort by"), &gallerySort_, orders, 3);
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a'-'A')) : c; };
    const std::string_view filter(clipFilter_);
    std::vector<const Clip*> visible;
    for (const auto& clip : s.clips) {
        const auto has = [&](const std::string& name) {
            return std::search(name.begin(), name.end(), filter.begin(), filter.end(),
                [&](char a, char b) { return fold(a) == fold(b); }) != name.end();
        };
        if (filter.empty() || has(clip.name) || has(first_run::clip_title(clip.name))) visible.push_back(&clip);
    }
    if (gallerySort_ == 1) {
        std::stable_sort(visible.begin(), visible.end(), [&](const Clip* a, const Clip* b) {
            return std::lexicographical_compare(a->name.begin(), a->name.end(), b->name.begin(), b->name.end(),
                [&](char x, char y) { return static_cast<unsigned char>(fold(x)) < static_cast<unsigned char>(fold(y)); });
        });
    } else if (gallerySort_ == 2) {
        std::stable_sort(visible.begin(), visible.end(), [](const Clip* a, const Clip* b) {
            return (std::isfinite(a->durationSeconds) ? a->durationSeconds : 0.) >
                   (std::isfinite(b->durationSeconds) ? b->durationSeconds : 0.);
        });
    }
    if (visible.empty() && !s.clips.empty()) ImGui::TextUnformatted(t("ui.no_matches","No matching clips."));
    for (const Clip* item : visible) {
        const auto& entry = *item;
        const std::string id = std::to_string(entry.id);
        ImGui::PushID(id.c_str());
        const float em = ImGui::GetFontSize(), u = xh::unit(), height = em * 3.7f, inset = em * .4f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float whole = ImGui::GetContentRegionAvail().x;
        // The same clip may be open as a part of a project. From this list it is
        // the clip itself that is meant, and its edits must not land in the project.
        const bool openHere = entry.id == s.activeClip && !s.activeProject && !s.activeSegment;
        if (xh::card_row("##clip", openHere, height)) {
            if (openHere) page_ = Page::edit;
            else {
                api.submit({Action::openClip, entry.id});
                observedClip_ = 0; // the same id again still means a newly opened clip
            }
        }
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 thumb{at.x + inset, at.y + inset}, size{(height - 2 * inset) * 1.8f, height - 2 * inset};
        thumbnail(draw, thumb, size, entry.thumbnail, entry.preview ? &*entry.preview : nullptr);
        const float words = thumb.x + size.x + em * .8f, first = at.y + height * .5f - em * 1.28f, second = first + em * 1.42f;
        const float buttons = at.x + whole - inset - ImGui::GetFrameHeight() * 2 - 4 * u;
        draw->PushClipRect(at, {buttons - 4 * u, at.y + height}, true);
        xh::strong(draw, em * 1.05f, {words, first}, xh::text, first_run::clip_title(entry.name).c_str());
        char duration[48]; timeText(entry.durationSeconds, duration);
        float x = words + xh::figures(draw, em, {words, second}, xh::quiet, duration) + em * .8f;
        if (entry.hasSceneTrack) x += xh::chip(draw, {x, second - em * .08f}, "3D", xh::amberLight) + em * .6f;
        if (entry.pictureCoveragePercent >= 0.f) {
            if (!entry.hasPicture || entry.pictureCoveragePercent <= 0.f) {
                draw->AddText({x, second}, xh::bad, t("gallery.no_picture", "No picture"));
            } else if (entry.pictureCoveragePercent < 99.9f) {
                char part[96];
                std::snprintf(part, sizeof(part), "%s %.0f%%", t("gallery.picture_coverage", "Picture"), entry.pictureCoveragePercent);
                draw->AddText({x, second}, xh::warn, part);
            }
        }
        draw->PopClipRect();
        if (ImGui::BeginPopupContextItem("clip options")) {
            if (ImGui::MenuItem(t("ui.archive","Archive clip"))) archiveCandidate_ = entry.id;
            ImGui::EndPopup();
        }
        const ImVec2 below = ImGui::GetCursorScreenPos();
        const float middle = at.y + (height - ImGui::GetFrameHeight()) / 2;
        ImGui::SetCursorScreenPos({buttons, middle});
        if (xh::sign_button(t("ui.favourite", "Favourite"), entry.favourite ? xh::Sign::starFull : xh::Sign::star,
                            entry.favourite ? xh::amber : xh::quiet))
            api.submit({Action::setFavourite, entry.id, 0, entry.favourite ? 0. : 1.});
        ImGui::SetCursorScreenPos({buttons + ImGui::GetFrameHeight() + 4 * u, middle});
        if (xh::sign_button(t("ui.archive", "Archive clip"), xh::Sign::tray)) archiveCandidate_ = entry.id;
        ImGui::SetCursorScreenPos(below);
        ImGui::PopID();
    }

    const auto candidate = std::find_if(s.clips.begin(), s.clips.end(),
        [&](const Clip& item) { return item.id == archiveCandidate_; });
    if (archiveCandidate_ && candidate != s.clips.end()) {
        if (!ImGui::IsPopupOpen("##archive")) ImGui::OpenPopup("##archive");
        if (ImGui::BeginPopupModal("##archive",nullptr,ImGuiWindowFlags_AlwaysAutoResize | xh::bare)) {
            ImGui::TextUnformatted(t("ui.archive_confirm","Archive this clip? It leaves the list and is kept in the folder clips\\.trash."));
            ImGui::TextUnformatted(first_run::clip_title(candidate->name).c_str());
            xh::note(t("ui.archive_projects", "Projects that use it can no longer show it."));
            const bool cancel = xh::button(t("help.cancel","Cancel"));
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            const bool confirm = xh::danger(t("ui.archive","Archive clip"));
            if (confirm) api.submit({Action::archiveClip, archiveCandidate_});
            if (confirm || cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                archiveCandidate_ = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    } else archiveCandidate_ = 0;
}

// part 0: all of it in one column; 1: only what lies on the time line; 2: only the settings.
void EditorUi::timeline(const Clip& clip, const Snapshot& s, Services& api, int part) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, Id marker = 0, double value = 0.) {
        api.submit({action, clip.id, marker, value, {}, s.activeProject, s.activeSegment});
    };
    const double end = clip.durationSeconds;
    if (!std::isfinite(end) || end <= 0.) return;
    const double now = std::clamp(std::isfinite(s.playheadSeconds) ? s.playheadSeconds : 0., 0., end);
    char current[48], duration[48];
    timeText(now,current); timeText(end,duration);
    const float em = ImGui::GetFontSize(), u = xh::unit();
    const Marker* selected = selectedMarkerIndex_.find(s.markers, selectedMarker_);
    double start = 0.;
    // 3D Replay theatre mode controls (falls back to picture playback when unavailable).
    if (part != 1) {
    if (s.sceneReplayActive) {
        if (s.scenePuppetsFailed > 0) {
            xh::say(xh::bad, "%s (%u/%u, %u %s, %u %s)",
                t("scene.puppets_failed_partial", "In the clip, some people or cars are missing"),
                s.scenePuppetsReady, s.scenePuppetsTotal,
                s.scenePuppetsPending, t("scene.loading", "loading"),
                s.scenePuppetsFailed, t("scene.failed", "failed"));
        } else if (s.scenePuppetsPending > 0) {
            xh::say(xh::warn, "%s (%u/%u, %u %s)",
                t("scene.puppets_loading", "Placing people and cars"),
                s.scenePuppetsReady, s.scenePuppetsTotal,
                s.scenePuppetsPending, t("scene.loading", "loading"));
        } else {
            xh::say(xh::good, "%s (%u %s)",
                t("scene.active", "In the clip"),
                s.scenePuppetsReady, t("scene.ready", "ready"));
        }
        if (!s.sceneHasTitlePublisher) {
            ImGui::PushStyleColor(ImGuiCol_Text, xh::warn);
            ImGui::TextWrapped("%s", t("frozen.no_title_publisher_short",
                "Far from where you stand, objects may be missing."));
            ImGui::PopStyleColor();
        }
        if (xh::button(t("scene.fly", "Fly the camera"))) send(Action::flyCamera);
        beside(t("scene.freecam_off", "Exit Free Camera"));
        if (s.sceneFreecamActive) {
            if (xh::button(t("scene.freecam_off", "Exit Free Camera"))) send(Action::toggleFreecam);
            beside(t("scene.exit", "Exit 3D Replay"));
        }
        if (xh::button(t("scene.exit", "Exit 3D Replay"))) send(Action::exitSceneReplay);
        beside(t("scene.save_still", "Save 3D Still"));
        if (xh::button(t("scene.save_still", "Save 3D Still"))) send(Action::saveStill);
        beside(t("scene.export", "Export 3D Video"));
        if (xh::button(t("scene.export", "Export 3D Video"))) send(Action::exportSceneClip);
        if (!s.markers.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, xh::quiet);
            ImGui::TextWrapped("%s %.0f%%  |  %s %.1f m  |  %s %.0f%%  |  %s %.0f%%",
                t("marker.speed", "Speed"), s.sceneActiveSpeedPercent,
                t("marker.focus_distance", "Focus Distance"), s.sceneActiveFocusMeters,
                t("marker.dof", "Depth of Field"), s.sceneActiveBlurPercent,
                t("marker.shake", "Shake"), s.sceneActiveShakePercent);
            ImGui::PopStyleColor();
        }
    } else {
        const bool can3d = s.hostHasSceneReplay && s.clipHasSceneTrack;
        ImGui::BeginDisabled(!can3d);
        if (xh::button(t("scene.fly", "Fly the camera"))) send(Action::flyCamera);
        beside(t("scene.enter", "3D Replay"));
        if (xh::button(t("scene.enter", "3D Replay"))) send(Action::enterSceneReplay);
        ImGui::EndDisabled();
        if (!can3d) {
            const char* reason = !s.hostHasSceneReplay
                ? t("scene.no_host", "This version of the game layer can only play the picture of a clip.")
                : t("scene.no_track", "This clip has only its picture. Record a new one to move the camera in it.");
            ImGui::PushStyleColor(ImGuiCol_Text,
                !s.hostHasSceneReplay ? xh::warn : xh::quiet);
            ImGui::TextWrapped("%s", s.sceneNotice.empty() ? reason : sayStatus(api, s.sceneNotice).c_str());
            ImGui::PopStyleColor();
        } else if (!s.sceneNotice.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, xh::bad);
            ImGui::TextWrapped("%s", sayStatus(api, s.sceneNotice).c_str());
            ImGui::PopStyleColor();
        }
    }
    if (s.activeProject && s.activeSegment) {
        const auto segIt = std::find_if(s.segments.begin(), s.segments.end(),
            [&](const Segment& seg) { return seg.id == s.activeSegment; });
        if (segIt != s.segments.end()) {
            const bool canToggleSeg = segIt->useSceneReplay || segIt->hasSceneTrack;
            ImGui::BeginDisabled(!canToggleSeg);
            if (xh::small_button(segIt->useSceneReplay
                    ? t("segment.export_as_3d", "Segment Export: 3D Replay (Switch to Picture)")
                    : t("segment.export_as_picture", "Segment Export: Picture (Switch to 3D Replay)"))) {
                send(Action::setSegmentMode, 0, segIt->useSceneReplay ? 0.0 : 1.0);
            }
            ImGui::EndDisabled();
        }
    }
    }
    if (part != 2) {
    const float round = em * 2.3f, line = ImGui::GetCursorScreenPos().y;
    const auto centred = [&](float height) { ImGui::SetCursorScreenPos({ImGui::GetCursorScreenPos().x, line + (round - height) / 2}); };
    if (xh::play_button(s.playing ? t("keys.pause","Pause") : t("keys.play","Play"), s.playing, round)) {
        // With camera keys set, Play means the shot, not the recorded picture.
        if (!s.playing && cameraKeyCount(s) && s.clipHasSceneTrack && s.hostHasSceneReplay) send(Action::scenePlayShot);
        else send(Action::togglePlayback, 0, s.playing ? -1. : 1.);
    }
    ImGui::SameLine(0, 10 * u);
    {
        const float large = em * 1.32f;
        const auto at = ImGui::GetCursorScreenPos();
        const float y = line + (round - large) / 2;
        const float first = xh::figures(ImGui::GetWindowDrawList(), large, {at.x, y}, xh::text, current, true);
        const std::string rest = std::string(" / ") + duration;
        const float second = xh::figures(ImGui::GetWindowDrawList(), large, {at.x + first, y}, xh::quiet, rest.c_str());
        ImGui::Dummy({first + second + 4 * u, round});
    }
    const float tools = xh::text_size(t("edit.add_marker","Set a key here")).x + ImGui::GetStyle().FramePadding.x * 2 +
                        ImGui::GetFrameHeight() * 2 + ImGui::GetStyle().ItemSpacing.x * 2;
    const bool oneLine = ImGui::GetItemRectMax().x + tools + ImGui::GetStyle().ItemSpacing.x <
                         ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (oneLine) { ImGui::SameLine(); centred(ImGui::GetFrameHeight()); }
    if (xh::button(t("edit.add_marker","Set a key here"))) send(Action::addMarker, 0, now);
    ImGui::SameLine();
    if (oneLine) centred(ImGui::GetFrameHeight());
    ImGui::BeginDisabled(!s.canUndo);
    if (xh::sign_button(t("keys.undo", "Undo"), xh::Sign::undo, xh::text, true) ||
        (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false) && s.canUndo))
        send(Action::undoEdit);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (oneLine) centred(ImGui::GetFrameHeight());
    ImGui::BeginDisabled(!s.canRedo);
    if (xh::sign_button(t("keys.redo", "Redo"), xh::Sign::redo, xh::text, true) ||
        (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false) && s.canRedo))
        send(Action::redoEdit);
    ImGui::EndDisabled();
    const char* cover = t("keys.thumbnail", "Set Thumbnail");
    const float speedWide = xh::short_slider_width(t("help.playback_speed","Playback speed"));
    const float coverWide = xh::text_size(cover).x + ImGui::GetStyle().FramePadding.x * 2;
    const float rightEnd = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const bool inRow = part == 1 && oneLine && ImGui::GetItemRectMax().x + speedWide + coverWide + em * 3 < rightEnd;
    if (inRow) {
        float rate = s.playbackPercent;
        ImGui::SetCursorScreenPos({rightEnd - coverWide - em * 1.4f - speedWide, line + (round - ImGui::GetFrameHeight()) / 2});
        if (xh::short_slider(t("help.playback_speed","Playback speed"), &rate, 5, 200, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
            send(Action::playbackSpeed, 0, rate);
        ImGui::SetCursorScreenPos({rightEnd - coverWide, line + (round - ImGui::GetFrameHeight()) / 2});
        if (xh::button(cover)) send(Action::setThumbnail);
    }
    if (oneLine) ImGui::SetCursorScreenPos({rightEnd - ImGui::GetContentRegionAvail().x, std::max(ImGui::GetCursorScreenPos().y, line + round + 6 * u)});
    if (!inRow) {
    float rate = s.playbackPercent;
    const auto pace = part == 1 ? &xh::short_slider : &xh::SliderFloat;
    if (pace(t("help.playback_speed","Playback speed"), &rate, 5, 200, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
        send(Action::playbackSpeed, 0, rate);
    if (part == 1) beside(cover);
    if (xh::button(cover)) send(Action::setThumbnail);
    }

    const auto p = ImGui::GetCursorScreenPos();
    const float width = std::max(20.f, ImGui::GetContentRegionAvail().x);
    const float ruler = em * 2.25f, height = ruler + em * (part == 1 ? 4.2f : 2.6f);
    const float mid = p.y+ruler+(height-ruler)*.5f;
    const auto x = [&](double seconds) { return p.x+6*u+static_cast<float>(std::clamp(seconds/end,0.,1.))*(width-12*u); };
    ImGui::InvisibleButton("##timeline", {width,height});
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x+width, p.y+height}, xh::bed, 7*u);
    draw->AddRect(p, {p.x+width, p.y+height}, xh::edge, 7*u);
    double step = 1;
    for (double wanted : {.1, .2, .5, 1., 2., 5., 10., 15., 30., 60., 120., 300., 600.}) {
        step = wanted;
        if (wanted/end*(width-12) > em*4.5) break;
    }
    for (int i = 0; i*step <= end + 1e-6; ++i) {
        char figure[24];
        const double at = i*step;
        if (step < 1) std::snprintf(figure, sizeof(figure), "%d:%04.1f", int(at+.01)/60, std::fmod(at+1e-6, 60.));
        else std::snprintf(figure, sizeof(figure), "%d:%02d", int(at+.01)/60, int(at+.01)%60);
        const float wide = xh::width_at(em*.78f, figure), from = x(at) + 5*u;
        draw->AddLine({x(at), p.y+ruler*.6f}, {x(at), p.y+ruler}, xh::edgeStrong);
        if (from + wide < p.x+width-4*u) draw->AddText(nullptr, em*.78f, {from, p.y+3*u}, xh::faint, figure);
    }
    // What is kept of the clip is a block, what is cut away stays dark.
    const float keptFrom = x(std::clamp(s.trimStartSeconds, 0., end)), keptTo = x(s.trimEndSeconds < 0 ? end : std::clamp(s.trimEndSeconds, 0., end));
    xh::gradient(draw, {keptFrom, p.y+ruler+2*u}, {keptTo, p.y+height-5*u}, IM_COL32(36, 58, 76, 255), IM_COL32(24, 38, 52, 255), 6*u);
    draw->AddRect({keptFrom, p.y+ruler+2*u}, {keptTo, p.y+height-5*u}, IM_COL32(62, 92, 116, 255), 6*u);
    draw->AddLine({keptFrom+6*u, mid-1.5f*u}, {keptTo-6*u, mid-1.5f*u}, xh::fade(xh::text, 60), 1.5f*u);
    const auto mouse = ImGui::GetIO().MousePos;
    const double cursor = std::clamp(static_cast<double>((mouse.x-p.x-6*u)/(width-12*u)),0.,1.)*end;
    const Marker* hit = nullptr;
    float nearest = 8.f*u;
    // Subpixel-overlapping markers share a glyph. Keep hit testing at their
    // original times and draw the selected glyph on top.
    std::bitset<4096> drawnColumns;
    const auto diamondAt = [&](float mx, ImU32 color) {
        const float m = mid-1.5f*u, k = 6*u;
        const ImVec2 diamond[] = {{mx,m-k},{mx+k,m},{mx,m+k},{mx-k,m}};
        draw->AddConvexPolyFilled(diamond,4,color);
        draw->AddPolyline(diamond,4,xh::amberInk,ImDrawFlags_Closed,u);
    };
    for (const auto& marker : s.markers) {
        const float mx = x(marker.id == draggingMarker_ ? dragSeconds_ : marker.seconds);
        if (!std::isfinite(mx)) continue;
        const auto column = static_cast<std::size_t>(std::clamp(
            (mx - p.x) * std::min(1.f, 4095.f / width), 0.f, 4095.f));
        if (!drawnColumns.test(column)) {
            drawnColumns.set(column);
            diamondAt(mx, gold);
        }
        const float distance = std::abs(mouse.x-mx);
        if (distance < nearest && std::abs(mouse.y-mid)<10*u) { hit = &marker; nearest = distance; }
    }
    if (selected) {
        const float mx = x(selected->id == draggingMarker_ ? dragSeconds_ : selected->seconds);
        if (std::isfinite(mx)) diamondAt(mx, paper);
    }
    playhead(draw, x(now), p.y+ruler-11*u, p.y+height-2*u); // below the figures
    if (ImGui::IsItemClicked()) {
        draggingMarker_ = 0;
        if (hit) {
            selectedMarker_ = hit->id;
            selected = hit;
            if (!hit->boundary) { draggingMarker_ = hit->id; dragSeconds_ = hit->seconds; }
            send(Action::seek,0,hit->seconds);
        }
    }
    if (ImGui::IsItemActive()) {
        if (draggingMarker_ && ImGui::IsMouseDragging(0)) dragSeconds_ = cursor;
        else if (!draggingMarker_ && !(hit && ImGui::IsItemClicked())) send(Action::seek,0,cursor);
    }
    if (draggingMarker_ && !ImGui::IsMouseDown(0)) {
        if (ImGui::IsItemDeactivated() && ImGui::GetIO().MouseDragMaxDistanceSqr[0] >=
            ImGui::GetIO().MouseDragThreshold*ImGui::GetIO().MouseDragThreshold)
            send(Action::moveMarker,draggingMarker_,cursor);
        draggingMarker_ = 0;
    }
    // The numeric playhead also supports keyboard/gamepad navigation.
    double position = now;
    const auto pull = part == 1 ? &xh::line_slider : &xh::SliderScalar;
    if (pull(t("ui.playhead","Playhead"), ImGuiDataType_Double, &position, &start, &end,
             "%.3f s", ImGuiSliderFlags_AlwaysClamp)) send(Action::seek,0,position);
    }
    if (part == 1) return;
    if (xh::CollapsingHeader(t("ui.dolly_preview","Dolly preview"))) {
        const float width = std::max(20.f, ImGui::GetContentRegionAvail().x);
        auto* draw = ImGui::GetWindowDrawList();
        if (const auto preview = api.dollyPreview()) {
            const auto& points = preview->path;
            auto low = preview->eye, high = low;
            for (size_t i=0; i<points.size(); ++i) {
                for (int axis=0; axis<2; ++axis) {
                    low[axis] = std::min(low[axis],points[i][axis]);
                    high[axis] = std::max(high[axis],points[i][axis]);
                }
            }
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const ImVec2 size{width,90.f};
            ImGui::Dummy(size);
            const double scale = std::min((width-16)/std::max(1e-6,high[0]-low[0]),
                                          (size.y-16)/std::max(1e-6,high[1]-low[1]));
            const auto project = [&](const DollyPreview::Point& v) -> ImVec2 {
                return {origin.x+width*.5f+float(scale*(v[0]-(low[0]+high[0])*.5)),
                        origin.y+size.y*.5f-float(scale*(v[1]-(low[1]+high[1])*.5))};
            };
            for (size_t i=1; i<points.size(); ++i)
                draw->AddLine(project(points[i-1]),project(points[i]),gold,2.f);
            const auto eye = project(preview->eye);
            const double yaw = preview->headingRadians;
            draw->AddCircleFilled(eye,4.f,paper);
            draw->AddLine(eye,{eye.x-8*float(std::sin(yaw)),eye.y-8*float(std::cos(yaw))},paper,2.f);
            ImGui::Text("XYZ  %.2f  %.2f  %.2f",preview->eye[0],preview->eye[1],preview->eye[2]);
        } else xh::note(t("ui.dolly_hint","Choose Dolly on the starting marker and scrub to the shot."));
    }
    std::string count = std::to_string(s.markers.size()); // none is chosen: how many there are
    const char* preview = s.markers.empty() ? t("common.none","None") : count.c_str();
    if (selected) {
        timeText(selected->seconds,current);
        preview = current;
    }
    if (xh::BeginCombo(t("edit.markers","Camera keys"), preview)) {
        for (const auto& m : s.markers) {
            timeText(m.seconds,current);
            pushStableId(m.id);
            if (ImGui::Selectable(current,m.id == selectedMarker_)) { selected = &m; selectedMarker_ = m.id; send(Action::seek,0,m.seconds); }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (s.clipHasSceneTrack || !s.sceneActors.empty()) {
        const ImGuiTreeNodeFlags actorFlags = s.sceneReplayActive ? ImGuiTreeNodeFlags_DefaultOpen : 0;
        if (xh::CollapsingHeader(t("actor.panel_title", "Scene Actors"), actorFlags)) {
            if (s.sceneActors.empty()) {
                xh::note(t("actor.empty", "No actors recorded in this clip's scene track."));
            } else {
                const SceneActor* pickedActor = nullptr;
                for (const auto& a : s.sceneActors) {
                    if (a.id == s.selectedActor) { pickedActor = &a; break; }
                }
                if (ImGui::BeginChild("##scene_actors_list", {0.f, (em * 1.75f + ImGui::GetStyle().ItemSpacing.y) * std::min(4.f, float(s.sceneActors.size())) - ImGui::GetStyle().ItemSpacing.y +
                                      ImGui::GetStyle().WindowPadding.y * 2},
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened)) {
                    std::array<int, 4> ofKind{}, seen{};
                    for (const auto& a : s.sceneActors) if (!a.isPlayer) ++ofKind[std::min<std::size_t>(a.kind, 3)];
                    for (const auto& actor : s.sceneActors) {
                        pushStableId(actor.id);
                        char tStart[48], tEnd[48];
                        timeText(actor.firstSeconds, tStart);
                        timeText(actor.lastSeconds, tEnd);
                        const char* kindName = actor.isPlayer
                            ? t("actor.kind.player", "Player")
                            : actor.kind == 1 ? t("actor.kind.ped", "Person")
                            : actor.kind == 2 ? t("actor.kind.vehicle", "Car")
                            : t("actor.kind.prop", "Prop");
                        // "Person 2": counted among their own kind. The numbers are for the tooltip.
                        std::string words = kindName;
                        const auto kind = std::min<std::size_t>(actor.kind, 3);
                        if (!actor.isPlayer) {
                            ++seen[kind];
                            if (ofKind[kind] > 1) words += " " + std::to_string(seen[kind]);
                        }
                        const auto plain = [](double v, char (&out)[24]) {
                            const int whole = static_cast<int>(std::clamp(std::isfinite(v) ? v : 0., 0., 359999.));
                            std::snprintf(out, sizeof(out), "%d:%02d", whole / 60, whole % 60);
                        };
                        char from[24], to[24], times[64], numbers[96];
                        plain(actor.firstSeconds, from);
                        plain(actor.lastSeconds, to);
                        std::snprintf(times, sizeof(times), "%s - %s", from, to);
                        std::snprintf(numbers, sizeof(numbers), "#%llu   0x%llx\n%s - %s", static_cast<unsigned long long>(actor.id),
                                      static_cast<unsigned long long>(actor.modelHash), tStart, tEnd);
                        const ImU32 rowColor = actor.aliveAtPlayhead ? paper : xh::quiet;
                        const bool picked = xh::row("##actor_row", actor.id == s.selectedActor, words.c_str(), times, nullptr, 0, rowColor);
                        ImGui::SetItemTooltip("%s", numbers);
                        if (picked) {
                            Command cmd{Action::selectActor, clip.id, 0, 0., {}, s.activeProject, s.activeSegment};
                            cmd.actor = actor.id;
                            api.submit(cmd);
                            pickedActor = &actor;
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
                if (pickedActor) {
                    if (observedBoneActor_ != pickedActor->id) {
                        observedBoneActor_ = pickedActor->id;
                        selectedActorBone_ = 0;
                    }
                    const CameraTarget* pickedTarget = nullptr;
                    for (const auto& ct : s.cameraTargets) {
                        if (ct.entity.id == pickedActor->id) { pickedTarget = &ct; break; }
                    }
                    if (pickedTarget && !pickedTarget->bones.empty()) {
                        const char* bonePreview = t("common.none", "None");
                        bool boneStillValid = (selectedActorBone_ == 0);
                        for (const auto& b : pickedTarget->bones) {
                            if (b.id == selectedActorBone_) {
                                bonePreview = b.name.c_str();
                                boneStillValid = true;
                                break;
                            }
                        }
                        if (!boneStillValid) selectedActorBone_ = 0;
                        if (xh::BeginCombo(t("marker.attach_bone", "Bone"), bonePreview)) {
                            if (ImGui::Selectable(t("common.none", "None"), selectedActorBone_ == 0))
                                selectedActorBone_ = 0;
                            for (const auto& b : pickedTarget->bones) {
                                pushStableId(b.id);
                                if (ImGui::Selectable(b.name.c_str(), b.id == selectedActorBone_))
                                    selectedActorBone_ = b.id;
                                ImGui::PopID();
                            }
                            ImGui::EndCombo();
                        }
                    } else {
                        selectedActorBone_ = 0;
                    }
                    const TargetBinding chosenBinding{pickedActor->id, selectedActorBone_};
                    auto seedLookAtPosition = [&](Marker& targetMarker) {
                        const bool isZeroPos = targetMarker.position[0] == 0.f &&
                                               targetMarker.position[1] == 0.f &&
                                               targetMarker.position[2] == 0.f;
                        if (targetMarker.attach.entity != 0 || !isZeroPos) return;
                        if (pickedActor->position) {
                            targetMarker.position[0] = static_cast<float>((*pickedActor->position)[0]);
                            targetMarker.position[1] = static_cast<float>((*pickedActor->position)[1]) - 4.0f;
                            targetMarker.position[2] = static_cast<float>((*pickedActor->position)[2]) + 1.5f;
                        } else if (s.recordedCamera) {
                            targetMarker.position[0] = s.recordedCamera->position.x;
                            targetMarker.position[1] = s.recordedCamera->position.y;
                            targetMarker.position[2] = s.recordedCamera->position.z;
                        } else {
                            targetMarker.attach = {pickedActor->id, 0};
                            targetMarker.position[1] = -4.0f;
                            targetMarker.position[2] = 1.5f;
                        }
                    };
                    auto applyActorPreset = [&](Camera mode, bool isAttach, float orbitYawDeg = 0.f) {
                        if (selected) {
                            auto updated = *selected;
                            const bool hadLocalOffset = selected->camera == Camera::attached ||
                                ((selected->camera == Camera::free || selected->camera == Camera::lookAt) &&
                                 selected->attach.entity != 0);
                            updated.camera = mode;
                            if (isAttach) {
                                updated.attach = chosenBinding;
                                if (!hadLocalOffset ||
                                    (updated.position[0] == 0.f && updated.position[1] == 0.f &&
                                     updated.position[2] == 0.f)) {
                                    updated.position[0] = 0.f;
                                    updated.position[1] = chosenBinding.bone ? -1.2f : -3.0f;
                                    updated.position[2] = chosenBinding.bone ? 0.15f : 1.2f;
                                    updated.rotationDegrees[0] = updated.rotationDegrees[1] =
                                        updated.rotationDegrees[2] = 0.f;
                                }
                                if (selected->camera != Camera::attached) updated.lookAt = {};
                            } else {
                                updated.lookAt = chosenBinding;
                                if (mode >= Camera::front && mode <= Camera::top) {
                                    updated.presetDistanceMeters = std::max(0.5f, updated.presetDistanceMeters);
                                    updated.rotationDegrees[2] = orbitYawDeg;
                                } else if (mode == Camera::lookAt) {
                                    seedLookAtPosition(updated);
                                }
                            }
                            api.submit({Action::changeMarker, clip.id, updated.id, 0., updated, s.activeProject, s.activeSegment});
                        } else {
                            Marker m{};
                            m.camera = mode;
                            m.blend = Blend::film;
                            m.film.emplace().keepClear = true;
                            if (isAttach) {
                                m.attach = chosenBinding;
                                m.position[1] = chosenBinding.bone ? -1.2f : -3.0f;
                                m.position[2] = chosenBinding.bone ? 0.15f : 1.2f;
                            } else {
                                m.lookAt = chosenBinding;
                                m.presetDistanceMeters = 4.0f;
                                m.rotationDegrees[2] = orbitYawDeg;
                                m.focusMeters = 0.0f; // auto-focus on target actor/bone
                                if (mode == Camera::lookAt) seedLookAtPosition(m);
                            }
                            api.submit({Action::addMarker, clip.id, 0, now, m, s.activeProject, s.activeSegment});
                        }
                    };
                    if (xh::button(t("actor.focus", "Focus Actor"))) {
                        Command cmd{Action::focusActor, clip.id, 0, 0., {}, s.activeProject, s.activeSegment};
                        cmd.actor = pickedActor->id;
                        api.submit(cmd);
                    }
                    beside(t("actor.pick_look_at", "Target Look At"));
                    if (xh::button(t("actor.pick_look_at", "Target Look At")))
                        applyActorPreset(Camera::lookAt, false);
                    beside(t("actor.pick_attach", "Attach Camera"));
                    if (xh::button(t("actor.pick_attach", "Attach Camera")))
                        applyActorPreset(Camera::attached, true);
                    if (xh::small_button(t("camera.orbit", "Orbit")))
                        applyActorPreset(Camera::back, false, 35.f);
                    beside(t("camera.back", "Back"));
                    if (xh::small_button(t("camera.back", "Back")))
                        applyActorPreset(Camera::back, false, 0.f);
                    beside(t("camera.side", "Side"));
                    if (xh::small_button(t("camera.side", "Side")))
                        applyActorPreset(Camera::side, false, 0.f);
                    beside(t("camera.front", "Front"));
                    if (xh::small_button(t("camera.front", "Front")))
                        applyActorPreset(Camera::front, false, 0.f);
                }
            }
        }
    }
    if (s.clipHasSceneTrack || s.recordedCamera || !s.sceneActors.empty()) cameraMoves(clip, s, api);
    if (selected) {
        auto marker = *selected;
        heading(t("edit.title.marker","CAMERA KEY"));
        if (s.sceneFreecamActive) {
            if (xh::button(t("marker.use_freecam", "Capture Free Camera Pose")))
                send(Action::applySceneFreecamToMarker, marker.id);
        }
        const char* blends[] = {t("marker.blend.none","No Blend"), t("marker.blend.linear","Linear"),
                                t("marker.blend.smooth","Smooth"), t("marker.blend.spline","Spline"), t("marker.blend.ease","Ease"), t("marker.blend.dolly","Dolly"),
                                t("marker.blend.film","Film move")};
        int blend = static_cast<int>(marker.blend);
        bool changed = xh::Combo(t("marker.blend","Blend"), &blend, blends,IM_ARRAYSIZE(blends));
        marker.blend = static_cast<Blend>(blend);
        if (marker.blend == Blend::film && !marker.film) marker.film.emplace();
        if (marker.blend == Blend::spline) changed |= splineInspector(marker, s, api);
        if (marker.blend == Blend::dolly) {
            auto settings = marker.spline.value_or(s.splineDefaults);
            bool eased = xh::SliderFloat(t("spline.ease_in","Ease In"), &settings.easeIn, 0, 1);
            eased |= xh::SliderFloat(t("spline.ease_out","Ease Out"), &settings.easeOut, 0, 1);
            if (eased) { marker.spline = settings; changed = true; }
        }
        const char* cameras[] = {t("camera.game","Game Camera"), t("camera.free","Free Camera"),
            t("camera.front","Front"), t("camera.back","Back"), t("camera.side","Side"),
            t("camera.top","Top"), t("camera.look_at","Look At"), t("camera.attached","Attached")};
        int camera = static_cast<int>(marker.camera);
        if (xh::Combo(t("marker.camera","Camera"), &camera, cameras, IM_ARRAYSIZE(cameras))) {
            marker.camera = static_cast<Camera>(camera);
            if ((marker.camera == Camera::lookAt || marker.camera == Camera::free) &&
                marker.attach.entity == 0 &&
                marker.position[0] == 0.f && marker.position[1] == 0.f && marker.position[2] == 0.f) {
                bool seeded = false;
                if (marker.lookAt.entity) {
                    for (const auto& a : s.sceneActors) {
                        if (a.id == marker.lookAt.entity && a.position) {
                            marker.position[0] = static_cast<float>((*a.position)[0]);
                            marker.position[1] = static_cast<float>((*a.position)[1]) - 4.0f;
                            marker.position[2] = static_cast<float>((*a.position)[2]) + 1.5f;
                            seeded = true;
                            break;
                        }
                    }
                }
                if (!seeded && s.recordedCamera) {
                    marker.position[0] = s.recordedCamera->position.x;
                    marker.position[1] = s.recordedCamera->position.y;
                    marker.position[2] = s.recordedCamera->position.z;
                }
            }
            changed = true;
        }
        if (marker.camera == Camera::free || marker.camera == Camera::attached || marker.camera == Camera::lookAt ||
            marker.blend == Blend::dolly) {
            changed |= targetBinding(marker.attach, t("marker.attach", "Attach Target"),
                                     t("marker.attach_bone", "Attach Bone"), s, api);
        }
        if (marker.camera != Camera::recorded || marker.blend == Blend::dolly) {
            changed |= targetBinding(marker.lookAt, t("marker.look_at", "Look At Target"),
                                     t("marker.look_at_bone", "Look At Bone"), s, api);
        }
        if (marker.camera >= Camera::front && marker.camera <= Camera::top) {
            changed |= xh::SliderFloat(t("camera.preset_distance","Distance (m)"),
                &marker.presetDistanceMeters, .1f, 100.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            changed |= xh::SliderFloat(t("marker.orbit_yaw", "Orbit Yaw"),
                &marker.rotationDegrees[2], -180.f, 180.f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
            changed |= xh::SliderFloat(t("marker.orbit_pitch", "Orbit Pitch"),
                &marker.rotationDegrees[0], -80.f, 80.f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
            changed |= xh::SliderFloat(t("marker.roll", "Roll"),
                &marker.rotationDegrees[1], -180.f, 180.f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
        } else if (marker.camera != Camera::recorded || marker.blend == Blend::dolly) {
            if (xh::DragFloat3(t("marker.position","Position"), marker.position, .05f)) changed = true;
            if (xh::DragFloat3(t("ui.rotation","Rotation"), marker.rotationDegrees, .25f)) changed = true;
        }
        if (!marker.boundary) {
            double timestamp = marker.seconds;
            if (xh::SliderScalar(t("ui.marker_time","Marker time"), ImGuiDataType_Double, &timestamp,
                                    &start, &end, "%.3f s", ImGuiSliderFlags_AlwaysClamp))
                send(Action::moveMarker, marker.id, timestamp);
        }
        const auto slider = [&](const char* label, float& value, float low, float high, const char* format) {
            if (xh::SliderFloat(label,&value,low,high,format,ImGuiSliderFlags_AlwaysClamp)) changed = true;
        };
        slider(t("marker.speed","Speed"),marker.speedPercent,5,200,"%.0f%%");
        slider(t("marker.fov","Field of View"),marker.fieldOfView,1,177.6f,"%.1f deg");
        bool focusOnTarget = marker.focusMeters <= 0.f;
        if (xh::Checkbox(t("marker.dof_focus_target", "Focus on target actor"), &focusOnTarget)) {
            marker.focusMeters = focusOnTarget ? 0.f
                : (s.sceneActiveFocusMeters >= 0.1f ? s.sceneActiveFocusMeters : 5.f);
            changed = true;
        }
        if (focusOnTarget) {
            ImGui::TextDisabled("%s: %.1f m", t("marker.focus_distance", "Focus Distance"),
                s.sceneActiveFocusMeters > 0.f ? s.sceneActiveFocusMeters : 5.f);
        } else {
            slider(t("marker.focus_distance","Focus Distance"),marker.focusMeters,.1f,1000,"%.1f m");
        }
        slider(t("marker.dof","Depth of Field"),marker.blurPercent,0,100,"%.0f%%");
        if (marker.blurPercent > 0 && s.clipHasSceneTrack && !s.sceneReplayActive)
            xh::note(t("marker.dof_needs_scene", "The blur is seen in 3D Replay and in its films."));
        else if (marker.blurPercent > 0 && s.depthMissing)
            ImGui::TextWrapped("%s", t("marker.dof_no_depth",
                "The game gives no depth picture, so nothing is blurred. Switch DLSS, FSR or XeSS on."));
        slider(t("marker.shake","Shake"),marker.shakePercent,0,100,"%.0f%%");
        if (marker.shakePercent > 0 && marker.shakePreset == ShakePreset::none) marker.shakePreset = ShakePreset::handheld;
        {
            const char* shakePresets[] = {
                t("common.off_cap", "Off"),
                t("shake.simple_subtle", "Subtle"),
                t("shake.handheld", "Handheld"),
                t("shake.walking", "Walking"),
                t("shake.running", "Running"),
                t("shake.simple_vehicle", "Vehicle"),
                t("shake.wagon", "Rough road"),
                t("shake.air", "Air Turbulence"),
                t("shake.drunk", "Drunk"),
                t("shake.simple_earthquake", "Earthquake"),
                t("shake.explosion", "Explosion (one-shot)"),
                t("shake.gunshot", "Gunshot (one-shot)"),
                t("shake.steadicam", "Steadicam"),
                t("shake.custom", "Custom")
            };
            int sp = std::clamp(static_cast<int>(marker.shakePreset), 0, static_cast<int>(IM_ARRAYSIZE(shakePresets) - 1));
            if (xh::Combo(t("shake.preset", "Shake Preset"), &sp, shakePresets, IM_ARRAYSIZE(shakePresets))) {
                marker.shakePreset = static_cast<ShakePreset>(sp);
                if (marker.shakePreset == ShakePreset::none) marker.shakePercent = 0.f;
                else if (marker.shakePercent <= 0.f) marker.shakePercent = 35.f;
                changed = true;
            }
            if (marker.shakePreset == ShakePreset::custom) {
                slider(t("shake.frequency", "Frequency (Hz)"), marker.shakeFrequencyHz, 0.25f, 30.f, "%.2f Hz");
            }
            if (marker.shakePercent > 0.f && marker.shakePreset != ShakePreset::none) {
                std::uint32_t step = 1;
                if (xh::InputScalar(t("shake.pattern", "Shake Seed"), ImGuiDataType_U32, &marker.shakeSeed, &step))
                    changed = true;
            }
        }
        changed |= filmInspector(marker, clip, s, api);
        if (changed) api.submit({Action::changeMarker,clip.id,marker.id,0,marker,s.activeProject,s.activeSegment});
        if (xh::small_button(t("marker.copy", "Copy marker")) ||
            (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))) {
            markerClipboard_ = marker;
        }
        beside(t("marker.paste", "Paste marker"));
        ImGui::BeginDisabled(!markerClipboard_.has_value());
        if (xh::small_button(t("marker.paste", "Paste marker")) ||
            (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && markerClipboard_.has_value())) {
            Marker pasted = *markerClipboard_;
            pasted.id = marker.id;
            pasted.seconds = marker.seconds;
            pasted.boundary = marker.boundary;
            api.submit({Action::changeMarker, clip.id, marker.id, 0, pasted, s.activeProject, s.activeSegment});
        }
        ImGui::EndDisabled();
        beside(t("tools.duplicate", "Duplicate"));
        if (xh::small_button(t("tools.duplicate", "Duplicate"))) {
            Marker dup = marker;
            dup.boundary = false;
            const double dupTime = std::min(end, marker.seconds + 0.5);
            api.submit({Action::addMarker, clip.id, 0, dupTime, dup, s.activeProject, s.activeSegment});
        }
        // No question here: Undo brings it back.
        if (!marker.boundary && xh::button(t("marker.delete","Delete"))) send(Action::removeMarker,marker.id);
    }
    if (xh::CollapsingHeader(t("overlay.timeline","Titles and transitions"))) {
        const char* allKindNames[] = {
            t("overlay.title","Title"),
            t("overlay.to_black","Fade to black"),
            t("overlay.from_black","Fade from black"),
            t("overlay.to_white","Fade to white"),
            t("overlay.from_white","Fade from white"),
            t("overlay.dissolve","Dissolve into next clip"),
            t("overlay.dip_black","Dip to black"),
            t("overlay.dip_white","Dip to white"),
            t("overlay.wipe_left","Wipe left"),
            t("overlay.wipe_right","Wipe right"),
            t("overlay.wipe_up","Wipe up"),
            t("overlay.wipe_down","Wipe down"),
            t("overlay.iris_in","Iris in"),
            t("overlay.iris_out","Iris out"),
            t("overlay.letterbox_in","Cinematic bars")
        };
        const bool hasNext = s.activeSegment && !s.segments.empty() && s.segments.back().id != s.activeSegment;
        std::vector<int> availableKinds;
        std::vector<const char*> availableLabels;
        availableKinds.reserve(IM_ARRAYSIZE(allKindNames));
        availableLabels.reserve(IM_ARRAYSIZE(allKindNames));
        for (int i = 0; i < IM_ARRAYSIZE(allKindNames); ++i) {
            if (i == static_cast<int>(replay::format::CueKind::dissolve) && !hasNext) continue;
            availableKinds.push_back(i);
            availableLabels.push_back(allKindNames[i]);
        }
        int comboIdx = 0;
        for (int i = 0; i < static_cast<int>(availableKinds.size()); ++i) {
            if (availableKinds[i] == cueKind_) { comboIdx = i; break; }
        }
        if (xh::Combo(t("overlay.kind","Overlay type"), &comboIdx, availableLabels.data(),
                         static_cast<int>(availableLabels.size()))) {
            cueKind_ = availableKinds[comboIdx];
        }
        cueKind_ = availableKinds[comboIdx];
        if (!cueKind_) {
            xh::InputText(t("overlay.text","Title text"),titleText_,sizeof(titleText_));
            if (xh::TreeNode(t("overlay.title_style", "Title styling"))) {
                if (xh::small_button(t("overlay.pos_lower_left", "Lower left"))) {
                    cueStyle_.x = 0.08f; cueStyle_.y = 0.80f; cueStyle_.align = replay::format::TextAlign::left;
                }
                beside(t("overlay.pos_lower_center", "Lower center"));
                if (xh::small_button(t("overlay.pos_lower_center", "Lower center"))) {
                    cueStyle_.x = 0.50f; cueStyle_.y = 0.82f; cueStyle_.align = replay::format::TextAlign::center;
                }
                beside(t("overlay.pos_top_center", "Top center"));
                if (xh::small_button(t("overlay.pos_top_center", "Top center"))) {
                    cueStyle_.x = 0.50f; cueStyle_.y = 0.08f; cueStyle_.align = replay::format::TextAlign::center;
                }
                beside(t("overlay.pos_center_card", "Center card"));
                if (xh::small_button(t("overlay.pos_center_card", "Center card"))) {
                    cueStyle_.x = 0.50f; cueStyle_.y = 0.45f; cueStyle_.align = replay::format::TextAlign::center;
                    cueStyle_.card_rgba = IM_COL32(18, 16, 15, 220);
                }
                xh::SliderFloat(t("overlay.pos_x", "Position X"), &cueStyle_.x, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                xh::SliderFloat(t("overlay.pos_y", "Position Y"), &cueStyle_.y, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                xh::SliderFloat(t("overlay.text_size", "Font size"), &cueStyle_.height, 0.015f, 0.20f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                const char* aligns[] = {t("overlay.align_left", "Left"), t("overlay.align_center", "Center"),
                                        t("overlay.align_right", "Right")};
                int alignVal = static_cast<int>(cueStyle_.align);
                if (xh::Segmented(t("overlay.align", "Alignment"), &alignVal, aligns, 3))
                    cueStyle_.align = static_cast<replay::format::TextAlign>(alignVal);
                xh::Checkbox(t("overlay.shadow", "Drop shadow"), &cueStyle_.shadow);
                ImVec4 col = ImGui::ColorConvertU32ToFloat4(cueStyle_.rgba);
                if (xh::ColorEdit4(t("overlay.text_color", "Text colour"), &col.x))
                    cueStyle_.rgba = ImGui::ColorConvertFloat4ToU32(col);
                bool hasCard = (cueStyle_.card_rgba >> 24) != 0;
                if (xh::Checkbox(t("overlay.title_card", "Background card"), &hasCard))
                    cueStyle_.card_rgba = hasCard ? IM_COL32(18, 16, 15, 220) : 0u;
                if (hasCard) {
                    ImVec4 cardCol = ImGui::ColorConvertU32ToFloat4(cueStyle_.card_rgba);
                    if (xh::ColorEdit4(t("overlay.card_color", "Card colour"), &cardCol.x))
                        cueStyle_.card_rgba = ImGui::ColorConvertFloat4ToU32(cardCol);
                }
                int fin = static_cast<int>(cueStyle_.fade_in_ms);
                int fout = static_cast<int>(cueStyle_.fade_out_ms);
                if (xh::SliderInt(t("overlay.fade_in", "Fade in (ms)"), &fin, 0, 5000))
                    cueStyle_.fade_in_ms = static_cast<std::uint32_t>(std::max(0, fin));
                if (xh::SliderInt(t("overlay.fade_out", "Fade out (ms)"), &fout, 0, 5000))
                    cueStyle_.fade_out_ms = static_cast<std::uint32_t>(std::max(0, fout));
                ImGui::TreePop();
            }
        }
        xh::SliderFloat(t("overlay.length","Length (seconds)"),&cueLength_,0.1f,30.f);
        auto begin=uint32_t(std::llround(now*1000));
        auto finish=uint32_t(std::llround(std::min(end,now+cueLength_)*1000));
        ImGui::BeginDisabled(begin>=finish || (!cueKind_ && !titleText_[0]));
        if (xh::button(t("overlay.add","Add at playhead"))) {
            Command cmd{Action::addCue,clip.id,0,0,{},s.activeProject,s.activeSegment};
            cmd.cue={replay::format::CueKind(cueKind_),begin,finish,cueKind_ ? "" : titleText_,
                     cueKind_ ? replay::format::CueStyle{} : cueStyle_};
            api.submit(cmd);
        }
        ImGui::EndDisabled();
        for (size_t i=0;i<s.cues.size();++i) {
            const auto& c=s.cues[i];
            ImGui::PushID(int(i));
            const int kIdx = std::clamp(int(c.kind), 0, static_cast<int>(IM_ARRAYSIZE(allKindNames) - 1));
            if (xh::small_button(t("keys.remove","Remove"))) {
                Command cmd{Action::removeCue,clip.id,0,double(i),{},s.activeProject,s.activeSegment};
                cmd.cue=c;
                api.submit(cmd);
            }
            ImGui::SameLine();
            ImGui::TextWrapped("%.2f - %.2f  %s",c.begin_ms*.001,c.end_ms*.001,
                               c.kind==replay::format::CueKind::title ? c.text.c_str() : allKindNames[kIdx]);
            ImGui::PopID();
        }
    }
    double trimStart = std::clamp(s.trimStartSeconds, 0., end);
    double trimEnd = s.trimEndSeconds < 0 ? end : std::clamp(s.trimEndSeconds, trimStart, end);
    if (xh::SliderScalar(t("ui.trim_in","Trim in"), ImGuiDataType_Double, &trimStart, &start, &trimEnd,
                            "%.3f s", ImGuiSliderFlags_AlwaysClamp) && trimStart < trimEnd)
        send(Action::setTrimStart,0,trimStart);
    if (xh::SliderScalar(t("ui.trim_out","Trim out"), ImGuiDataType_Double, &trimEnd, &trimStart, &end,
                            "%.3f s", ImGuiSliderFlags_AlwaysClamp) && trimEnd > trimStart)
        send(Action::setTrimEnd,0,trimEnd);
    if (s.activeProject && s.activeSegment) {
        // Both halves must retain the project editor's 66 ms minimum.
        ImGui::BeginDisabled(std::round(now * 1000) - std::round(trimStart * 1000) < 66 ||
                             std::round(trimEnd * 1000) - std::round(now * 1000) < 66);
        if (xh::button(t("ui.split_segment", "Split at playhead")))
            send(Action::splitSegment, 0, now);
        ImGui::EndDisabled();
    }
    ImGui::Separator();
    if (xh::button(t("help.save_the_clip","Save clip"))) send(Action::saveClip);
    beside(t("edit.save_still","Save still"));
    if (xh::button(t("edit.save_still","Save still"))) send(Action::saveStill);
    if (part) return; // the bar has it
    beside(t("edit.export","Export video"));
    if (xh::button(t("edit.export","Export video"), {0, 0}, s.guideVisible ? xh::Kind::normal : xh::Kind::primary)) send(Action::exportClip);
}

void EditorUi::movies(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    heading(t("movies.title", "FINISHED MOVIES"));
    if (xh::button(t("movies.open_folder", "Open export folder")))
        api.submit({Action::openExportsFolder});
    beside(t("movies.open_photos", "Open photo folder"));
    if (xh::button(t("movies.open_photos", "Open photo folder"))) {
        Command photos{Action::openExportsFolder};
        photos.choice = 1;
        api.submit(photos);
    }
    beside(t("movies.show_file", "Show film in its folder"));
    ImGui::BeginDisabled(!selectedMovie_);
    if (xh::button(t("movies.show_file", "Show film in its folder")))
        api.submit({Action::showMovieInFolder, selectedMovie_});
    ImGui::EndDisabled();
    beside(t("movies.refresh", "Refresh"));
    if (xh::button(t("movies.refresh", "Refresh")))
        api.submit({Action::refreshMovies});

    if (s.movies.empty()) {
        ImGui::TextWrapped("%s", t("movies.empty", "No finished exports yet. Export a clip or project to see it here."));
        selectedMovie_ = deleteMovieCandidate_ = 0;
        return;
    }

    xh::InputText(t("ui.clip_filter", "Filter by name"), movieFilter_, sizeof(movieFilter_));
    const char* orders[] = {
        t("gallery.sort.date", "Date"),
        t("ui.name_order", "Name (A-Z)"),
        t("ui.longest_first", "Longest first"),
        t("movies.sort.largest", "Largest first")
    };
    xh::Combo(t("gallery.sort_by", "Sort by"), &movieSort_, orders, IM_ARRAYSIZE(orders));

    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    const std::string_view filter(movieFilter_);
    std::vector<const FinishedMovie*> visible;
    for (const auto& m : s.movies) {
        if (filter.empty() || std::search(m.name.begin(), m.name.end(), filter.begin(), filter.end(),
            [&](char a, char b) { return fold(a) == fold(b); }) != m.name.end())
            visible.push_back(&m);
    }
    if (movieSort_ == 1) {
        std::stable_sort(visible.begin(), visible.end(), [&](const FinishedMovie* a, const FinishedMovie* b) {
            return std::lexicographical_compare(a->name.begin(), a->name.end(), b->name.begin(), b->name.end(),
                [&](char x, char y) { return static_cast<unsigned char>(fold(x)) < static_cast<unsigned char>(fold(y)); });
        });
    } else if (movieSort_ == 2) {
        std::stable_sort(visible.begin(), visible.end(), [](const FinishedMovie* a, const FinishedMovie* b) {
            return (std::isfinite(a->durationSeconds) ? a->durationSeconds : 0.) >
                   (std::isfinite(b->durationSeconds) ? b->durationSeconds : 0.);
        });
    } else if (movieSort_ == 3) {
        std::stable_sort(visible.begin(), visible.end(), [](const FinishedMovie* a, const FinishedMovie* b) {
            return a->bytes > b->bytes;
        });
    }

    if (visible.empty()) {
        ImGui::TextUnformatted(t("movies.no_matches", "No matching finished exports."));
        return;
    }

    const FinishedMovie* selected = nullptr;
    for (const FinishedMovie* item : visible) {
        if (item->id == selectedMovie_) {
            selected = item;
            break;
        }
    }
    if (!selected) {
        selected = visible.front();
        selectedMovie_ = selected->id;
    }

    for (const FinishedMovie* item : visible) {
        const auto& entry = *item;
        pushStableId(entry.id);
        const float em = ImGui::GetFontSize(), height = em * 3.7f, inset = em * .4f, whole = ImGui::GetContentRegionAvail().x;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (xh::card_row("##movie", entry.id == selectedMovie_, height)) {
            if (selectedMovie_ != entry.id && s.activeMovie) api.submit({Action::closeMovie});
            selectedMovie_ = entry.id;
            selected = &entry;
            revealMovie_ = true;
            api.submit({Action::openMovie, entry.id});
        }
        const ImVec2 below = ImGui::GetCursorScreenPos();
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 thumb{at.x + inset, at.y + inset}, size{(height - 2 * inset) * 1.8f, height - 2 * inset};
        thumbnail(draw, thumb, size, 0, entry.preview ? &*entry.preview : nullptr);
        const float words = thumb.x + size.x + em * .8f, first = at.y + height * .5f - em * 1.28f, second = first + em * 1.42f;
        const float bin = at.x + whole - inset - ImGui::GetFrameHeight();
        char dur[48], sz[48], line[192];
        if (entry.durationSeconds > 0.) timeText(entry.durationSeconds, dur);
        else std::snprintf(dur, sizeof(dur), "-");
        sizeText(entry.bytes, sz);
        std::snprintf(line, sizeof(line), "%s     %s     %s", dur, sz, entry.date.empty() ? "-" : entry.date.c_str());
        draw->PushClipRect(at, {bin - em * .3f, at.y + height}, true);
        xh::strong(draw, em * 1.05f, {words, first}, xh::text, entry.name.c_str(), entry.name.c_str() + entry.name.size());
        xh::figures(draw, em, {words, second}, xh::quiet, line);
        draw->PopClipRect();
        ImGui::SetCursorScreenPos({bin, at.y + (height - ImGui::GetFrameHeight()) / 2});
        if (xh::sign_button(t("keys.delete", "Delete"), xh::Sign::bin)) deleteMovieCandidate_ = entry.id;
        ImGui::SetCursorScreenPos(below);
        ImGui::PopID();
    }

    if (selected) {
        ImGui::Separator();
        heading(selected->name.c_str());
        const bool isActive = s.activeMovie == selected->id;
        const float availW = std::min(1280.f, std::max(144.f, ImGui::GetContentRegionAvail().x));
        const float mostH = std::max(216.f, ImGui::GetMainViewport()->WorkSize.y * .5f);
        float previewW = availW;
        float previewH = previewW * 9.f / 16.f;
        if (selected->width && selected->height) {
            const float aspect = static_cast<float>(selected->width) / static_cast<float>(selected->height);
            previewH = std::min(mostH, previewW / std::max(0.25f, aspect));
            previewW = previewH * aspect;
        }
        if (isActive && s.moviePreviewTexture) {
            ImGui::Image(static_cast<ImTextureID>(static_cast<intptr_t>(s.moviePreviewTexture)), {previewW, previewH});
        } else if (selected->preview) {
            drawPreviewPixels(*selected->preview, {previewW, previewH});
        } else {
            xh::note(t("gallery.thumb.none", "[ no thumbnail ]"));
        }

        char dur[48], sz[48];
        if (selected->durationSeconds > 0.) timeText(selected->durationSeconds, dur);
        else std::snprintf(dur, sizeof(dur), "-");
        sizeText(selected->bytes, sz);
        ImGui::Text("%s: %s", t("movies.date", "Date"), selected->date.empty() ? "-" : selected->date.c_str());
        ImGui::Text("%s: %s", t("gallery.detail.duration", "Duration"), dur);
        ImGui::Text("%s: %s", t("gallery.detail.size", "Size"), sz);
        ImGui::Text("%s: %s", t("movies.type", "Type"),
                    selected->isPngSequence ? t("movies.type.png_sequence", "PNG sequence")
                                            : t("movies.type.video", "Video"));
        if (selected->width && selected->height)
            ImGui::Text("%s: %ux%u", t("movies.resolution", "Resolution"), selected->width, selected->height);
        if (selected->isPngSequence)
            ImGui::Text("%s: %u", t("movies.frames", "Frames"), selected->frameCount);

        // The list may be longer than the page. A film was chosen: its picture and Play come up.
        const bool reveal = std::exchange(revealMovie_, false);
        if (reveal && selected->playable && ImGui::GetIO().NavVisible) ImGui::SetKeyboardFocusHere();
        if (selected->playable) {
            if (!isActive) {
                if (xh::primary(t("keys.play", "Play"))) {
                    api.submit({Action::openMovie, selected->id, 0, 1.0});
                }
            } else {
                if (xh::primary(s.moviePlaying ? t("keys.pause", "Pause") : t("keys.play", "Play")))
                    api.submit({Action::toggleMoviePlayback, selected->id});
                ImGui::SameLine();
                if (xh::button(t("keys.stop", "Stop")))
                    api.submit({Action::closeMovie, selected->id});
                if (selected->durationSeconds > 0.) {
                    double pos = std::clamp(std::isfinite(s.moviePlayheadSeconds) ? s.moviePlayheadSeconds : 0.,
                                            0., selected->durationSeconds);
                    double start = 0., end = selected->durationSeconds;
                    if (xh::SliderScalar(t("ui.playhead", "Playhead"), ImGuiDataType_Double,
                                            &pos, &start, &end, "%.3f s", ImGuiSliderFlags_AlwaysClamp))
                        api.submit({Action::seekMovie, selected->id, 0, pos});
                }
            }
        } else {
            ImGui::TextWrapped("%s", t("movies.preview_unavailable",
                "In-editor playback is unavailable for this file. Showing thumbnail and details only."));
            if (!selected->unplayableReason.empty())
                xh::note(selected->unplayableReason.c_str());
        }
        if (selected->playable && !isActive) beside(t("keys.delete", "Delete"));
        if (xh::danger(t("keys.delete", "Delete"))) deleteMovieCandidate_ = selected->id;
        if (reveal) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
    }

    const auto candidate = std::find_if(s.movies.begin(), s.movies.end(),
        [&](const FinishedMovie& item) { return item.id == deleteMovieCandidate_; });
    if (deleteMovieCandidate_ && candidate != s.movies.end()) {
        if (!ImGui::IsPopupOpen("##delete_movie")) ImGui::OpenPopup("##delete_movie");
        if (ImGui::BeginPopupModal("##delete_movie", nullptr, ImGuiWindowFlags_AlwaysAutoResize | xh::bare)) {
            ImGui::TextUnformatted(t("movies.delete_confirm", "Delete this finished export from disk?"));
            ImGui::TextUnformatted(candidate->name.c_str());
            const bool cancel = xh::button(t("help.cancel", "Cancel"));
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            const bool confirm = xh::danger(t("keys.delete", "Delete"));
            if (confirm) api.submit({Action::deleteMovie, deleteMovieCandidate_});
            if (confirm || cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                deleteMovieCandidate_ = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    } else deleteMovieCandidate_ = 0;
}

void EditorUi::directorPanel(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto& d = s.director;
    heading(t("director.title", "Director Staging"));

    if (observedDirectorSceneName_ != d.sceneName) {
        observedDirectorSceneName_ = d.sceneName;
        std::snprintf(directorSceneName_, sizeof(directorSceneName_), "%s", d.sceneName.c_str());
    }

    auto parseHex64 = [](const char* txt, std::uint64_t& out) -> bool {
        if (!txt || !*txt) return false;
        while (*txt == ' ' || *txt == '\t') ++txt;
        if (txt[0] == '0' && (txt[1] == 'x' || txt[1] == 'X')) txt += 2;
        if (!*txt) return false;
        std::uint64_t val = 0;
        for (const char* p = txt; *p; ++p) {
            if (*p == ' ' || *p == '\t') break;
            unsigned nib = 0;
            if (*p >= '0' && *p <= '9') nib = static_cast<unsigned>(*p - '0');
            else if (*p >= 'a' && *p <= 'f') nib = 10u + static_cast<unsigned>(*p - 'a');
            else if (*p >= 'A' && *p <= 'F') nib = 10u + static_cast<unsigned>(*p - 'A');
            else return false;
            val = (val << 4) | nib;
        }
        out = val;
        return val != 0;
    };

    // 1. Live staging status & transport bar
    if (d.actionRecording) {
        xh::say(xh::bad, "%s", t("director.mode_action", "ACTION - Recording Staged Scene"));
    } else if (d.rehearsing) {
        std::string count = std::to_string(d.puppetsReady) + " " + t("scene.ready", "ready");
        if (d.puppetsPending) count += ", " + std::to_string(d.puppetsPending) + " " + t("scene.loading", "loading");
        if (d.puppetsFailed) count += ", " + std::to_string(d.puppetsFailed) + " " + t("scene.failed", "failed");
        xh::say(xh::good, "%s (%s)", t("director.mode_rehearsing", "Rehearsing"), count.c_str());
    } else {
        xh::note(t("director.mode_draft", "Draft (not staged in world)"));
    }
    if (const auto notice = sayStatus(api, d.notice); !notice.empty()) xh::say(xh::warn, "%s", notice.c_str());

    ImGui::BeginDisabled(!d.hostSupportsStaging);
    if (!d.rehearsing) {
        if (xh::primary(t("director.rehearse", "Rehearse"))) api.submit({Action::directorRehearse});
    } else {
        if (xh::button(t("director.teardown", "Teardown"))) api.submit({Action::directorTeardown});
    }
    beside(d.actionRecording ? t("director.cut", "Cut (Stop Recording)") : t("director.action", "Action! (Record)"));
    if (!d.actionRecording) {
        ImGui::BeginDisabled(!s.canRecord && !d.rehearsing);
        if (xh::button(t("director.action", "Action! (Record)"))) api.submit({Action::directorAction});
        ImGui::EndDisabled();
    } else {
        if (xh::danger(t("director.cut", "Cut (Stop Recording)"))) api.submit({Action::directorCut});
    }
    beside(d.freecamActive ? t("scene.freecam_off", "Exit Free Camera") : t("scene.freecam_on", "Free Camera"));
    ImGui::BeginDisabled(!d.rehearsing);
    if (xh::button(d.freecamActive ? t("scene.freecam_off", "Exit Free Camera")
                                      : t("scene.freecam_on", "Free Camera"))) {
        api.submit({Action::toggleFreecam});
    }
    beside(t("edit.save_still", "Save still"));
    if (xh::button(t("edit.save_still", "Save still"))) {
        api.submit({Action::saveStill});
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    ImGui::Separator();

    // 2. Save / Load Director Scenes
    if (xh::CollapsingHeader(t("director.scenes", "Director Scenes"), ImGuiTreeNodeFlags_DefaultOpen)) {
        xh::InputText(t("director.scene_name", "Scene Name"), directorSceneName_, sizeof(directorSceneName_));
        if (xh::button(t("director.save_scene", "Save Scene"))) {
            Command cmd{Action::directorSaveScene};
            cmd.director.name = directorSceneName_;
            api.submit(cmd);
        }
        beside(t("director.new_scene", "New Scene"));
        if (xh::button(t("director.new_scene", "New Scene"))) {
            Command cmd{Action::directorNewScene};
            api.submit(cmd);
        }
        if (!d.savedScenes.empty()) {
            if (directorSelectedSaved_ < 0 || directorSelectedSaved_ >= static_cast<int>(d.savedScenes.size()))
                directorSelectedSaved_ = 0;
            const char* curSaved = d.savedScenes[static_cast<std::size_t>(directorSelectedSaved_)].c_str();
            if (xh::BeginCombo(t("director.saved_scenes", "Saved Scenes"), curSaved)) {
                for (int i = 0; i < static_cast<int>(d.savedScenes.size()); ++i) {
                    const bool sel = (i == directorSelectedSaved_);
                    if (ImGui::Selectable(d.savedScenes[static_cast<std::size_t>(i)].c_str(), sel))
                        directorSelectedSaved_ = i;
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (xh::button(t("director.load_scene", "Load Scene"))) {
                Command cmd{Action::directorLoadScene};
                cmd.director.name = d.savedScenes[static_cast<std::size_t>(directorSelectedSaved_)];
                api.submit(cmd);
            }
            ImGui::SameLine();
            if (confirmRemoval(9001, static_cast<Id>(directorSelectedSaved_ + 1),
                               t("director.delete_scene", "Delete Scene"),
                               t("director.delete_confirm", "Delete this saved Director scene?"), api)) {
                Command cmd{Action::directorDeleteScene};
                cmd.director.name = d.savedScenes[static_cast<std::size_t>(directorSelectedSaved_)];
                api.submit(cmd);
            }
        } else {
            xh::note(t("director.no_saved_scenes", "No saved Director scenes yet."));
        }
    }

    // 3. Cast Catalogue & Custom Model Validation
    if (xh::CollapsingHeader(t("director.cast", "Cast & Models"), ImGuiTreeNodeFlags_DefaultOpen)) {
        auto valBadge = [&](int v) -> const char* {
            switch (v) {
            case 1: return t("director.model_checking", "Checking");
            case 2: return t("director.model_valid", "Valid");
            case 3: return t("director.model_invalid", "Invalid");
            default: return t("director.model_observed", "Observed");
            }
        };
        if (!d.castCatalog.empty()) {
            if (directorSelectedCast_ < 0 || directorSelectedCast_ >= static_cast<int>(d.castCatalog.size()) ||
                d.castCatalog[static_cast<std::size_t>(directorSelectedCast_)].kind == 3)
                directorSelectedCast_ = 0;
            const auto& chosen = d.castCatalog[static_cast<std::size_t>(directorSelectedCast_)];
            char previewBuf[160];
            std::snprintf(previewBuf, sizeof(previewBuf), "%s [%s]", chosen.label.c_str(), valBadge(chosen.validation));
            if (xh::BeginCombo(t("director.cast_list", "Cast Model"), previewBuf)) {
                for (int i = 0; i < static_cast<int>(d.castCatalog.size()); ++i) {
                    const auto& item = d.castCatalog[static_cast<std::size_t>(i)];
                    if (item.kind == 3) continue;
                    char rowBuf[192];
                    std::snprintf(rowBuf, sizeof(rowBuf), "%s [%s] (%s)##cast_%d",
                        item.label.c_str(), valBadge(item.validation), item.source.c_str(), i);
                    if (ImGui::Selectable(rowBuf, i == directorSelectedCast_))
                        directorSelectedCast_ = i;
                }
                ImGui::EndCombo();
            }
            if (xh::button(t("director.add_actor", "Cast Actor"))) {
                Command cmd{Action::directorAddActor};
                cmd.director.kind = chosen.kind;
                cmd.director.modelHash = chosen.modelHash;
                cmd.director.clonePlayer = chosen.clonePlayer;
                cmd.director.outfitId = chosen.defaultOutfit;
                cmd.director.name = chosen.label;
                api.submit(cmd);
            }
            if (!chosen.clonePlayer && chosen.modelHash != 0) {
                beside(t("director.validate_model", "Validate Model"));
                ImGui::BeginDisabled(!d.hostSupportsStaging || d.validatingModel);
                if (xh::button(t("director.validate_model", "Validate Model"))) {
                    Command cmd{Action::directorValidateModel};
                    cmd.director.kind = chosen.kind;
                    cmd.director.modelHash = chosen.modelHash;
                    cmd.director.name = chosen.label;
                    api.submit(cmd);
                }
                ImGui::EndDisabled();
            }
        }
        if (xh::TreeNode(t("director.custom_model", "Add Custom Model Hash"))) {
            const char* kinds[] = {t("actor.kind.ped", "Person"), t("actor.kind.vehicle", "Car"),
                                   t("actor.kind.prop", "Prop")};
            xh::Combo(t("director.model_kind", "Kind"), &directorCustomKind_, kinds, 3);
            xh::InputText(t("director.model_hash", "Model Hash (Hex)"),
                             directorCustomModel_, sizeof(directorCustomModel_));
            xh::InputText(t("director.model_label", "Label"),
                             directorCustomLabel_, sizeof(directorCustomLabel_));
            std::uint64_t parsedHash = 0;
            const bool hashOk = parseHex64(directorCustomModel_, parsedHash);
            ImGui::BeginDisabled(!hashOk);
            if (xh::button(t("director.add_custom", "Add to Cast List"))) {
                Command cmd{Action::directorAddCustomModel};
                cmd.director.kind = static_cast<std::uint32_t>(std::clamp(directorCustomKind_, 0, 2) + 1);
                cmd.director.modelHash = parsedHash;
                cmd.director.name = directorCustomLabel_;
                api.submit(cmd);
            }
            beside(t("director.validate_custom", "Add & Validate"));
            ImGui::BeginDisabled(!d.hostSupportsStaging || d.validatingModel);
            if (xh::button(t("director.validate_custom", "Add & Validate"))) {
                Command cmd{Action::directorValidateModel};
                cmd.director.kind = static_cast<std::uint32_t>(std::clamp(directorCustomKind_, 0, 2) + 1);
                cmd.director.modelHash = parsedHash;
                cmd.director.name = directorCustomLabel_;
                api.submit(cmd);
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            ImGui::TreePop();
        }
    }

    directorPropShelf(s, api);

    // 4. Staged Actors & Inspector
    if (xh::CollapsingHeader(t("director.actors", "Staged Actors"), ImGuiTreeNodeFlags_DefaultOpen)) {
        if (d.actors.empty()) {
            xh::note(t("director.no_actors", "No actors staged. Cast an actor above to begin."));
        } else {
            const DirectorActorView* selActor = nullptr;
            for (const auto& a : d.actors) {
                pushStableId(a.id);
                const bool selected = (a.id == d.selectedActor);
                if (selected) selActor = &a;
                std::string state = !d.rehearsing ? "" : a.puppetStatus == 1 ? t("scene.ready", "ready")
                    : a.puppetStatus < 0 ? t("scene.failed", "failed") : t("scene.loading", "loading");
                if (const char* does = a.hasAnim ? t("director.anim_title", "Animation") : a.hasPose ? t("director.current_pose", "Pose") : nullptr)
                    state = state.empty() ? does : std::string(does) + ", " + state;
                const auto labelBuf = std::to_string(&a - d.actors.data() + 1) + "   " + a.name;
                if (xh::row("##dir_actor", selected, labelBuf.c_str(), state.c_str())) {
                    Command cmd{Action::directorSelectActor};
                    cmd.actor = a.id;
                    api.submit(cmd);
                }
                ImGui::PopID();
            }
            if (!selActor) selActor = &d.actors.front();

            ImGui::Separator();
            if (observedDirectorActor_ != selActor->id) {
                observedDirectorActor_ = selActor->id;
                std::snprintf(directorActorName_, sizeof(directorActorName_), "%s", selActor->name.c_str());
            }

            auto submitUpdate = [&](const DirectorActorView& edited, bool applyApp = false) {
                Command cmd{Action::directorUpdateActor};
                cmd.actor = edited.id;
                cmd.director.name = edited.name;
                cmd.director.kind = edited.kind;
                cmd.director.modelHash = edited.modelHash;
                cmd.director.clonePlayer = edited.clonePlayer;
                cmd.director.visible = edited.visible;
                cmd.director.position = edited.position;
                cmd.director.headingDegrees = edited.headingDegrees;
                cmd.director.pitchDegrees = edited.pitchDegrees;
                cmd.director.rollDegrees = edited.rollDegrees;
                cmd.director.outfitId = edited.outfitId;
                cmd.director.primaryColor = edited.primaryColor;
                cmd.director.secondaryColor = edited.secondaryColor;
                cmd.director.dirtLevel = edited.dirtLevel;
                cmd.director.applyAppearance = applyApp;
                cmd.director.parentActorId = edited.parentActorId;
                cmd.director.seatOrSlot = edited.seatOrSlot;
                cmd.director.attachOffset = edited.attachOffset;
                cmd.director.attachDegrees = edited.attachDegrees;
                api.submit(cmd);
            };

            DirectorActorView edit = *selActor;
            bool changed = false;
            bool appChanged = false;
            if (xh::InputText(t("director.actor_name", "Actor Name"),
                                 directorActorName_, sizeof(directorActorName_),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
                edit.name = directorActorName_;
                changed = true;
            }
            changed |= xh::Checkbox(t("director.visible", "Visible"), &edit.visible);

            // Placement via free camera & direct XYZ / Heading
            xh::SliderFloat(t("director.place_distance", "Place Distance (m)"),
                               &directorPlaceDistance_, 1.0f, 25.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
            xh::Checkbox(t("director.face_camera", "Face Camera on Place"), &directorFaceCamera_);
            if (xh::button(t("director.place_at_camera", "Place at Free Camera"))) {
                Command cmd{Action::directorPlaceActorAtCamera};
                cmd.actor = edit.id;
                cmd.value = directorPlaceDistance_;
                cmd.director.flag = directorFaceCamera_;
                cmd.director.onGround = directorPropOnGround_;
                api.submit(cmd);
            }
            changed |= xh::DragFloat3(t("director.position", "Position"), edit.position.data(), 0.1f, -16000.f, 16000.f, "%.2f");
            changed |= xh::SliderFloat(t("director.heading", "Heading"), &edit.headingDegrees, -180.f, 180.f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
            if (xh::button("N (0)")) { edit.headingDegrees = 0.f; changed = true; }
            ImGui::SameLine();
            if (xh::button("W (+90)")) { edit.headingDegrees = 90.f; changed = true; }
            ImGui::SameLine();
            if (xh::button("S (180)")) { edit.headingDegrees = 180.f; changed = true; }
            ImGui::SameLine();
            if (xh::button("E (-90)")) { edit.headingDegrees = -90.f; changed = true; }

            if (edit.kind == 3) changed |= directorPropInspector(s, api, edit);

            // Appearance (ped outfit or vehicle paint/dirt)
            if (edit.kind == 1) {
                const std::uint32_t step = 1;
                if (xh::InputScalar(t("director.outfit", "Ped Outfit ID"), ImGuiDataType_U32, &edit.outfitId, &step))
                    changed = appChanged = true;
            } else if (edit.kind == 2) {
                int pri = edit.primaryColor;
                int sec = edit.secondaryColor;
                if (xh::SliderInt(t("director.veh_primary", "Primary Paint"), &pri, 0, 255)) {
                    edit.primaryColor = static_cast<std::uint8_t>(pri);
                    changed = appChanged = true;
                }
                if (xh::SliderInt(t("director.veh_secondary", "Secondary Paint"), &sec, 0, 255)) {
                    edit.secondaryColor = static_cast<std::uint8_t>(sec);
                    changed = appChanged = true;
                }
                if (xh::SliderFloat(t("director.veh_dirt", "Dirt Level"), &edit.dirtLevel, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
                    changed = appChanged = true;
                }
            }

            // Pose from recorded clip frame (peds)
            if (edit.kind == 1) {
                if (edit.hasPose) {
                    ImGui::Text("%s: %s", t("director.current_pose", "Pose"), edit.poseLabel.c_str());
                } else {
                    xh::note(t("director.pose_none", "Pose: Default / Neutral"));
                }
                if (!s.sceneActors.empty()) {
                    if (directorPoseClipActor_ < 0 || directorPoseClipActor_ >= static_cast<int>(s.sceneActors.size()))
                        directorPoseClipActor_ = 0;
                    const auto& clipActor = s.sceneActors[static_cast<std::size_t>(directorPoseClipActor_)];
                    if (xh::BeginCombo(t("director.pose_source", "Clip Actor"), clipActor.name.c_str())) {
                        for (int i = 0; i < static_cast<int>(s.sceneActors.size()); ++i) {
                            if (ImGui::Selectable(s.sceneActors[static_cast<std::size_t>(i)].name.c_str(),
                                                  i == directorPoseClipActor_))
                                directorPoseClipActor_ = i;
                        }
                        ImGui::EndCombo();
                    }
                }
                ImGui::BeginDisabled(!s.clipHasSceneTrack);
                if (xh::button(t("director.capture_pose", "Pose from Clip Frame"))) {
                    Command cmd{Action::directorCaptureActorPose};
                    cmd.actor = edit.id;
                    cmd.value = s.playheadSeconds;
                    if (!s.sceneActors.empty() && directorPoseClipActor_ < static_cast<int>(s.sceneActors.size()))
                        cmd.director.sourceClipActorId = s.sceneActors[static_cast<std::size_t>(directorPoseClipActor_)].id;
                    api.submit(cmd);
                }
                ImGui::EndDisabled();
                if (edit.hasPose) {
                    beside(t("director.clear_pose", "Clear Pose"));
                    if (xh::button(t("director.clear_pose", "Clear Pose"))) {
                        Command cmd{Action::directorClearActorPose};
                        cmd.actor = edit.id;
                        api.submit(cmd);
                    }
                }
            }

            // The game's own animations (people)
            if (edit.kind == 1) directorAnimPanel(*selActor, d, api);

            if (changed) submitUpdate(edit, appChanged);

            if (xh::button(t("director.remove_actor", "Remove Actor"))) {
                Command cmd{Action::directorRemoveActor};
                cmd.actor = edit.id;
                api.submit(cmd);
            }
        }
    }

    // 5. Weather, Time of Day & World Theatre
    if (xh::CollapsingHeader(t("director.world", "Weather & Time of Day"), ImGuiTreeNodeFlags_DefaultOpen)) {
        // Time of day
        bool timeEn = d.timeOverride;
        int hour = d.timeHour;
        int minute = d.timeMinute;
        bool timeChanged = xh::Checkbox(t("director.time_override", "Override Time of Day"), &timeEn);
        ImGui::BeginDisabled(!timeEn);
        timeChanged |= xh::SliderInt(t("director.time_hour", "Hour"), &hour, 0, 23, "%02d");
        timeChanged |= xh::SliderInt(t("director.time_minute", "Minute"), &minute, 0, 59, "%02d");
        if (xh::button(t("director.time_dawn", "Dawn (06:00)"))) { hour = 6; minute = 0; timeChanged = true; }
        beside(t("director.time_noon", "Noon (12:00)"));
        if (xh::button(t("director.time_noon", "Noon (12:00)"))) { hour = 12; minute = 0; timeChanged = true; }
        beside(t("director.time_sunset", "Sunset (18:30)"));
        if (xh::button(t("director.time_sunset", "Sunset (18:30)"))) { hour = 18; minute = 30; timeChanged = true; }
        beside(t("director.time_night", "Night (23:00)"));
        if (xh::button(t("director.time_night", "Night (23:00)"))) { hour = 23; minute = 0; timeChanged = true; }
        ImGui::EndDisabled();
        if (timeChanged) {
            Command cmd{Action::directorSetTime};
            cmd.director.flag = timeEn;
            cmd.director.timeHour = hour;
            cmd.director.timeMinute = minute;
            api.submit(cmd);
        }

        ImGui::Separator();

        // Weather
        bool weatherEn = d.weatherOverride;
        std::uint32_t wFrom = d.weatherFrom;
        std::uint32_t wTo = d.weatherTo;
        float wBlend = d.weatherBlend;
        bool weatherChanged = xh::Checkbox(t("director.weather_override", "Override Weather"), &weatherEn);
        ImGui::BeginDisabled(!weatherEn);
        auto weatherCombo = [&](const char* label, std::uint32_t& target) -> bool {
            char curBuf[64];
            const char* preview = t("common.none", "None");
            if (target != 0) {
                std::snprintf(curBuf, sizeof(curBuf), "0x%08X", target);
                preview = curBuf;
                for (const auto& opt : d.weatherCatalog) {
                    if (opt.hash == target) { preview = opt.label.c_str(); break; }
                }
            }
            bool mod = false;
            if (xh::BeginCombo(label, preview)) {
                if (ImGui::Selectable(t("common.none", "None"), target == 0)) { target = 0; mod = true; }
                for (const auto& opt : d.weatherCatalog) {
                    if (ImGui::Selectable(opt.label.c_str(), target == opt.hash)) { target = opt.hash; mod = true; }
                }
                ImGui::EndCombo();
            }
            return mod;
        };
        weatherChanged |= weatherCombo(t("director.weather_from", "Weather From"), wFrom);
        weatherChanged |= weatherCombo(t("director.weather_to", "Weather To"), wTo);
        weatherChanged |= xh::SliderFloat(t("director.weather_blend", "Weather Blend"), &wBlend, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        xh::InputText(t("director.weather_custom", "Custom Weather Hash (Hex)"),
                         directorCustomWeather_, sizeof(directorCustomWeather_));
        std::uint64_t parsedW = 0;
        const bool wOk = parseHex64(directorCustomWeather_, parsedW) && parsedW <= 0xFFFFFFFFull;
        ImGui::BeginDisabled(!wOk);
        if (xh::button(t("director.apply_weather_hash", "Apply Hash"))) {
            wFrom = static_cast<std::uint32_t>(parsedW);
            weatherChanged = true;
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (weatherChanged) {
            Command cmd{Action::directorSetWeather};
            cmd.director.flag = weatherEn;
            cmd.director.weatherFrom = wFrom;
            cmd.director.weatherTo = wTo;
            cmd.director.weatherBlend = wBlend;
            api.submit(cmd);
        }

        ImGui::Separator();

        // Theatre isolation options
        bool pauseScripts = d.pauseScripts;
        bool suppressSpawns = d.suppressSpawns;
        bool freezeAmbient = d.freezeAmbient;
        bool hidePlayer = d.hidePlayer;
        bool theatreChanged = false;
        ImGui::BeginDisabled(d.rehearsing || !d.hostSupportsTheatre);
        theatreChanged |= xh::Checkbox(t("director.theatre_pause_scripts", "Pause game scripts"), &pauseScripts);
        theatreChanged |= xh::Checkbox(t("director.theatre_suppress_spawns", "Suppress ambient spawns"), &suppressSpawns);
        theatreChanged |= xh::Checkbox(t("director.theatre_freeze_ambient", "Freeze ambient actors"), &freezeAmbient);
        theatreChanged |= xh::Checkbox(t("director.theatre_hide_player", "Hide live player"), &hidePlayer);
        ImGui::EndDisabled();
        if (d.rehearsing)
            xh::note(t("director.theatre_locked", "Teardown rehearsal to change isolation options."));
        if (theatreChanged) {
            Command cmd{Action::directorSetTheatre};
            cmd.director.pauseScripts = pauseScripts;
            cmd.director.suppressSpawns = suppressSpawns;
            cmd.director.freezeAmbient = freezeAmbient;
            cmd.director.hidePlayer = hidePlayer;
            api.submit(cmd);
        }
    }
}
}
