// SPDX-License-Identifier: GPL-3.0-only
// The project page: several clips as one film, on a time line with its music and the beat.
// Included by editor_ui.cpp, whose small drawing helpers it uses.
#pragma once

namespace replay_editor::ui {
namespace {
constexpr ImU32 dim = xh::quiet;

std::string leaf_of(const std::string& path) {
    const auto cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}
// 1:02.50
void film_time(double seconds, char (&out)[48]) {
    const long long hundredths = std::llround(std::max(0., std::isfinite(seconds) ? seconds : 0.) * 100);
    std::snprintf(out, sizeof(out), "%lld:%02lld.%02lld", hundredths / 6000, hundredths / 100 % 60, hundredths % 100);
}
const char* join_name(int kind, Services& api) {
    switch (FilmJoin(kind)) {
    case FilmJoin::black: return api.label("film.join.black", "Through black");
    case FilmJoin::white: return api.label("film.join.white", "Through white");
    case FilmJoin::dissolve: return api.label("film.join.dissolve", "Dissolve");
    case FilmJoin::wipeLeft: return api.label("film.join.wipe_left", "Wipe to the left");
    case FilmJoin::wipeRight: return api.label("film.join.wipe_right", "Wipe to the right");
    case FilmJoin::wipeUp: return api.label("film.join.wipe_up", "Wipe upwards");
    case FilmJoin::wipeDown: return api.label("film.join.wipe_down", "Wipe downwards");
    case FilmJoin::iris: return api.label("film.join.iris", "Circle");
    default: return api.label("film.join.cut", "Cut");
    }
}
bool tool(const char* text, bool on = true) {
    ImGui::BeginDisabled(!on);
    const bool hit = xh::button(text);
    ImGui::EndDisabled();
    return hit;
}
// Half a disc: something leads from one clip to the next here.
void join_sign(ImDrawList* draw, ImVec2 c, float r, int kind) {
    const float u = xh::unit();
    draw->AddCircleFilled(c, r + 2.5f * u, IM_COL32(9, 12, 18, 255));
    draw->AddCircleFilled(c, r, IM_COL32(26, 32, 46, 255));
    draw->AddCircle(c, r, xh::amber, 0, 1.3f * u);
    draw->PathArcTo(c, r * .52f, IM_PI * .5f, IM_PI * 1.5f, 16);
    draw->PathFillConvex(kind == int(FilmJoin::white) ? IM_COL32_WHITE : xh::amberLight);
    draw->AddCircle(c, r * .52f, kind == int(FilmJoin::white) ? IM_COL32_WHITE : xh::amberLight, 0, u);
}
} // namespace

double EditorUi::snapped(const Snapshot& s, double seconds, double reach, double start, double end, Id self, bool* hit) {
    if (hit) *hit = false;
    if (!filmSnap_ || ImGui::GetIO().KeyAlt) return seconds;
    double best = reach, at = seconds;
    const auto consider = [&](double t, double weight = 1) {
        const double off = std::abs(t - seconds) * weight;
        if (t >= start - 1e-6 && t <= end + 1e-6 && off < best) { best = off; at = t; if (hit) *hit = true; }
    };
    if (s.film.beats) {
        const auto& beats = *s.film.beats;
        auto it = std::lower_bound(beats.begin(), beats.end(), float(seconds - reach),
            [](const FilmBeat& b, float t) { return b.seconds < t; });
        // The first beat of a bar pulls a little harder than the others.
        for (; it != beats.end() && it->seconds <= seconds + reach; ++it) consider(it->seconds, it->bar ? .7 : 1);
    }
    for (double m : s.film.marks) consider(m, .7);
    if (grab_ != Grab::playhead) consider(s.film.seconds);
    for (const auto& m : s.film.music) { consider(m.start); consider(m.start + m.length); }
    if (grab_ == Grab::playhead || grab_ == Grab::music || grab_ == Grab::musicEnd)
        for (const auto& g : s.segments) if (g.id != self) { consider(g.filmStart); consider(g.filmStart + g.filmLength); }
    return at;
}

// part 0: the page in one column; 2: only the list of projects, to be unfolded.
void EditorUi::projects(const Snapshot& s, Services& api, int part) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, Id segment = 0, double delta = 0, Id clip = 0) {
        api.submit({action,clip,0,delta,{},s.activeProject,segment});
    };
    if (part != 2) heading(t("home.projects","Projects"));
    else if (!xh::CollapsingHeader(t("home.projects","Projects"))) return;
    if (xh::button(t("home.new_project","New Project"))) send(Action::newProject);
    for (const auto& project : s.projects) {
        pushStableId(project.id);
        // Draw file names as text so user-supplied ## never alters the widget ID.
        if (xh::row("##project", project.id == s.activeProject, project.name.c_str()) && project.id != s.activeProject)
            api.submit({Action::openProject,0,0,0,{},project.id});
        ImGui::PopID();
    }
    if (!s.activeProject) {
        ImGui::TextWrapped("%s", t("film.what", "A project puts several clips into one film: in the order you like, cut to the beat of a song."));
        return;
    }
    if (xh::TreeNode(t("film.name", "Name of the project"))) {
        xh::InputText(t("rename.project.title", "Rename project"), renameBuf_, sizeof(renameBuf_));
        ImGui::BeginDisabled(renameBuf_[0] == '\0');
        if (xh::button(t("keys.rename", "Rename"))) {
            Command cmd{Action::renameProject, 0, 0, 0., {}, s.activeProject, 0};
            cmd.text = renameBuf_;
            api.submit(cmd);
            renameBuf_[0] = '\0';
        }
        ImGui::EndDisabled();
        if (confirmRemoval(s.activeProject, 0, t("film.put_away", "Put the project away"),
                           t("film.put_away_ask", "Take this project off the list? Its clips and finished films stay."), api))
            send(Action::deleteProject);
        ImGui::TreePop();
    }
    if (part) return;
    if (!s.segments.empty()) {
        filmTransport(s, api);
        filmLine(s, api);
    } else {
        ImGui::TextWrapped("%s", t("film.empty", "Add your first clip. Clips are laid one behind the other."));
    }
    addClip(s, api);
    filmClip(s, api);
    if (!s.segments.empty()) filmMusic(s, api);
    filmNeeds3d(s, api);
    ImGui::Separator();
    if (xh::button(t("help.save_the_project","Save project"))) send(Action::saveProject);
    beside(t("edit.save_still","Save still"));
    ImGui::BeginDisabled(s.segments.empty());
    if (xh::button(t("edit.save_still","Save still"))) send(Action::saveStill);
    beside(t("edit.export","Export video"));
    if (xh::primary(t("edit.export","Export video"))) send(Action::exportProject);
    ImGui::EndDisabled();
}

void EditorUi::filmNeeds3d(const Snapshot& s, Services& api) {
    if (s.hostHasSceneReplay || std::none_of(s.segments.begin(), s.segments.end(), [](const Segment& g) { return g.useSceneReplay; })) return;
    ImGui::PushStyleColor(ImGuiCol_Text, xh::warn);
    ImGui::TextWrapped("%s", api.label("segment.host_lacks_3d",
        "This project has clips in 3D, which this version of the game layer cannot play."));
    ImGui::PopStyleColor();
}

void EditorUi::addClip(const Snapshot& s, Services& api) {
    const char* add = api.label("keys.add_clip","Add clip");
    if (!xh::BeginCombo(add, add, xh::text_size(add).x + ImGui::GetFontSize() * 4)) return;
    for (const auto& clip : s.clips) {
        pushStableId(clip.id);
        char length[48]; timeText(clip.durationSeconds, length);
        const auto line = first_run::clip_title(clip.name) + "    " + length;
        const float rowWidth = std::min(ImGui::CalcTextSize(line.c_str(), line.c_str() + line.size(), false).x,
                                        ImGui::GetFontSize() * 32.f);
        if (ImGui::Selectable("##append", false, ImGuiSelectableFlags_SpanAvailWidth, {rowWidth, 0})) {
            Command cmd{Action::appendSegment, clip.id, 0, 0., {}, s.activeProject, 0};
            cmd.choice = s.hostHasSceneReplay; // in 3D where it can be
            api.submit(cmd);
        }
        xh::over_selectable(line.c_str());
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// The tools of the film in the panel along the lower edge: as many in one row as fit.
void EditorUi::filmTools(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, double value = 0, int choice = 0) {
        Command c{action, 0, 0, value, {}, s.activeProject, 0};
        c.choice = choice;
        api.submit(c);
    };
    const bool playing = s.film.playing || s.playing;
    const float em = ImGui::GetFontSize(), u = xh::unit(), round = em * 2.4f, frame = ImGui::GetFrameHeight();
    const auto& style = ImGui::GetStyle();
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float right = top.x + ImGui::GetContentRegionAvail().x;
    if (xh::play_button(playing ? t("keys.stop", "Stop") : t("film.play_here", "Play from here"), playing, round))
        playing ? send(Action::stopFilm) : send(Action::playFilm, s.film.seconds < s.film.length - .05 ? s.film.seconds : 0);
    ImGui::SetItemTooltip("%s", playing ? t("keys.stop", "Stop") : t("film.play_here", "Play from here"));
    char now[48], end[48];
    film_time(s.film.seconds, now);
    film_time(s.film.length, end);
    const float large = em * 1.42f;
    float x = top.x + round + 11 * u, y = top.y + (round - frame) / 2;
    x += xh::figures(ImGui::GetWindowDrawList(), large, {x, top.y + (round - large) / 2}, xh::text, now, true);
    x += xh::figures(ImGui::GetWindowDrawList(), large, {x, top.y + (round - large) / 2}, xh::quiet, (std::string(" / ") + end).c_str()) + em * 1.3f;
    const auto wide = [&](const char* label) { return xh::text_size(label).x + style.FramePadding.x * 2; };
    // At the right end: what is added, what is taken back, how close one looks.
    const char *add = t("keys.add_clip","Add clip"), *music = t("film.add_music", "Add music..."), *zoom = t("film.zoom", "Zoom");
    const float zoomWide = xh::short_slider_width(zoom);
    const float addWide = xh::text_size(add).x + em * 4;
    const float group = zoomWide + addWide + wide(music) + frame * 2 + style.ItemSpacing.x * 4 + em;
    const float groupLeft = right - group;
    float until = groupLeft - em;
    const auto place = [&](float width) {
        if (x + width > until) { x = top.x; y = (y < top.y + round ? top.y + round + 6 * u : y + frame + 6 * u); until = right; }
        ImGui::SetCursorScreenPos({x, y});
        x += width + style.ItemSpacing.x;
    };
    const bool beats = s.film.beats && !s.film.beats->empty();
    const bool onMark = std::any_of(s.film.marks.begin(), s.film.marks.end(), [&](double m) { return std::abs(m - s.film.seconds) < .06; });
    const char *cut = t("film.cut_here", "Cut here"), *mark = onMark ? t("film.unmark", "Remove the mark") : t("film.mark", "Set a mark"),
        *whole = t("film.play", "Play the whole film"), *onBeats = t("film.on_beats", "All cuts onto the beat"),
        *onBars = t("film.on_bars", "Onto the first beat of a bar");
    place(wide(cut));
    if (tool(cut)) send(Action::splitFilm, s.film.seconds);
    ImGui::SetItemTooltip("%s", t("film.cut_here_tip", "Two clips instead of one, at the line (S)"));
    place(wide(mark));
    if (tool(mark)) send(onMark ? Action::removeMark : Action::addMark, s.film.seconds);
    ImGui::SetItemTooltip("%s", t("film.mark_tip", "A place cuts and music snap to (M)"));
    place(wide(onBeats));
    if (tool(onBeats, beats)) send(Action::cutsOnBeats, 0, 0);
    ImGui::SetItemTooltip("%s", beats ? t("film.on_beats_tip", "Every clip gets a little shorter or longer, so that it ends on the nearest beat.")
                                      : t("film.no_beats", "Add music first."));
    place(wide(onBars));
    if (tool(onBars, beats)) send(Action::cutsOnBeats, 0, 1);
    place(wide(whole));
    if (tool(whole, !playing)) send(Action::playFilm, 0);
    const float bottom = std::max(top.y + round, y + frame);
    x = groupLeft;
    const auto next = [&](float width) {
        ImGui::SetCursorScreenPos({x, top.y + (round - frame) / 2});
        x += width + style.ItemSpacing.x;
    };
    next(zoomWide + em);
    xh::short_slider(zoom, &filmZoom_, 1.f, 40.f, "%.1fx", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
    next(frame);
    ImGui::BeginDisabled(!s.film.canUndo);
    if (xh::sign_button(t("keys.undo", "Undo"), xh::Sign::undo, xh::text, true)) send(Action::undoFilm);
    ImGui::EndDisabled();
    next(frame);
    ImGui::BeginDisabled(!s.film.canRedo);
    if (xh::sign_button(t("keys.redo", "Redo"), xh::Sign::redo, xh::text, true)) send(Action::redoFilm);
    ImGui::EndDisabled();
    next(addWide);
    addClip(s, api);
    next(wide(music));
    if (xh::button(music)) {
        Command c{Action::browseSounds};
        c.text = musicFolder_;
        api.submit(c);
    }
    soundBrowser(s, api);
    ImGui::SetCursorScreenPos({top.x, bottom + 6 * u});
}

void EditorUi::filmTransport(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, double value = 0, int choice = 0) {
        Command c{action, 0, 0, value, {}, s.activeProject, 0};
        c.choice = choice;
        api.submit(c);
    };
    const bool playing = s.film.playing || s.playing;
    const float em = ImGui::GetFontSize(), u = xh::unit(), round = em * 2.4f, line = ImGui::GetCursorScreenPos().y;
    const float frame = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    const float left = ImGui::GetCursorScreenPos().x, right = left + ImGui::GetContentRegionAvail().x;
    // The round one goes on from the line, and from the beginning once the film is over.
    if (playing) {
        if (xh::play_button(t("keys.stop", "Stop"), true, round)) send(Action::stopFilm);
        ImGui::SetItemTooltip("%s", t("keys.stop", "Stop"));
    } else {
        if (xh::play_button(t("film.play_here", "Play from here"), false, round))
            send(Action::playFilm, s.film.seconds < s.film.length - .05 ? s.film.seconds : 0);
        ImGui::SetItemTooltip("%s", t("film.play_here", "Play from here"));
    }
    ImGui::SameLine(0, 11 * u);
    char now[48], end[48];
    film_time(s.film.seconds, now);
    film_time(s.film.length, end);
    {
        const float large = em * 1.42f, y = line + (round - large) / 2;
        const auto at = ImGui::GetCursorScreenPos();
        const float first = xh::figures(ImGui::GetWindowDrawList(), large, {at.x, y}, xh::text, now, true);
        const std::string rest = std::string(" / ") + end;
        const float second = xh::figures(ImGui::GetWindowDrawList(), large, {at.x + first, y}, xh::quiet, rest.c_str());
        ImGui::Dummy({first + second, round});
    }
    const char* whole = t("film.play", "Play the whole film");
    const float wide = xh::text_size(whole).x + ImGui::GetStyle().FramePadding.x * 2;
    const bool room = ImGui::GetItemRectMax().x + gap * 2 + wide + gap * 2 + frame * 2 < right;
    if (room) {
        ImGui::SetCursorScreenPos({ImGui::GetItemRectMax().x + gap * 2, line + (round - frame) / 2});
        if (tool(whole, !playing)) send(Action::playFilm, 0);
    }
    ImGui::SetCursorScreenPos({right - frame * 2 - gap, line + (round - frame) / 2});
    ImGui::BeginDisabled(!s.film.canUndo);
    if (xh::sign_button(t("keys.undo", "Undo"), xh::Sign::undo, xh::text, true)) send(Action::undoFilm);
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos({right - frame, line + (round - frame) / 2});
    ImGui::BeginDisabled(!s.film.canRedo);
    if (xh::sign_button(t("keys.redo", "Redo"), xh::Sign::redo, xh::text, true)) send(Action::redoFilm);
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos({left, line + round + 7 * u});
    if (!room) {
        if (tool(whole, !playing)) send(Action::playFilm, 0);
        beside(t("film.cut_here", "Cut here"));
    }
    if (tool(t("film.cut_here", "Cut here"))) send(Action::splitFilm, s.film.seconds);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t("film.cut_here_tip", "Two clips instead of one, at the line (S)"));
    beside(t("film.mark", "Set a mark"));
    const bool onMark = std::any_of(s.film.marks.begin(), s.film.marks.end(), [&](double m) { return std::abs(m - s.film.seconds) < .06; });
    if (tool(onMark ? t("film.unmark", "Remove the mark") : t("film.mark", "Set a mark")))
        send(onMark ? Action::removeMark : Action::addMark, s.film.seconds);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t("film.mark_tip", "A place cuts and music snap to (M)"));
    const bool beats = s.film.beats && !s.film.beats->empty();
    beside(t("film.on_beats", "All cuts onto the beat"));
    if (tool(t("film.on_beats", "All cuts onto the beat"), beats)) send(Action::cutsOnBeats, 0, 0);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", beats ? t("film.on_beats_tip", "Every clip gets a little shorter or longer, so that it ends on the nearest beat.")
                                     : t("film.no_beats", "Add music first."));
    beside(t("film.on_bars", "Onto the first beat of a bar"));
    if (tool(t("film.on_bars", "Onto the first beat of a bar"), beats)) send(Action::cutsOnBeats, 0, 1);
    xh::Toggle(t("film.snap", "Snap to beat and marks"), &filmSnap_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t("film.snap_tip", "Hold Alt to go between them."));
    const float zoom = xh::short_slider_width(t("film.zoom", "Zoom"));
    if (ImGui::GetItemRectMax().x + gap * 2 + zoom < right) {
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({right - zoom, ImGui::GetCursorScreenPos().y});
    }
    xh::short_slider(t("film.zoom", "Zoom"), &filmZoom_, 1.f, 40.f, "%.1fx", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
}

void EditorUi::filmLine(const Snapshot& s, Services& api, bool wide) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto& film = s.film;
    const float em = ImGui::GetFontSize();
    const float u = xh::unit(), ruler = em * 2.25f, clips = em * (wide ? 4.4f : 3.7f), song = em * 2.5f, gap = em * .45f;
    const float height = ruler + clips + gap + float(film.music.size()) * (song + gap);
    {   // The bed they all lie in.
        const auto a = ImGui::GetCursorScreenPos();
        const ImVec2 b{a.x + ImGui::GetContentRegionAvail().x, a.y + height + ImGui::GetStyle().ScrollbarSize + 4};
        ImGui::GetWindowDrawList()->AddRectFilled(a, b, xh::bed, 8 * u);
        ImGui::GetWindowDrawList()->AddRect(a, b, xh::edge, 8 * u);
    }
    if (!ImGui::BeginChild("##film_line", {0, height + ImGui::GetStyle().ScrollbarSize + 4}, ImGuiChildFlags_NavFlattened,
                           ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::EndChild();
        return;
    }
    double whole = std::max(1., film.length);
    for (const auto& m : film.music) if (m.length < 1799) whole = std::max(whole, std::min(m.start + m.length, film.length * 1.25 + 5));
    const float seen = std::max(50.f, ImGui::GetContentRegionAvail().x);
    const float width = seen * filmZoom_;
    const double pixels = (width - em) / whole; // for one second
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const auto x = [&](double seconds) { return origin.x + float(seconds * pixels); };
    const float left = ImGui::GetWindowPos().x, right = left + ImGui::GetWindowWidth();
    auto* draw = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##film_canvas", {width, height});
    const bool hovered = ImGui::IsItemHovered(), pressed = ImGui::IsItemActivated();
    const auto mouse = ImGui::GetIO().MousePos;
    const double under = std::clamp((mouse.x - origin.x) / pixels, 0., whole);
    const float top = origin.y + ruler, songs = top + clips + gap;
    const double reach = em * .7 / pixels;

    if (hovered && ImGui::GetIO().MouseWheel != 0.f) {
        if (ImGui::GetIO().KeyCtrl) {
            const float before = filmZoom_;
            filmZoom_ = std::clamp(filmZoom_ * (ImGui::GetIO().MouseWheel > 0 ? 1.25f : .8f), 1.f, 40.f);
            // What lies under the pointer stays there.
            const float at = mouse.x - left;
            ImGui::SetScrollX((ImGui::GetScrollX() + at) * filmZoom_ / before - at);
        } else ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseWheel * seen * .15f);
    }
    if ((film.playing || s.playing) && filmFollow_) {
        const float at = float(film.seconds * pixels) - ImGui::GetScrollX();
        if (at < 0 || at > seen * .9f) ImGui::SetScrollX(float(film.seconds * pixels) - seen * .1f);
    }

    // What does the pointer stand on?
    Grab on = Grab::playhead;
    Id clipUnder = 0;
    std::size_t songUnder = 0;
    const float grip = std::max(5.f, em * .35f);
    if (mouse.y >= top && mouse.y < top + clips) {
        on = Grab::none;
        for (const auto& g : s.segments) {
            const float a = x(g.filmStart), b = x(g.filmStart + g.filmLength);
            const float hold = std::min(grip, (b - a) * .3f);
            if (mouse.x < a || mouse.x > b) continue;
            clipUnder = g.id;
            on = mouse.x > b - hold ? Grab::edge : mouse.x < a + hold ? Grab::front : Grab::body;
        }
        if (on == Grab::none) on = Grab::playhead;
    } else if (mouse.y >= songs) {
        const auto lane = std::size_t((mouse.y - songs) / (song + gap));
        if (lane < film.music.size()) {
            const auto& m = film.music[lane];
            const float a = x(m.start), b = x(std::min(m.start + m.length, whole));
            songUnder = lane;
            if (mouse.x >= a && mouse.x <= b) on = mouse.x > b - grip ? Grab::musicEnd : Grab::music;
        }
    }
    if (pressed) {
        grab_ = on;
        grabbed_ = clipUnder;
        grabbedMusic_ = songUnder;
        grabAt_ = under;
        if (clipUnder) { selectedSegment_ = clipUnder; musicChosen_ = false; }
        if (on == Grab::music || on == Grab::musicEnd) { selectedMusic_ = int(songUnder); musicChosen_ = true; }
    }
    const bool held = grab_ != Grab::none && ImGui::IsItemActive();
    const bool let = grab_ != Grab::none && !held;
    const bool pulled = std::abs(under - grabAt_) * pixels > 4 || ImGui::GetMouseDragDelta(0, 4).x != 0.f;
    if (hovered || held) {
        const auto kind = held ? grab_ : on;
        if (kind == Grab::edge || kind == Grab::front || kind == Grab::musicEnd) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    const auto* grabbed = [&]() -> const Segment* {
        for (const auto& g : s.segments) if (g.id == grabbed_) return &g;
        return nullptr;
    }();

    // ---- drawing
    draw->PushClipRect({left, origin.y}, {right, origin.y + height}, true);
    // Ruler: a figure about every seven letters.
    double step = 1;
    for (double wanted : {.1, .2, .5, 1., 2., 5., 10., 15., 30., 60., 120., 300., 600.}) {
        step = wanted;
        if (wanted * pixels > em * 5) break;
    }
    const double firstSeen = std::max(0., (left - origin.x) / pixels), lastSeen = std::min(whole, (right - origin.x) / pixels);
    for (double at = std::floor(firstSeen / step) * step; at <= lastSeen; at += step) {
        char text[48];
        if (step < 1) film_time(at, text);
        else std::snprintf(text, sizeof(text), "%d:%02d", int(at + .01) / 60, int(at + .01) % 60);
        draw->AddLine({x(at), origin.y + ruler * .55f}, {x(at), top - 3 * u}, xh::edgeStrong);
        if (x(at) + 5 * u + xh::width_at(em * .78f, text) < right) draw->AddText(nullptr, em * .78f, {x(at) + 5 * u, origin.y + 3 * u}, xh::faint, text);
    }
    // The beat goes through everything, so that a cut can be seen to sit on it.
    if (film.beats && !film.beats->empty()) {
        const auto& beats = *film.beats;
        const double usual = beats.size() > 1 ? (beats.back().seconds - beats.front().seconds) / double(beats.size() - 1) : 1;
        const bool all = usual * pixels > 5;
        for (auto it = std::lower_bound(beats.begin(), beats.end(), float(firstSeen), [](const FilmBeat& b, float v) { return b.seconds < v; });
             it != beats.end() && it->seconds <= std::min(lastSeen, film.length); ++it) {
            if (!all && !it->bar) continue;
            draw->AddLine({x(it->seconds), top - (it->bar ? 5 : 3) * u}, {x(it->seconds), origin.y + height - gap},
                          it->bar ? xh::fade(xh::amber, 84) : xh::fade(xh::amber, 30));
        }
    }
    for (const auto& g : s.segments) // under them all, so that no neighbour is covered
        if (g.id == selectedSegment_)
            xh::glow(draw, {x(g.filmStart) + u, top}, {x(g.filmStart + g.filmLength) - u, top + clips}, xh::amber, 7 * u, 6 * u, 20);
    for (std::size_t i = 0; i < s.segments.size(); ++i) {
        const auto& g = s.segments[i];
        const float a = x(g.filmStart), b = x(g.filmStart + g.filmLength);
        if (b < left || a > right) continue;
        const bool chosen = g.id == selectedSegment_;
        const ImVec2 from{a + u, top}, to{std::max(a + 3 * u, b - u), top + clips};
        const float bend = std::min(7 * u, (to.x - from.x) * .45f);
        if (g.useSceneReplay) xh::gradient(draw, from, to, IM_COL32(38, 62, 82, 255), IM_COL32(22, 36, 50, 255), bend);
        else xh::gradient(draw, from, to, IM_COL32(52, 56, 74, 255), IM_COL32(32, 35, 48, 255), bend);
        draw->AddRect(from, to, chosen ? xh::amberLight : g.useSceneReplay ? IM_COL32(66, 97, 122, 255) : IM_COL32(82, 88, 112, 255), bend, 0,
                      chosen ? 2.2f * u : 1.f);
        draw->PushClipRect({std::max(a + 5 * u, left), top}, {b - 5 * u, top + clips}, true);
        // The round signs on the cuts keep their room.
        const bool signBefore = i ? s.segments[i - 1].joinNext != 0 : film.startJoin != 0;
        const bool signAfter = i + 1 < s.segments.size() ? g.joinNext != 0 : film.endJoin != 0;
        const float textX = std::max(a + em * (signBefore ? .95f : .6f), left + em * .4f);
        const float textEnd = b - em * (signAfter ? .95f : .35f);
        const auto name = xh::fitted(std::to_string(i + 1) + "  " + first_run::clip_title(g.name), em, textEnd - textX);
        xh::strong(draw, em, {textX, top + em * .45f}, paper, name.c_str(), name.c_str() + name.size());
        char length[48];
        std::snprintf(length, sizeof(length), "%.2f s", g.filmLength);
        const float wide = xh::figures(draw, em * .88f, {textX, top + em * 1.72f}, IM_COL32(186, 198, 216, 255), length);
        if (g.useSceneReplay && textX + wide + em * 2.1f < textEnd) xh::chip(draw, {textX + wide + em * .5f, top + em * 1.6f}, "3D", xh::amberLight);
        if (s.projectDocument && i < s.projectDocument->clips.size()) {
            std::vector<replay::format::Cue> cues;
            try { replay::format::read_cues(s.projectDocument->clips[i].edits, cues); } catch (const std::exception&) { cues.clear(); }
            const double span = std::max(.001, g.outSeconds - g.inSeconds);
            for (const auto& c : cues) {
                if (c.kind != replay::format::CueKind::title || c.end_ms * .001 <= g.inSeconds || c.begin_ms * .001 >= g.outSeconds) continue;
                const float ca = a + (b - a) * float(std::max(0., (c.begin_ms * .001 - g.inSeconds) / span));
                const float cb = a + (b - a) * float(std::min(1., (c.end_ms * .001 - g.inSeconds) / span));
                draw->AddRectFilled({ca, top + clips - em}, {cb, top + clips - 3 * u}, xh::fade(xh::text, 46), 3 * u);
                draw->AddText(nullptr, em * .76f, {std::max(ca, left) + 4 * u, top + clips - em * .97f}, paper, c.text.c_str());
            }
        }
        draw->PopClipRect();
    }
    // Between two clips: what leads from one to the other.
    const auto sign = [&](double at, int kind, double seconds, int side = 0) { // side: only after (1) or before (-1) it
        if (!kind) return;
        // How long it takes, as a light along the lower edge; what it is, as a round sign on the cut.
        const float span = std::max(em * .8f, float(seconds * pixels));
        const float from = side > 0 ? x(at) : side < 0 ? x(at) - span : x(at) - span / 2;
        draw->AddRectFilled({from, top + clips - 2.4f * u}, {from + span, top + clips}, xh::amber, u);
        join_sign(draw, {std::clamp(x(at), origin.x + em * .75f, origin.x + width - em * .75f), top + clips * .5f}, em * .55f, kind);
    };
    sign(0, film.startJoin, film.startSeconds, 1);
    for (std::size_t i = 0; i + 1 < s.segments.size(); ++i) // the last one leads to no other
        sign(s.segments[i].filmStart + s.segments[i].filmLength, s.segments[i].joinNext, s.segments[i].joinSeconds);
    sign(film.length, film.endJoin, film.endSeconds, -1);
    for (std::size_t i = 0; i < film.music.size(); ++i) {
        const auto& m = film.music[i];
        double start = m.start, length = std::min(m.length, whole - m.start);
        if (held && pulled && grabbedMusic_ == i) {
            if (grab_ == Grab::music) start = std::max(0., m.start + under - grabAt_);
            if (grab_ == Grab::musicEnd) length = std::max(.1, m.length + under - grabAt_);
        }
        const float y = songs + float(i) * (song + gap), a = x(start), b = x(start + std::max(0., length));
        draw->AddRectFilled({a, y}, {b, y + song}, IM_COL32(15, 42, 36, 255), 7 * u);
        draw->AddRect({a, y}, {b, y + song}, xh::fade(xh::wave, int(i) == selectedMusic_ ? 210 : 90), 7 * u);
        if (m.peaks && !m.peaks->empty()) {
            const auto& peaks = *m.peaks;
            // Bars that belong to the song, not to the window: they do not shiver while it scrolls.
            const float bar = std::max(3.f, std::round(3.6f * u)), body = std::max(1.5f, bar * .56f);
            for (float px = a + bar * std::max(1.f, std::floor((left - a) / bar)); px < std::min(b - 3 * u, right); px += bar) {
                const double from = (m.source + (px - a) / pixels) * 50, to = from + 50 * bar / pixels;
                int loud = 0;
                for (auto k = std::size_t(std::max(0., from)); k <= std::size_t(std::max(0., to)) && k < peaks.size(); ++k) loud = std::max(loud, int(peaks[k]));
                const double into = (px - a) / pixels, rest = (b - px) / pixels;
                double level = loud / 255. * m.gain / 100.;
                if (m.fadeIn > 0 && into < m.fadeIn) level *= into / m.fadeIn;
                if (m.fadeOut > 0 && rest < m.fadeOut) level *= rest / m.fadeOut;
                const double film_rest = film.length - (px - origin.x) / pixels;
                if (film_rest < 0) level = 0;
                else if (film.endFade > 0 && film_rest < film.endFade) level *= film_rest / film.endFade;
                const float half = std::max(u * .8f, float(std::min(1., level)) * song * .36f), middle = y + song * .56f;
                draw->AddRectFilled({px, middle - half}, {px + body, middle + half}, xh::fade(xh::wave, level > 0 ? 170 : 70), body * .5f);
            }
        }
        const auto name = leaf_of(m.file);
        draw->PushClipRect({std::max(a, left), y}, {b, y + song}, true);
        const ImVec2 at{std::max(a, left) + 8 * u, y + 3 * u};
        const float wide = xh::width_at(em * .82f, name.c_str());
        draw->AddRectFilled({at.x - 4 * u, at.y - u}, {at.x + wide + 4 * u, at.y + em * .98f}, IM_COL32(11, 32, 28, 225), 3 * u);
        draw->AddText(nullptr, em * .82f, at, IM_COL32(191, 240, 217, 255), name.c_str());
        draw->PopClipRect();
    }
    for (double m : film.marks) {
        const float px = x(m);
        const float k = 4.5f * u, y = top - 5.5f * u;
        const ImVec2 diamond[] = {{px, y - k}, {px + k, y}, {px, y + k}, {px - k, y}};
        draw->AddLine({px, y}, {px, origin.y + height - gap}, xh::fade(xh::mark, 120), u);
        draw->AddConvexPolyFilled(diamond, 4, xh::mark);
    }

    // ---- pulling
    const auto guide_line = [&](double at, bool hit, const std::string& text) {
        draw->AddLine({x(at), origin.y}, {x(at), origin.y + height}, hit ? gold : paper, hit ? 3.f : 1.5f);
        if (text.empty()) return;
        const auto size = ImGui::CalcTextSize(text.c_str());
        const float tx = std::min(x(at) + 6, right - size.x - 6);
        draw->AddRectFilled({tx - 6 * u, top - 2 * u}, {tx + size.x + 6 * u, top + em * 1.2f}, xh::popup, 5 * u);
        draw->AddRect({tx - 6 * u, top - 2 * u}, {tx + size.x + 6 * u, top + em * 1.2f}, xh::amber, 5 * u);
        draw->AddText({tx, top}, hit ? gold : paper, text.c_str());
    };
    Command c{Action::seekFilm, 0, 0, 0., {}, s.activeProject, 0};
    char text[64];
    bool hit = false;
    if ((held || let) && grab_ == Grab::playhead) {
        const double at = snapped(s, std::min(under, film.length), reach, 0, film.length, 0, &hit);
        if (held) guide_line(at, hit, {});
        // Reading another clip takes a moment: not on every step of the mouse.
        if (let || (std::abs(at - grabTime_) > 1. / 60 && ImGui::GetTime() - grabTimeAt_ > .12)) {
            c.value = at;
            api.submit(c);
            grabTime_ = at;
            grabTimeAt_ = ImGui::GetTime();
        }
    } else if ((held || let) && pulled && grabbed && (grab_ == Grab::edge || grab_ == Grab::front)) {
        // Both ends are measured by where the clip will end: that is what falls on the beat.
        const double moved = under - grabAt_;
        const double wish = grabbed->filmStart + std::max(.1, grabbed->filmLength + (grab_ == Grab::edge ? moved : -moved));
        const double at = snapped(s, wish, reach, grabbed->filmStart + .1, 1800, grabbed_, &hit);
        std::snprintf(text, sizeof(text), "%.2f s", at - grabbed->filmStart);
        if (held) guide_line(at, hit, text);
        else {
            c.action = Action::setFilmLength;
            c.segment = grabbed_;
            c.value = at - grabbed->filmStart;
            c.choice = grab_ == Grab::front;
            api.submit(c);
        }
    } else if ((held || let) && pulled && grabbed && grab_ == Grab::body) {
        int place = 0, from = 0;
        double at = 0;
        for (std::size_t i = 0; i < s.segments.size(); ++i) {
            const auto& g = s.segments[i];
            if (g.id == grabbed_) { from = int(i); continue; }
            if (g.filmStart + g.filmLength / 2 < under) { ++place; at = g.filmStart + g.filmLength; }
        }
        if (held) guide_line(at, true, t("film.to_here", "Put it here"));
        else if (place != from) {
            c.action = Action::placeSegment;
            c.segment = grabbed_;
            c.choice = place;
            api.submit(c);
        }
    } else if (let && grabbed && grab_ == Grab::body) {
        // A click on a clip also goes there.
        c.value = std::min(under, film.length);
        api.submit(c);
    } else if ((held || let) && pulled && grabbedMusic_ < film.music.size() && (grab_ == Grab::music || grab_ == Grab::musicEnd)) {
        c.action = Action::changeMusic;
        c.choice = int(grabbedMusic_);
        c.music = film.music[grabbedMusic_];
        const double moved = under - grabAt_;
        // Its own beats move with it: only marks, cuts and the playhead count here.
        Snapshot const& all = s;
        const double wish = grab_ == Grab::music ? std::max(0., c.music.start + moved) : c.music.start + std::max(.1, c.music.length + moved);
        double at = wish;
        if (filmSnap_ && !ImGui::GetIO().KeyAlt) {
            double best = reach;
            const auto consider = [&](double v) { if (std::abs(v - wish) < best) { best = std::abs(v - wish); at = v; hit = true; } };
            consider(0);
            consider(all.film.seconds);
            for (double m : all.film.marks) consider(m);
            for (const auto& g : all.segments) consider(g.filmStart + g.filmLength);
        }
        (grab_ == Grab::music ? c.music.start : c.music.length) = grab_ == Grab::music ? at : at - c.music.start;
        film_time(at, reinterpret_cast<char(&)[48]>(text));
        if (held) guide_line(at, hit, text);
        else api.submit(c);
    }
    if (let) grab_ = Grab::none;
    const float line = x(film.seconds);
    playhead(draw, line, top - 11 * u, origin.y + height - 2 * u); // below the figures
    draw->PopClipRect();

    // ---- keys, while the time line is in use
    // The whole page counts: its panels are windows of their own.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy) &&
        !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive()) {
        const auto key = [&](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
        const bool held = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyAlt;
        c = {Action::seekFilm, 0, 0, film.seconds, {}, s.activeProject, 0};
        if (ImGui::GetIO().KeyCtrl && key(ImGuiKey_S)) { c.action = Action::saveProject; c.value = 0; api.submit(c); } // no cut
        else if (!held && key(ImGuiKey_S)) { c.action = Action::splitFilm; api.submit(c); }
        else if (!held && key(ImGuiKey_M)) {
            const bool there = std::any_of(film.marks.begin(), film.marks.end(), [&](double m) { return std::abs(m - film.seconds) < .06; });
            c.action = there ? Action::removeMark : Action::addMark;
            api.submit(c);
        } else if (ImGui::GetIO().KeyCtrl && key(ImGuiKey_Z) && film.canUndo) { c.action = Action::undoFilm; api.submit(c); }
        else if (ImGui::GetIO().KeyCtrl && key(ImGuiKey_Y) && film.canRedo) { c.action = Action::redoFilm; api.submit(c); }
        else if (key(ImGuiKey_Delete) && musicChosen_ && selectedMusic_ >= 0 && selectedMusic_ < int(film.music.size())) {
            c.action = Action::removeMusic; c.choice = selectedMusic_; c.value = 0; api.submit(c); musicChosen_ = false;
        } else if (key(ImGuiKey_Delete) && selectedSegment_ && !musicChosen_) { c.action = Action::removeSegment; c.segment = selectedSegment_; c.value = 0; api.submit(c); }
        else if (key(ImGuiKey_Home)) { c.value = 0; api.submit(c); }
        else if (key(ImGuiKey_End)) { c.value = film.length; api.submit(c); }
    }
    ImGui::EndChild();
    {   // The same for the pad and the arrow keys: without it only a mouse could choose where to cut.
        const double zero = 0, all = whole; // as long as the line above, so that knob and play head stand over each other
        double at = linePulled_ ? linePull_ : film.seconds;
        const bool moved = xh::line_slider(t("ui.playhead", "Playhead"), ImGuiDataType_Double, &at, &zero, &all, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
        const bool done = ImGui::IsItemDeactivatedAfterEdit();
        linePulled_ = ImGui::IsItemActive();
        linePull_ = at = std::min(at, film.length);
        if (done || (moved && ImGui::GetTime() - lineSent_ > .12)) {
            api.submit({Action::seekFilm, 0, 0, at, {}, s.activeProject, 0});
            lineSent_ = ImGui::GetTime();
        }
    }
    if (wide) return;
    ImGui::PushStyleColor(ImGuiCol_Text, xh::quiet);
    ImGui::TextWrapped("%s", t("film.hint", "Pull the ends of a clip to trim it, its middle to move it. Ctrl + wheel zooms."));
    ImGui::PopStyleColor();
}

void EditorUi::filmClip(const Snapshot& s, Services& api, bool wide) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto send = [&](Action action, Id segment = 0, double delta = 0, Id clip = 0) {
        api.submit({action,clip,0,delta,{},s.activeProject,segment});
    };
    const auto joins = [&](const char* title, int kind, double seconds, Id segment, int edge, bool dissolves) {
        ImGui::PushID(title);
        Command c{Action::setJoin, 0, Id(edge), seconds > 0 ? seconds : .8, {}, s.activeProject, segment};
        if (xh::BeginCombo(title, join_name(kind, api))) {
            for (int i = 0; i < filmJoinCount; ++i) {
                if (i == int(FilmJoin::dissolve) && !dissolves) continue; // two scenes cannot stand at once
                if (edge >= 0 && !segment && i > int(FilmJoin::white)) break;
                if (ImGui::Selectable(join_name(i, api), i == kind) && i != kind) { c.choice = i; api.submit(c); }
            }
            ImGui::EndCombo();
        }
        if (kind) {
            if (joinDraftFor_ != segment * 2 + Id(edge > 0) + 1) joinDraft_ = float(seconds);
            if (xh::SliderFloat(t("film.join.length", "Seconds"), &joinDraft_, .1f, 4.f, "%.1f s", ImGuiSliderFlags_AlwaysClamp)) joinDraftFor_ = segment * 2 + Id(edge > 0) + 1;
            if (ImGui::IsItemDeactivatedAfterEdit()) { c.choice = kind; c.value = joinDraft_; api.submit(c); joinDraftFor_ = 0; }
        }
        ImGui::PopID();
    };
    if (std::none_of(s.segments.begin(), s.segments.end(), [&](const Segment& g) { return g.id == selectedSegment_; }))
        selectedSegment_ = s.activeSegment; // where the line stands
    if (wide && !selectedSegment_) // never an empty panel: the clip under the line, or the first
        for (const auto& g : s.segments)
            if (!selectedSegment_ || g.filmStart <= s.film.seconds) selectedSegment_ = g.id;
    const auto it = std::find_if(s.segments.begin(),s.segments.end(),
        [&](const Segment& segment){ return segment.id == selectedSegment_; });
    if (wide && it != s.segments.end()) { // the time line shows them all; this chooses with the pad
        const auto line = [&](const Segment& g) { return std::to_string(&g - s.segments.data() + 1) + "   " + first_run::clip_title(g.name); };
        heading((std::string(t("film.clip", "Clip")) + " " + std::to_string(it - s.segments.begin() + 1)).c_str());
        if (xh::BeginCombo("##which", line(*it).c_str(), ImGui::GetContentRegionAvail().x)) {
            for (const auto& g : s.segments) {
                pushStableId(g.id);
                if (ImGui::Selectable("##choose", g.id == selectedSegment_)) { selectedSegment_ = g.id; musicChosen_ = false; }
                xh::over_selectable(line(g).c_str());
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    ImGui::PushID("list"); // the same as rows: for the pad, and for clips too short to hit
    if (!wide) for (const auto& item : s.segments) {
        pushStableId(item.id);
        char duration[48]; timeText(item.filmLength > 0 ? item.filmLength : item.outSeconds-item.inSeconds,duration);
        std::string badge = item.useSceneReplay
            ? t("segment.badge_3d", "[3D]")
            : t("segment.badge_picture", "[Picture]");
        if (badge.size() > 2 && badge.front() == '[' && badge.back() == ']') badge = badge.substr(1, badge.size() - 2); // it has a frame of its own
        const auto line = std::to_string(&item - s.segments.data() + 1) + "   " + first_run::clip_title(item.name);
        if (xh::row("##segment", item.id == selectedSegment_, line.c_str(), duration, badge.c_str(),
                    item.useSceneReplay ? xh::amberLight : xh::quiet)) { selectedSegment_ = item.id; musicChosen_ = false; }
        ImGui::PopID();
    }
    ImGui::PopID();
    if (it == s.segments.end()) return;
    ImGui::PushID("sequence");
    if (!wide) xh::separator_text((std::string(t("film.clip", "Clip")) + " " + std::to_string(it - s.segments.begin() + 1) + ": " + first_run::clip_title(it->name)).c_str());
    if (xh::button(t("keys.edit_clip","Edit clip"))) {
        send(Action::openSegment,it->id);
        if (it->id == s.activeSegment && activeClipIndex_.find(s.clips, s.activeClip)) {
            pendingEditSegment_ = 0;
            page_ = Page::edit;
        } else pendingEditSegment_ = it->id;
    }
    beside(it->useSceneReplay ? t("segment.switch_picture", "Use Picture") : t("segment.switch_3d", "Use 3D Replay"));
    const bool canToggle3d = it->useSceneReplay || it->hasSceneTrack;
    ImGui::BeginDisabled(!canToggle3d);
    if (xh::button(it->useSceneReplay
            ? t("segment.switch_picture", "Use Picture")
            : t("segment.switch_3d", "Use 3D Replay"))) {
        send(Action::setSegmentMode, it->id, it->useSceneReplay ? 0.0 : 1.0, it->clip);
    }
    ImGui::EndDisabled();
    if (!canToggle3d && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", t("scene.no_track", "This clip has only its picture. Record a new one to move the camera in it."));
    }
    beside(t("ui.earlier","Earlier"));
    ImGui::BeginDisabled(it == s.segments.begin());
    if (xh::button(t("ui.earlier","Earlier"))) send(Action::moveSegment,it->id,-1);
    ImGui::EndDisabled();
    beside(t("ui.later","Later"));
    ImGui::BeginDisabled(it+1 == s.segments.end());
    if (xh::button(t("ui.later","Later"))) send(Action::moveSegment,it->id,1);
    ImGui::EndDisabled();
    beside(t("ui.duplicate","Duplicate"));
    if (xh::button(t("ui.duplicate","Duplicate"))) send(Action::duplicateSegment,it->id);
    beside(t("keys.remove","Remove"));
    if (confirmRemoval(s.activeProject, it->id, t("keys.remove","Remove"),
                       t("ui.remove_segment_confirm","Remove this clip from the project?"), api)) send(Action::removeSegment,it->id);
    // The part of the recording that is shown.
    if (rangeFor_ != it->id || !rangeHeld_) { rangeFor_ = it->id; range_[0] = float(it->inSeconds); range_[1] = float(it->outSeconds); }
    if (it->rawSeconds > 0) {
        xh::DragFloatRange2(t("film.part", "From / to"), &range_[0], &range_[1], .02f, 0.f, float(it->rawSeconds), "%.2f s", "%.2f s", ImGuiSliderFlags_AlwaysClamp);
        const bool was = rangeHeld_;
        rangeHeld_ = ImGui::IsItemActive();
        if (was && !rangeHeld_ && range_[1] - range_[0] >= .05f &&
            (std::abs(range_[0] - it->inSeconds) > .0005 || std::abs(range_[1] - it->outSeconds) > .0005)) {
            Command c{Action::setSegmentRange, 0, 0, range_[0], {}, s.activeProject, it->id};
            c.value2 = range_[1];
            api.submit(c);
        }
    }
    if (it == s.segments.begin()) joins(t("film.opening", "Beginning of the film"), s.film.startJoin, s.film.startSeconds, 0, 0, false);
    if (it + 1 != s.segments.end()) joins(t("film.to_next", "To the next clip"), it->joinNext, it->joinSeconds, it->id, -1, !it->useSceneReplay && !(it + 1)->useSceneReplay);
    else joins(t("film.ending", "End of the film"), s.film.endJoin, s.film.endSeconds, 0, 1, false);
    // A title at the line.
    if (xh::TreeNode(t("film.title", "Title at the line"))) {
        // A project just opened has no clip open yet: the one under the line is needed here.
        if (!s.activeSegment && ImGui::GetTime() - lineSent_ > 1) {
            api.submit({Action::seekFilm, 0, 0, s.film.seconds, {}, s.activeProject, 0});
            lineSent_ = ImGui::GetTime();
        }
        ImGui::BeginDisabled(!s.activeSegment);
        xh::InputText(t("film.title_text", "Text"), titleText_, sizeof(titleText_));
        xh::SliderFloat(t("film.join.length", "Seconds"), &cueLength_, .3f, 10.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        const char* places[] = {t("film.title_low", "Below, left"), t("film.title_middle", "In the middle, large"), t("film.title_top", "Above, in the middle")};
        xh::Combo(t("film.title_place", "Place"), &titlePlace_, places, IM_ARRAYSIZE(places));
        const double room = s.trimEndSeconds - s.playheadSeconds;
        ImGui::BeginDisabled(!titleText_[0] || room < .1);
        if (xh::button(t("film.title_add", "Put the title here"))) {
            Command c{Action::addCue, s.activeClip, 0, 0., {}, s.activeProject, s.activeSegment};
            c.cue.kind = replay::format::CueKind::title;
            c.cue.begin_ms = std::uint32_t(std::llround(std::max(0., s.playheadSeconds) * 1000));
            c.cue.end_ms = c.cue.begin_ms + std::uint32_t(std::llround(std::min<double>(cueLength_, room) * 1000));
            c.cue.text = titleText_;
            c.cue.style.fade_in_ms = c.cue.style.fade_out_ms = std::min(300u, (c.cue.end_ms - c.cue.begin_ms) / 3);
            c.cue.style.shadow = true;
            if (titlePlace_ == 1) { c.cue.style.x = .5f; c.cue.style.y = .44f; c.cue.style.height = .11f; c.cue.style.align = replay::format::TextAlign::center; }
            else if (titlePlace_ == 2) { c.cue.style.x = .5f; c.cue.style.y = .17f; c.cue.style.height = .06f; c.cue.style.align = replay::format::TextAlign::center; }
            else c.cue.style.y = .76f; // above the bars of a wide film
            api.submit(c);
        }
        ImGui::EndDisabled();
        for (std::size_t i = 0; i < s.cues.size(); ++i) {
            if (s.cues[i].kind != replay::format::CueKind::title) continue;
            ImGui::PushID(int(i));
            if (xh::small_button(t("keys.remove", "Remove"))) {
                Command c{Action::removeCue, s.activeClip, 0, double(i), {}, s.activeProject, s.activeSegment};
                c.cue = s.cues[i];
                api.submit(c);
            }
            ImGui::SameLine();
            ImGui::Text("%.2f s  ", s.cues[i].begin_ms * .001 - s.trimStartSeconds);
            ImGui::SameLine(0, 0);
            ImGui::TextUnformatted(s.cues[i].text.c_str());
            ImGui::PopID();
        }
        ImGui::EndDisabled();
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void EditorUi::filmMusic(const Snapshot& s, Services& api, bool wide) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    if (wide) {
        if (!xh::CollapsingHeader(t("film.music", "MUSIC AND SOUND"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    } else {
        heading(t("film.music", "MUSIC AND SOUND"));
        if (xh::button(t("film.add_music", "Add music..."))) {
            Command c{Action::browseSounds};
            c.text = musicFolder_;
            api.submit(c);
        }
        soundBrowser(s, api);
    }
    if (selectedMusic_ >= int(s.film.music.size())) selectedMusic_ = int(s.film.music.size()) - 1;
    if (selectedMusic_ < 0 && !s.film.music.empty()) selectedMusic_ = 0;
    for (std::size_t i = 0; i < s.film.music.size(); ++i) {
        const auto& m = s.film.music[i];
        ImGui::PushID(int(i));
        char beat[96];
        if (m.listening) std::snprintf(beat, sizeof(beat), "%s", t("film.listening", "Looking for the beat..."));
        else if (m.bpm > 0) std::snprintf(beat, sizeof(beat), "%.1f %s", m.bpm, t("film.bpm", "beats a minute"));
        else std::snprintf(beat, sizeof(beat), "%s", t("film.no_beat", "No clear beat"));
        if (xh::row("##song", int(i) == selectedMusic_, leaf_of(m.file).c_str(), m.error.empty() ? beat : t("scene.failed", "failed"), nullptr, 0,
                    m.error.empty() ? paper : xh::warn)) { selectedMusic_ = int(i); musicChosen_ = true; }
        if (!m.error.empty()) xh::say(xh::warn, "%s", sayStatus(api, m.error).c_str());
        ImGui::PopID();
    }
    if (selectedMusic_ >= 0) {
        const auto& now = s.film.music[std::size_t(selectedMusic_)];
        if (!musicHeld_ || musicDraftFor_ != selectedMusic_) { musicDraft_ = now; musicDraftFor_ = selectedMusic_; }
        auto& m = musicDraft_;
        bool done = false, held = false;
        const auto after = [&] { done |= ImGui::IsItemDeactivatedAfterEdit(); held |= ImGui::IsItemActive(); };
        const double zero = 0, longest = 1800, five = 5, less = -.5, more = .5;
        const double file = m.fileSeconds > 0 ? m.fileSeconds : longest;
        ImGui::PushID("music");
        const double lastStart = std::max(1., s.film.length);
        xh::SliderScalar(t("film.music_start", "Begins in the film at"), ImGuiDataType_Double, &m.start, &zero, &lastStart, "%.2f s", ImGuiSliderFlags_AlwaysClamp); after();
        xh::SliderScalar(t("film.music_from", "Begins in the song at"), ImGuiDataType_Double, &m.source, &zero, &file, "%.2f s", ImGuiSliderFlags_AlwaysClamp); after();
        xh::SliderScalar(t("film.music_length", "Plays for"), ImGuiDataType_Double, &m.length, &zero, &file, "%.2f s", ImGuiSliderFlags_AlwaysClamp); after();
        xh::SliderInt(t("film.volume", "Volume"), &m.gain, 0, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp); after();
        xh::SliderScalar(t("film.fade_in", "Fades in for"), ImGuiDataType_Double, &m.fadeIn, &zero, &five, "%.1f s", ImGuiSliderFlags_AlwaysClamp); after();
        xh::SliderScalar(t("film.fade_out", "Fades out for"), ImGuiDataType_Double, &m.fadeOut, &zero, &five, "%.1f s", ImGuiSliderFlags_AlwaysClamp); after();
        const char* tempos[] = {t("film.tempo_found", "As found"), t("film.tempo_half", "Half as many beats"), t("film.tempo_double", "Twice as many beats")};
        if (xh::Segmented(t("film.tempo", "Beat"), &m.tempo, tempos, IM_ARRAYSIZE(tempos))) done = true;
        xh::SliderScalar(t("film.beat_shift", "Move the beat by"), ImGuiDataType_Double, &m.shift, &less, &more, "%+.3f s", ImGuiSliderFlags_AlwaysClamp); after();
        musicHeld_ = held || done;
        Command c{Action::changeMusic, 0, 0, 0., {}, s.activeProject, 0};
        c.choice = selectedMusic_;
        if (done) { c.music = m; api.submit(c); }
        if (xh::button(t("film.music_here", "Begin at the line"))) { c.music = now; c.music.start = s.film.seconds; api.submit(c); }
        beside(t("keys.remove", "Remove"));
        if (xh::button(t("keys.remove", "Remove"))) { c.action = Action::removeMusic; api.submit(c); }
        ImGui::PopID();
    }
    if (!soundHeld_) { soundDraft_[0] = float(s.film.gameGain); soundDraft_[1] = float(s.film.endFade); }
    bool done = false, held = false;
    xh::SliderFloat(t("film.game_sound", "Recorded sound"), &soundDraft_[0], 0, 200, "%.0f%%", ImGuiSliderFlags_AlwaysClamp);
    done |= ImGui::IsItemDeactivatedAfterEdit(); held |= ImGui::IsItemActive();
    if (!s.film.music.empty()) {
        xh::SliderFloat(t("film.end_fade", "Music fades out before the film ends"), &soundDraft_[1], 0, 10, "%.1f s", ImGuiSliderFlags_AlwaysClamp);
        done |= ImGui::IsItemDeactivatedAfterEdit(); held |= ImGui::IsItemActive();
    }
    soundHeld_ = held || done;
    if (done) {
        Command c{Action::setFilmSound, 0, 0, soundDraft_[0], {}, s.activeProject, 0};
        c.value2 = soundDraft_[1];
        api.submit(c);
    }
    audioPanel(s, api);
}

void EditorUi::soundBrowser(const Snapshot& s, Services& api) {
    const auto t = [&](const char* key, const char* fallback) { return api.label(key, fallback); };
    const auto title = std::string(t("film.choose_music", "Choose a song")) + "###sounds";
    if (s.files.open && !ImGui::IsPopupOpen("###sounds")) ImGui::OpenPopup("###sounds");
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowSize({em * 34, em * 28}, ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, xh::bare)) return;
    heading(t("film.choose_music", "Choose a song"));
    const auto browse = [&](const std::string& where) {
        Command c{Action::browseSounds};
        c.text = where;
        api.submit(c);
    };
    if (!s.files.open) ImGui::CloseCurrentPopup();
    if (!s.files.folder.empty()) {
        if (xh::button(t("film.up", "Up"))) browse(s.files.parent);
        ImGui::SameLine();
        ImGui::TextUnformatted(s.files.folder.c_str());
    } else ImGui::TextUnformatted(t("film.places", "Where is the song?"));
    ImGui::BeginChild("##files", {0, -ImGui::GetFrameHeightWithSpacing() * 2}, ImGuiChildFlags_NavFlattened);
    for (std::size_t i = 0; i < s.files.rows.size(); ++i) {
        const auto& r = s.files.rows[i];
        ImGui::PushID(int(i));
        const auto line = (r.isFolder ? "> " : "") + r.name;
        if (xh::row("##file", false, line.c_str(), nullptr, nullptr, 0, r.isFolder ? gold : paper)) {
            if (r.isFolder) browse(r.path);
            else {
                musicFolder_ = s.files.folder;
                Command c{Action::addMusic, 0, 0, 0., {}, s.activeProject, 0};
                c.text = r.path;
                api.submit(c);
            }
        }
        ImGui::PopID();
    }
    if (s.files.rows.empty()) ImGui::TextUnformatted(t("film.no_songs", "No songs in this folder."));
    ImGui::EndChild();
    ImGui::TextDisabled("%s", t("film.kinds", "MP3, WAV, FLAC or OGG"));
    if (xh::button(t("help.cancel", "Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
        api.submit({Action::closeBrowser});
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
}
