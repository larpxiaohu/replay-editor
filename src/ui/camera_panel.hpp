// SPDX-License-Identifier: GPL-3.0-only
// Ready-made camera moves, the settings of a film key and the path drawn over the picture.
// Included by editor_ui.cpp only (it uses that file's small helpers).
#pragma once
#include "replay_editor/film_moves.hpp"

namespace replay_editor::ui {
namespace {
bool filmJoined(const std::vector<Marker>& markers, std::size_t i) {
    return markers[i].blend == Blend::film && i+1 < markers.size() && markers[i+1].seconds > markers[i].seconds;
}
// First and last key of the move that marker `i` belongs to.
std::pair<std::size_t, std::size_t> filmRun(const std::vector<Marker>& markers, std::size_t i) {
    std::size_t first = i, last = i;
    while (first && filmJoined(markers, first-1)) --first;
    while (filmJoined(markers, last)) ++last;
    return {first, last};
}
void tip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_NoSharedDelay)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize()*24);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
struct MoveText { film::Move move; const char *key, *label, *helpKey, *help; };
constexpr MoveText moveTexts[] = {
    {film::Move::orbit, "film.move.orbit", "Orbit", "film.move.orbit.help", "Once around, always the same distance."},
    {film::Move::flyBy, "film.move.fly_by", "Drone fly-by", "film.move.fly_by.help", "Comes from far ahead, sweeps past low and close, climbs away behind."},
    {film::Move::craneUp, "film.move.crane_up", "Crane up", "film.move.crane_up.help", "Rises from the ground to a high view."},
    {film::Move::chase, "film.move.chase", "Chase", "film.move.chase.help", "Follows low behind and looks a little ahead of the movement."},
    {film::Move::side, "film.move.side", "Alongside", "film.move.side.help", "Drives along at the side and slowly overtakes."},
    {film::Move::bumper, "film.move.bumper", "Bumper", "film.move.bumper.help", "Bolted to the front of the car. On a person: their eyes."},
    {film::Move::shoulder, "film.move.shoulder", "Over the shoulder", "film.move.shoulder.help", "Close behind the shoulder, looks where they look."},
    {film::Move::whipPan, "film.move.whip_pan", "Whip pan", "film.move.whip_pan.help", "Looks away, then snaps round to them."},
    {film::Move::dollyZoom, "film.move.dolly_zoom", "Dolly zoom", "film.move.dolly_zoom.help", "Moves in while the lens opens: they stay the same size, the world behind them stretches."},
    {film::Move::pushIn, "film.move.push_in", "Push in", "film.move.push_in.help", "Moves slowly towards them."},
    {film::Move::handheld, "film.move.handheld", "Hand-held", "film.move.handheld.help", "Somebody with a camera, a little late and never quite still."},
};
static_assert(IM_ARRAYSIZE(moveTexts) == film::moveCount);
}

// Two clicks: whom to film, and the move.
void EditorUi::cameraMoves(const Clip& clip, const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    if (!xh::CollapsingHeader(t("film.moves", "Camera moves"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    ImGui::PushID("camera_moves");
    const SceneActor* actor = nullptr;
    for (const auto& a : s.sceneActors) if (a.id == s.selectedActor) actor = &a;
    if (!actor) for (const auto& a : s.sceneActors) if (a.isPlayer) { actor = &a; break; }
    if (!actor && !s.sceneActors.empty()) actor = &s.sceneActors.front();
    const auto label = [&](const SceneActor& a, char (&out)[96]) {
        const char* kind = a.isPlayer ? t("actor.kind.player", "Player") : a.kind == 1 ? t("actor.kind.ped", "Person")
            : a.kind == 2 ? t("actor.kind.vehicle", "Car") : t("actor.kind.prop", "Prop");
        float away = -1;
        if (a.position && s.recordedCamera) {
            const auto& c = s.recordedCamera->position;
            away = float(std::hypot((*a.position)[0]-c.x, (*a.position)[1]-c.y, (*a.position)[2]-c.z));
        }
        int which = 0, all = 0; // counted as in the list of the people and cars
        for (const auto& other : s.sceneActors) {
            if (!other.isPlayer && other.kind == a.kind) ++all;
            if (other.id == a.id) which = all;
        }
        char number[16] = "";
        if (!a.isPlayer && all > 1) std::snprintf(number, sizeof(number), " %d", which);
        if (a.isPlayer || away < 0) std::snprintf(out, sizeof(out), "%s%s", kind, number);
        else std::snprintf(out, sizeof(out), "%s%s  (%.0f m)", kind, number, away);
    };
    if (actor) {
        char text[96];
        label(*actor, text);
        if (xh::BeginCombo(t("film.whom", "Whom to film"), text)) {
            // Those in the picture now, the nearest first.
            std::vector<const SceneActor*> order;
            for (const auto& a : s.sceneActors) if (a.kind != 3) order.push_back(&a);
            const auto rank = [&](const SceneActor* a) {
                if (a->isPlayer) return -1.;
                if (!a->position || !s.recordedCamera) return 1e9;
                const auto& c = s.recordedCamera->position;
                return std::hypot((*a->position)[0]-c.x, (*a->position)[1]-c.y, (*a->position)[2]-c.z);
            };
            std::stable_sort(order.begin(), order.end(), [&](auto* a, auto* b) { return rank(a) < rank(b); });
            for (const auto* a : order) {
                label(*a, text);
                pushStableId(a->id);
                if (ImGui::Selectable(text, a == actor)) {
                    Command pick{Action::selectActor, clip.id, 0, 0., {}, s.activeProject, s.activeSegment};
                    pick.actor = a->id;
                    api.submit(pick);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextWrapped("%s", t("film.no_subject", "Nobody was recorded here: the move goes round the place in front of the game camera."));
    }
    xh::SliderFloat(t("film.length", "Length"), &moveSeconds_, .5f, 20.f, "%.1f s", ImGuiSliderFlags_AlwaysClamp);
    // In double: rounded up to a float the last key would lie a hair behind the clip and be refused.
    const double end = s.trimEndSeconds > 0 ? std::min(s.trimEndSeconds, clip.durationSeconds) : clip.durationSeconds;
    const double begin = std::clamp(s.trimStartSeconds, 0., std::max(0., end));
    const float width = ImGui::GetContentRegionAvail().x;
    const int columns = std::max(2, int(width/std::max(1.f, ImGui::GetFontSize()*9)));
    if (ImGui::BeginTable("##moves", columns, ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& entry : moveTexts) {
            ImGui::TableNextColumn();
            if (xh::button(t(entry.key, entry.label), {-1, 0})) {
                film::Subject subject;
                if (actor) {
                    subject.target = {actor->id, 0};
                    subject.vehicle = actor->kind == 2;
                    subject.heading = actor->rotation.z;
                } else if (s.recordedCamera) {
                    // About where the player is when the game camera follows from behind.
                    const auto f = replay::freecam::Forward(replay::freecam::FromRotation(s.recordedCamera->rotation));
                    const auto& c = s.recordedCamera->position;
                    subject.position = {c.x + 4*f.x, c.y + 4*f.y, c.z + 4*f.z};
                    subject.heading = s.recordedCamera->rotation.z;
                }
                film::Options options;
                if (moveDistance_ > 0) options.distance = moveDistance_;
                if (moveHeight_ > 0) options.height = moveHeight_;
                // Near the end of the clip the move starts early enough to fit.
                const double length = std::min<double>(moveSeconds_, end - begin);
                const double start = std::clamp(s.playheadSeconds, begin, std::max(begin, end - length));
                if (length > .05) {
                    Command place{Action::setMarkers, clip.id, 0, start, {}, s.activeProject, s.activeSegment};
                    place.markers = film::place(s.markers, film::make(entry.move, subject, start, std::min(end, start+length), options));
                    api.submit(place);
                    api.submit({Action::seek, clip.id, 0, start, {}, s.activeProject, s.activeSegment});
                }
            }
            tip(t(entry.helpKey, entry.help));
        }
        ImGui::EndTable();
    }
    if (xh::TreeNode(t("film.adjust", "Distance and height"))) {
        if (moveDistance_ <= 0) moveDistance_ = 1;
        if (moveHeight_ <= 0) moveHeight_ = 1;
        xh::SliderFloat(t("film.distance", "Distance"), &moveDistance_, .3f, 4.f, "x %.2f", ImGuiSliderFlags_AlwaysClamp);
        xh::SliderFloat(t("film.height", "Height"), &moveHeight_, .3f, 4.f, "x %.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::TreePop();
    }
    bool shown = s.showCameraPath;
    if (xh::Checkbox(t("film.show_path", "Draw the camera's path"), &shown))
        api.submit({Action::toggleCameraPath, clip.id, 0, shown ? 1. : -1.});
    tip(t("film.show_path.help", "The line and its keys, seen from the free camera. Never part of a film."));
    ImGui::PopID();
}

// Everything a film key can do. True when the marker changed.
bool EditorUi::filmInspector(Marker& marker, const Clip& clip, const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto here = std::find_if(s.markers.begin(), s.markers.end(), [&](const Marker& m) { return m.id == marker.id; });
    if (here == s.markers.end()) return false;
    const std::size_t index = std::size_t(here - s.markers.begin());
    const auto run = filmRun(s.markers, index);
    const std::size_t first = run.first, last = run.second;
    if (first == last && marker.blend != Blend::film && !marker.film) return false;
    ImGui::PushID("film_key");
    xh::separator_text(t("film.key", "Film key"));
    auto key = marker.film.value_or(FilmKey{});
    bool changed = false;

    // The whole move. Any key can carry these, so switching off clears them all.
    const auto whole = [&](const char* text, const char* help, bool FilmKey::*option) {
        bool on = false;
        for (std::size_t i = first; i <= last; ++i) on |= s.markers[i].film && (*s.markers[i].film).*option;
        if (xh::Checkbox(text, &on)) {
            Command all{Action::setMarkers, clip.id, 0, 0, {}, s.activeProject, s.activeSegment};
            all.markers = s.markers;
            for (std::size_t i = first; i <= last; ++i) {
                auto f = all.markers[i].film.value_or(FilmKey{});
                f.*option = on;
                all.markers[i].film = f;
            }
            api.submit(all);
        }
        tip(help);
    };
    if (last > first) {
        ImGui::TextDisabled("%s", t("film.whole_move", "The whole move"));
        whole(t("film.even_speed", "Even speed"),
              t("film.even_speed.help", "The camera travels at one speed from start to end. It passes the keys between when it gets there."),
              &FilmKey::constantSpeed);
        whole(t("film.real_time", "Camera ignores slow motion"),
              t("film.real_time.help", "The world slows down, the camera keeps its pace."), &FilmKey::realTime);
        whole(t("film.dolly_zoom", "Hold the subject's size (dolly zoom)"),
              t("film.dolly_zoom.help", "The lens makes up for the distance. Every key needs somebody to look at or ride on."), &FilmKey::dollyZoom);
        ImGui::TextDisabled("%s", t("film.this_key", "This key"));
    }
    bool automatic = key.slow < 0;
    if (xh::Checkbox(t("film.auto_ease", "Automatic pace"), &automatic)) {
        key.slow = automatic ? -1.f : (index == first || index == last) ? 1.f : 0.f;
        changed = true;
    }
    tip(t("film.auto_ease.help", "Flows through the keys between, starts and stops softly at both ends."));
    if (!automatic) {
        float percent = key.slow*100;
        if (xh::SliderFloat(t("film.slow", "Slow down here"), &percent, 0, 100, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            key.slow = percent/100;
            changed = true;
        }
        tip(t("film.slow.help", "0: pass without slowing down. 100: come to a stop."));
    }
    changed |= xh::Checkbox(t("film.ramp", "Replay speed slides to the next key"), &key.rampSpeed);
    tip(t("film.ramp.help", "Off: the replay speed steps at the next key."));

    const char* handleNames[] = {t("film.handles.auto", "Automatic"), t("film.handles.aligned", "Smooth handles"),
                                 t("film.handles.broken", "Corner")};
    int handles = static_cast<int>(key.handles);
    if (marker.camera != Camera::recorded &&
        xh::Segmented(t("film.handles", "Curve"), &handles, handleNames, IM_ARRAYSIZE(handleNames))) {
        const bool fresh = key.handles == HandleMode::automatic;
        key.handles = static_cast<HandleMode>(handles);
        const auto empty = [](const float (&v)[3]) { return v[0] == 0 && v[1] == 0 && v[2] == 0; };
        // Begin with handles that point along the path, a third of the way to the neighbours.
        if (fresh && empty(key.handleIn) && empty(key.handleOut)) {
            const auto space = [&](std::size_t i) { return s.markers[i].attach.entity == marker.attach.entity; };
            const Marker* before = index > first && space(index-1) ? &s.markers[index-1] : nullptr;
            const Marker* after = index < last && space(index+1) ? &s.markers[index+1] : nullptr;
            for (int i = 0; i < 3; ++i) {
                const float from = before ? before->position[i] : marker.position[i];
                const float to = after ? after->position[i] : marker.position[i];
                key.handleOut[i] = (to-from)/6;
                key.handleIn[i] = -key.handleOut[i];
            }
        }
        changed = true;
    }
    if (key.handles != HandleMode::automatic) {
        if (xh::DragFloat3(t("film.handle_out", "Handle out"), key.handleOut, .02f, -200, 200, "%.2f m")) {
            changed = true;
            if (key.handles == HandleMode::aligned) {
                // The other handle keeps its length and stays in line.
                const float in = std::hypot(key.handleIn[0], key.handleIn[1], key.handleIn[2]);
                const float out = std::hypot(key.handleOut[0], key.handleOut[1], key.handleOut[2]);
                if (out > 1e-4f) for (int i = 0; i < 3; ++i) key.handleIn[i] = -key.handleOut[i]*in/out;
            }
        }
        if (xh::DragFloat3(t("film.handle_in", "Handle in"), key.handleIn, .02f, -200, 200, "%.2f m")) {
            changed = true;
            if (key.handles == HandleMode::aligned) {
                const float in = std::hypot(key.handleIn[0], key.handleIn[1], key.handleIn[2]);
                const float out = std::hypot(key.handleOut[0], key.handleOut[1], key.handleOut[2]);
                if (in > 1e-4f) for (int i = 0; i < 3; ++i) key.handleOut[i] = -key.handleIn[i]*out/in;
            }
        }
    }
    const auto seconds = [&](const char* text, float& value, float high) {
        if (xh::SliderFloat(text, &value, 0, high, "%.2f s", ImGuiSliderFlags_AlwaysClamp)) changed = true;
    };
    const bool preset = marker.camera >= Camera::front && marker.camera <= Camera::top;
    if (preset || (marker.attach.entity && marker.camera != Camera::recorded)) {
        const char* turns[] = {t("film.turn.full", "Every movement"), t("film.turn.heading", "Direction only"),
                               t("film.turn.none", "Does not turn")};
        int turn = static_cast<int>(key.turn);
        if (xh::Segmented(t("film.turn", "Turns with the subject"), &turn, turns, IM_ARRAYSIZE(turns))) {
            key.turn = static_cast<FollowTurn>(turn);
            changed = true;
        }
        seconds(t("film.follow_smooth", "Smooth ride"), key.followSmooth, 2);
        tip(t("film.follow_smooth.help", "Evens out bumps and jolts without falling behind."));
    }
    if (preset || (marker.lookAt.entity && marker.camera != Camera::recorded)) {
        seconds(t("film.aim_lead", "Look ahead"), key.aimLead, 2);
        tip(t("film.aim_lead.help", "Looks at where the subject will be."));
        seconds(t("film.aim_lag", "Look late"), key.aimLag, 1);
        tip(t("film.aim_lag.help", "The view follows with a delay, like a person turning the camera."));
        if (xh::SliderFloat(t("film.aim_height", "Look higher"), &key.aimHeight, -2, 3, "%.2f m", ImGuiSliderFlags_AlwaysClamp))
            changed = true;
    }
    if (marker.focusMeters <= 0)
        changed |= targetBinding(key.focusOn, t("film.focus_on", "Keep in focus"), t("marker.look_at_bone", "Look At Bone"), s, api);
    if (marker.lookAt.entity || marker.attach.entity || key.focusOn.entity) {
        changed |= xh::Checkbox(t("film.keep_clear", "Keep clear"), &key.keepClear);
        tip(t("film.keep_clear.help", "Moves closer before a person or a car gets between, and never goes under the ground at the subject's feet. Walls are not known."));
    }
    ImGui::PopID();
    if (changed) marker.film = key;
    return changed;
}

// Drawn over the picture while the free camera flies. The frame never reaches a film.
void EditorUi::drawCameraPath(Services& api) {
    const auto* path = api.cameraPath();
    if (!path || path->points.empty()) return;
    const auto* screen = ImGui::GetMainViewport();
    const auto& v = path->view;
    if (!camera::valid(v) || screen->Size.y <= 0) return;
    auto* draw = ImGui::GetBackgroundDrawList();
    using P = std::array<double, 3>;
    const double focal = screen->Size.y/2/std::tan(v.vertical_fov_degrees/2/57.29577951308232);
    constexpr double nearest = .05;
    const auto local = [&](const P& p) -> P {
        const P d{p[0]-v.position[0], p[1]-v.position[1], p[2]-v.position[2]};
        const auto along = [&](const camera::Vec3& a) { return d[0]*a[0] + d[1]*a[1] + d[2]*a[2]; };
        return {along(v.right), along(v.up), -along(v.back)};
    };
    const auto place = [&](const P& p) -> ImVec2 {
        return {screen->Pos.x + screen->Size.x/2 + float(focal*p[0]/p[2]),
                screen->Pos.y + screen->Size.y/2 - float(focal*p[1]/p[2])};
    };
    const auto line = [&](P a, P b, ImU32 color, float width) {
        if (a[2] < nearest && b[2] < nearest) return;
        for (int end = 0; end < 2; ++end) {
            P& behind = end ? b : a;
            const P& front = end ? a : b;
            if (behind[2] >= nearest) continue;
            const double f = (nearest-behind[2])/(front[2]-behind[2]);
            for (int i = 0; i < 3; ++i) behind[i] += f*(front[i]-behind[i]);
        }
        const auto p = place(a), q = place(b);
        // Far outside: the driver would get coordinates in the millions.
        const auto outside = [&](ImVec2 o) { return std::abs(o.x - screen->Pos.x) > 40000 || std::abs(o.y - screen->Pos.y) > 40000; };
        if (!outside(p) && !outside(q)) draw->AddLine(p, q, color, width);
    };
    const auto offset = [](const P& a, double s, const P& d) -> P { return {a[0]+s*d[0], a[1]+s*d[1], a[2]+s*d[2]}; };
    const float unit = std::max(1.f, screen->Size.y/1080);
    constexpr ImU32 shadow = IM_COL32(0, 0, 0, 140), done = xh::fade(xh::amber, 130);
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 1; i < path->points.size(); ++i) {
            const auto &a = path->points[i-1], &b = path->points[i];
            if (b.cut) continue;
            line(local(a.position), local(b.position), !pass ? shadow : b.seconds <= path->playheadSeconds ? done : gold,
                 (pass ? 2.f : 4.f)*unit);
        }
    }
    // A short stroke every half second along the view: close together means slow.
    double next = -1e9;
    for (const auto& p : path->points) {
        if (p.seconds < next) continue;
        next = p.seconds + .5;
        line(local(p.position), local(offset(p.position, .35, p.forward)), xh::fade(xh::text, 150), unit);
    }
    for (std::size_t i = 0; i < path->keys.size(); ++i) {
        const auto p = local(path->keys[i].position);
        if (p[2] < nearest) continue;
        const auto at = place(p);
        const float size = unit*float(std::clamp(9 - p[2]/12, 4., 9.));
        const ImVec2 diamond[] = {{at.x, at.y-size}, {at.x+size, at.y}, {at.x, at.y+size}, {at.x-size, at.y}};
        draw->AddConvexPolyFilled(diamond, 4, gold);
        draw->AddPolyline(diamond, 4, shadow, ImDrawFlags_Closed, unit);
        char number[12];
        std::snprintf(number, sizeof(number), "%zu", i+1);
        draw->AddText({at.x+size+2, at.y-size}, paper, number);
    }
    // Where the camera is at the playhead, as a small camera.
    const CameraPath::Point* now = nullptr;
    for (const auto& p : path->points) if (p.seconds <= path->playheadSeconds + 1e-6) now = &p;
    if (!now) now = &path->points.front();
    const P f = now->forward;
    const double flat = std::hypot(f[0], f[1]);
    const P r = flat > 1e-6 ? P{f[1]/flat, -f[0]/flat, 0} : P{1, 0, 0};
    const P u{r[1]*f[2]-r[2]*f[1], r[2]*f[0]-r[0]*f[2], r[0]*f[1]-r[1]*f[0]};
    P corner[4];
    for (int i = 0; i < 4; ++i) {
        corner[i] = offset(now->position, .5, f);
        corner[i] = offset(corner[i], i == 0 || i == 3 ? -.28 : .28, r);
        corner[i] = offset(corner[i], i < 2 ? .16 : -.16, u);
    }
    for (int i = 0; i < 4; ++i) {
        line(local(now->position), local(corner[i]), paper, 1.5f*unit);
        line(local(corner[i]), local(corner[(i+1)%4]), paper, 1.5f*unit);
    }
}
}
