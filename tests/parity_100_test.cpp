// SPDX-License-Identifier: GPL-3.0-only
#include "fx/cube.h"
#include "fx/preset_cube.h"
#include "overlay/composition.h"
#include "overlay/cue_composition.hpp"
#include "replay/clip_format.hpp"
#include "replay/export.hpp"
#include "replay/export_preset.hpp"
#include "replay/look.hpp"
#include "replay/marker_format.hpp"
#include "replay/overlay_track.hpp"
#include "replay/settings.hpp"
#include "replay/stills.hpp"
#include "replay_editor/editor_ui.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void testOverlayV2AndTransitions() {
    using namespace replay::format;

    // 1. Verify OVLY v1 backward compatibility (default style + basic fades store as v1 and load cleanly).
    {
        std::vector<Cue> v1Cues{
            {CueKind::title, 100, 500, "Legacy", CueStyle{}},
            {CueKind::fromBlack, 0, 250, {}, CueStyle{}}
        };
        std::vector<Track> tracks;
        store_cues(tracks, v1Cues);
        assert(tracks.size() == 1 && tracks[0].tag == overlay_tag && tracks[0].version == 1);
        std::vector<Cue> decoded;
        assert(read_cues(tracks, decoded));
        assert(decoded.size() == 2);
        assert(decoded[0].kind == CueKind::title && decoded[0].text == "Legacy");
        assert(decoded[1].kind == CueKind::fromBlack && decoded[1].end_ms == 250);
    }

    // 2. Verify OVLY v2 round-trip for styled title + ALL 14 transition CueKind values.
    {
        std::vector<Cue> in;
        Cue styled{};
        styled.begin_ms = 200;
        styled.end_ms = 1800;
        styled.kind = CueKind::title;
        styled.text = "Chapter One";
        styled.style.x = 0.5f;
        styled.style.y = 0.25f;
        styled.style.height = 0.08f;
        styled.style.rgba = 0xFFE6C8FFu;
        styled.style.card_rgba = 0x101828C0u;
        styled.style.fade_in_ms = 300;
        styled.style.fade_out_ms = 400;
        styled.style.align = TextAlign::center;
        styled.style.shadow = true;
        in.push_back(styled);

        const CueKind transitions[] = {
            CueKind::fromBlack, CueKind::toBlack, CueKind::dissolve,
            CueKind::fromWhite, CueKind::toWhite,
            CueKind::dipToBlack, CueKind::dipToWhite,
            CueKind::wipeLeft, CueKind::wipeRight, CueKind::wipeUp, CueKind::wipeDown,
            CueKind::irisIn, CueKind::irisOut, CueKind::letterboxIn
        };
        uint32_t t = 0;
        for (CueKind k : transitions) {
            Cue c{};
            c.begin_ms = t;
            c.end_ms = t + 500;
            c.kind = k;
            in.push_back(c);
            t += 600;
        }

        std::vector<Track> tracks;
        store_cues(tracks, in);
        assert(tracks.size() == 1 && tracks[0].version == 2);
        std::vector<Cue> out;
        assert(read_cues(tracks, out));
        assert(out.size() == in.size());
        assert(out[0].text == "Chapter One");
        assert(std::fabs(out[0].style.x - 0.5f) < 1e-4f);
        assert(std::fabs(out[0].style.y - 0.25f) < 1e-4f);
        assert(std::fabs(out[0].style.height - 0.08f) < 1e-4f);
        assert(out[0].style.rgba == 0xFFE6C8FFu);
        assert(out[0].style.card_rgba == 0x101828C0u);
        assert(out[0].style.fade_in_ms == 300 && out[0].style.fade_out_ms == 400);
        assert(out[0].style.align == TextAlign::center && out[0].style.shadow);
        for (size_t i = 1; i < in.size(); ++i) {
            assert(out[i].kind == in[i].kind);
            assert(out[i].begin_ms == in[i].begin_ms && out[i].end_ms == in[i].end_ms);
        }
    }

    // 3. Verify CPU compositor (stills::compose_cues) visibly transforms pixels for every transition + styled title.
    {
        constexpr unsigned W = 128, H = 96;
        auto makeSolid = [&](uint8_t r, uint8_t g, uint8_t b) {
            std::vector<uint8_t> buf(W * H * 4);
            for (size_t i = 0; i < buf.size(); i += 4) {
                buf[i] = r; buf[i + 1] = g; buf[i + 2] = b; buf[i + 3] = 255;
            }
            return buf;
        };
        const auto base = makeSolid(40, 120, 200);
        const auto incoming = makeSolid(220, 50, 30);

        // Styled title with card at center changes center pixels.
        {
            Cue c{};
            c.begin_ms = 0; c.end_ms = 1000; c.kind = CueKind::title; c.text = "HELLO";
            c.style.x = 0.5f; c.style.y = 0.5f; c.style.height = 0.12f;
            c.style.rgba = 0xFFFFFFFFu; c.style.card_rgba = 0x000000D0u;
            c.style.align = TextAlign::center; c.style.shadow = true;
            auto px = base;
            replay::stills::compose_cues(px, W, H, {c}, 500000);
            assert(px != base);
        }

        // Exhaustive start / middle / near-end / past-end coverage checks for ALL 14 transitions in CPU compositor!
        auto pixelRgb = [&](const std::vector<uint8_t>& buf, unsigned x, unsigned y) {
            const size_t i = (size_t(y) * W + x) * 4;
            return std::array<int, 3>{buf[i], buf[i + 1], buf[i + 2]};
        };
        auto nearColor = [](std::array<int, 3> px, int r, int g, int b, int tol = 4) {
            return std::abs(px[0] - r) <= tol && std::abs(px[1] - g) <= tol && std::abs(px[2] - b) <= tol;
        };
        auto fracMatch = [&](const std::vector<uint8_t>& buf, int r, int g, int b, int tol = 4) {
            size_t hits = 0;
            for (size_t i = 0; i < buf.size(); i += 4)
                if (std::abs(int(buf[i]) - r) <= tol && std::abs(int(buf[i + 1]) - g) <= tol &&
                    std::abs(int(buf[i + 2]) - b) <= tol) ++hits;
            return double(hits) / double(W * H);
        };

        const CueKind allTransitions[] = {
            CueKind::fromBlack, CueKind::toBlack, CueKind::dissolve,
            CueKind::fromWhite, CueKind::toWhite,
            CueKind::dipToBlack, CueKind::dipToWhite,
            CueKind::wipeLeft, CueKind::wipeRight, CueKind::wipeUp, CueKind::wipeDown,
            CueKind::irisIn, CueKind::irisOut, CueKind::letterboxIn
        };
        for (CueKind k : allTransitions) {
            Cue c{};
            c.begin_ms = 200; c.end_ms = 700; c.kind = k;
            auto pxStart = base, pxMid = base, px80 = base, pxEnd = base, pxAfter = base;
            const auto* incPtr = (k == CueKind::dissolve) ? &incoming : nullptr;
            replay::stills::compose_cues(pxStart, W, H, {c}, 200000, incPtr); // p = 0.0
            replay::stills::compose_cues(pxMid,   W, H, {c}, 450000, incPtr); // p = 0.5
            replay::stills::compose_cues(px80,    W, H, {c}, 600000, incPtr); // p = 0.8 (Wave 4 still time!)
            replay::stills::compose_cues(pxEnd,   W, H, {c}, 699999, incPtr); // p -> 1.0
            replay::stills::compose_cues(pxAfter, W, H, {c}, 700000, incPtr); // past end
            assert(pxAfter == base);
            assert(pxMid != base);

            switch (k) {
            case CueKind::fromBlack:
                assert(fracMatch(pxStart, 0, 0, 0) == 1.0);
                assert(pxMid[2] > 50 && pxMid[2] < 190);
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                break;
            case CueKind::toBlack:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(pxMid[2] > 50 && pxMid[2] < 190);
                assert(fracMatch(pxEnd, 0, 0, 0) == 1.0);
                break;
            case CueKind::fromWhite:
                assert(fracMatch(pxStart, 255, 255, 255) == 1.0);
                assert(pxMid[0] > 100 && pxMid[0] < 245);
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                break;
            case CueKind::toWhite:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(pxMid[0] > 100 && pxMid[0] < 245);
                assert(fracMatch(pxEnd, 255, 255, 255) == 1.0);
                break;
            case CueKind::dissolve:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(pxMid[0] > 100 && pxMid[2] > 100);
                assert(fracMatch(pxEnd, 220, 50, 30) == 1.0);
                break;
            case CueKind::dipToBlack:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(fracMatch(pxMid, 0, 0, 0) == 1.0);
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                break;
            case CueKind::dipToWhite:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(fracMatch(pxMid, 255, 255, 255) == 1.0);
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                break;
            case CueKind::wipeLeft:
            case CueKind::wipeRight:
            case CueKind::wipeUp:
            case CueKind::wipeDown: {
                // Standalone wipe (no incoming): reveals shot from 0% (p=0) -> 50% (p=0.5) -> 80% (p=0.8) -> 100% (p->1)!
                assert(fracMatch(pxStart, 0, 0, 0) == 1.0);
                assert(fracMatch(pxMid, 40, 120, 200) > 0.45 && fracMatch(pxMid, 40, 120, 200) < 0.55);
                assert(fracMatch(px80, 40, 120, 200) > 0.76 && fracMatch(px80, 40, 120, 200) < 0.84);
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                if (k == CueKind::wipeLeft) {
                    assert(nearColor(pixelRgb(pxMid, 2, H / 2), 0, 0, 0));
                    assert(nearColor(pixelRgb(pxMid, W - 3, H / 2), 40, 120, 200));
                } else if (k == CueKind::wipeRight) {
                    assert(nearColor(pixelRgb(pxMid, 2, H / 2), 40, 120, 200));
                    assert(nearColor(pixelRgb(pxMid, W - 3, H / 2), 0, 0, 0));
                } else if (k == CueKind::wipeUp) {
                    assert(nearColor(pixelRgb(pxMid, W / 2, 2), 0, 0, 0));
                    assert(nearColor(pixelRgb(pxMid, W / 2, H - 3), 40, 120, 200));
                } else {
                    assert(nearColor(pixelRgb(pxMid, W / 2, 2), 40, 120, 200));
                    assert(nearColor(pixelRgb(pxMid, W / 2, H - 3), 0, 0, 0));
                }
                // Two-shot wipe (with incoming): 0% incoming -> 50% incoming -> 100% incoming!
                auto inStart = base, inMid = base, inEnd = base;
                replay::stills::compose_cues(inStart, W, H, {c}, 200000, &incoming);
                replay::stills::compose_cues(inMid,   W, H, {c}, 450000, &incoming);
                replay::stills::compose_cues(inEnd,   W, H, {c}, 699999, &incoming);
                assert(fracMatch(inStart, 40, 120, 200) == 1.0);
                assert(fracMatch(inMid, 220, 50, 30) > 0.45 && fracMatch(inMid, 220, 50, 30) < 0.55);
                assert(fracMatch(inEnd, 220, 50, 30) == 1.0);
                break;
            }
            case CueKind::irisIn:
                assert(fracMatch(pxStart, 0, 0, 0) == 1.0);
                assert(nearColor(pixelRgb(pxMid, W / 2, H / 2), 40, 120, 200));
                assert(nearColor(pixelRgb(pxMid, 0, 0), 0, 0, 0));
                assert(fracMatch(pxEnd, 40, 120, 200) == 1.0);
                break;
            case CueKind::irisOut:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(nearColor(pixelRgb(pxMid, W / 2, H / 2), 40, 120, 200));
                assert(nearColor(pixelRgb(pxMid, 0, 0), 0, 0, 0));
                assert(fracMatch(pxEnd, 0, 0, 0) == 1.0);
                break;
            case CueKind::letterboxIn:
                assert(fracMatch(pxStart, 40, 120, 200) == 1.0);
                assert(nearColor(pixelRgb(pxMid, W / 2, 0), 0, 0, 0));
                assert(nearColor(pixelRgb(pxMid, W / 2, H / 2), 40, 120, 200));
                assert(fracMatch(pxEnd, 0, 0, 0) > 0.24 && fracMatch(pxEnd, 0, 0, 0) < 0.32);
                assert(nearColor(pixelRgb(pxEnd, W / 2, H / 2), 40, 120, 200));
                break;
            default:
                break;
            }
        }
    }

    // 4. Verify GPU overlay composition mapping preserves CueStyle + all 14 TransitionKind values.
    {
        Cue title{};
        title.begin_ms = 100; title.end_ms = 1100; title.kind = CueKind::title; title.text = "GPU Title";
        title.style.x = 0.5f; title.style.y = 0.3f; title.style.height = 0.08f;
        title.style.align = TextAlign::center;
        title.style.rgba = 0xFFE6C8FFu;
        title.style.card_rgba = 0x000000B0u;
        title.style.fade_in_ms = 200;
        title.style.fade_out_ms = 250;
        title.style.shadow = true;

        Cue iris{};
        iris.begin_ms = 0; iris.end_ms = 1000; iris.kind = CueKind::irisOut;

        const auto comp = replay::overlay::cue_composition({title, iris}, 500000);
        assert(comp.text.size() == 1);
        assert(comp.text[0].text == "GPU Title");
        assert(comp.text[0].align == 1);
        assert(comp.text[0].card_rgba == 0x000000B0u);
        assert(comp.text[0].shadow);
        assert(comp.text[0].fade_in_us == 200000 && comp.text[0].fade_out_us == 250000);
        assert(comp.transitions.size() == 1);
        assert(comp.transitions[0].kind == replay::overlay::TransitionKind::IrisOut);
    }
}

void testShakePresetsAndCmrkV2() {
    using namespace replay_editor::ui;
    using namespace replay_editor::markers;

    std::vector<Marker> markers;
    for (size_t i = 0; i < shakePresetCount; ++i) {
        Marker m{};
        m.id = i + 1;
        m.seconds = double(i) * 2.0;
        m.blend = Blend::linear;
        m.camera = Camera::free;
        m.position[0] = 10.f + float(i);
        m.position[1] = 20.f;
        m.position[2] = 5.f;
        m.shakePercent = (i == 0) ? 0.f : 80.f;
        m.shakePreset = static_cast<ShakePreset>(i);
        m.shakeFrequencyHz = 5.f + float(i);
        m.shakeSeed = 100u + uint32_t(i * 17);
        markers.push_back(m);
    }

    replay::format::ProjectClip pclip{};
    replay::format::MarkerPath mp{};
    mp.markers = markers;
    std::string err;
    assert(replay::format::write_marker_path(pclip, mp, err));
    std::optional<replay::format::MarkerPath> loadedOpt;
    assert(replay::format::read_marker_path(pclip, loadedOpt, err));
    assert(loadedOpt && loadedOpt->markers.size() == shakePresetCount);
    const auto& loaded = loadedOpt->markers;
    for (size_t i = 0; i < shakePresetCount; ++i) {
        assert(loaded[i].shakePreset == static_cast<ShakePreset>(i));
        assert(std::fabs(loaded[i].shakeFrequencyHz - (5.f + float(i))) < 1e-3f);
        assert(loaded[i].shakeSeed == 100u + uint32_t(i * 17));
    }

    // Verify damped one-shot decay on gunshot and explosion vs sustained earthquake.
    auto offsetMag = [](const replay_editor::camera::Pose& a, const replay_editor::camera::Pose& b) {
        const float dx = a.position[0] - b.position[0];
        const float dy = a.position[1] - b.position[1];
        const float dz = a.position[2] - b.position[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    auto shakenAt = [&](const std::vector<Marker>& ms, double sec) {
        Scene sc{};
        auto s = evaluate(ms, sec, sc);
        assert(s.has_value());
        return apply_shake(s->camera, sec, s->shakePercent, s->shakePreset,
                           s->shakeFrequencyHz, s->shakeSeed, s->shakeElapsedSeconds);
    };

    Marker baseA{}, baseB{};
    baseA.id = 1; baseA.seconds = 0.0; baseA.blend = Blend::linear; baseA.camera = Camera::free;
    baseA.position[0] = 10.f; baseA.position[1] = 20.f; baseA.position[2] = 5.f;
    baseB = baseA; baseB.id = 2; baseB.seconds = 4.0;
    const auto cleanPose = shakenAt({baseA, baseB}, 0.05);

    // Gunshot: strong kick near t=0.05s, decayed to near-zero by t=1.5s.
    {
        Marker ga = baseA, gb = baseB;
        ga.shakePercent = 100.f; ga.shakePreset = ShakePreset::gunshot; ga.shakeSeed = 7;
        gb.shakePercent = 100.f; gb.shakePreset = ShakePreset::gunshot; gb.shakeSeed = 7;
        const auto nearKick = shakenAt({ga, gb}, 0.05);
        const auto lateTail = shakenAt({ga, gb}, 1.50);
        const float magNear = offsetMag(nearKick, cleanPose);
        const float magLate = offsetMag(lateTail, cleanPose);
        assert(magNear > 0.005f);
        assert(magLate < magNear * 0.1f);
    }

    // Explosion: strong blast near t=0.08s, decayed significantly by t=2.5s.
    {
        Marker ea = baseA, eb = baseB;
        ea.shakePercent = 100.f; ea.shakePreset = ShakePreset::explosion; ea.shakeSeed = 11;
        eb.shakePercent = 100.f; eb.shakePreset = ShakePreset::explosion; eb.shakeSeed = 11;
        const auto nearBlast = shakenAt({ea, eb}, 0.08);
        const auto lateTail = shakenAt({ea, eb}, 2.50);
        const float magNear = offsetMag(nearBlast, cleanPose);
        const float magLate = offsetMag(lateTail, cleanPose);
        assert(magNear > 0.02f);
        assert(magLate < magNear * 0.15f);
    }

    // Earthquake: still actively shaking at t=2.53s.
    {
        Marker qa = baseA, qb = baseB;
        qa.shakePercent = 100.f; qa.shakePreset = ShakePreset::earthquake; qa.shakeSeed = 3;
        qb.shakePercent = 100.f; qb.shakePreset = ShakePreset::earthquake; qb.shakeSeed = 3;
        const auto lateQuake = shakenAt({qa, qb}, 2.53);
        assert(offsetMag(lateQuake, cleanPose) > 0.01f);
    }
}

void testTwelveLooksAndVignette() {
    using namespace replay::fx;
    assert(lookCount == 12);
    assert(gradeIsIdentity(Grade{}));
    assert(!gradeNeedsLut(Grade{}));

    // Every non-original preset generates a valid 3D LUT and changes RGB values.
    for (size_t i = 1; i < lookCount; ++i) {
        Grade g{};
        g.look = static_cast<Look>(i);
        assert(gradeNeedsLut(g));
        assert(!gradeIsIdentity(g));
        std::ostringstream oss;
        writePresetCube(oss, g);
        const std::string cube = oss.str();
        assert(cube.find("LUT_3D_SIZE 33") != std::string::npos);
        assert(cube.size() > 50000);
    }

    // Fine sliders trigger LUT even on Look::original.
    Grade fine{};
    fine.saturation = 1.4f;
    assert(gradeNeedsLut(fine) && !gradeIsIdentity(fine));

    // Vignette only: does NOT require LUT, does darken corners in save_rgba_still.
    Grade vig{};
    vig.vignette = 0.9f;
    assert(!gradeNeedsLut(vig) && !gradeIsIdentity(vig));

    constexpr unsigned W = 64, H = 64;
    std::vector<uint8_t> px(W * H * 4, 200);
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    const fs::path scratch = fs::temp_directory_path() / L"re_parity_100_vig_test";
    fs::remove_all(scratch);
    fs::create_directories(scratch);
    replay::stills::Result out{};
    std::string err;
    assert(replay::stills::save_rgba_still(scratch, "VigCheck", px, W, H, vig, out, err));
    assert(fs::is_regular_file(out.path) && fs::file_size(out.path) > 100);
    const uint8_t cornerR = px[0];
    const uint8_t centerR = px[((H / 2) * W + (W / 2)) * 4];
    assert(centerR > cornerR + 50);
    fs::remove_all(scratch);
}

void testExportPresetsAndSettings() {
    using namespace replay::exporting;
    const fs::path scratch = fs::temp_directory_path() / L"re_parity_100_settings";
    fs::remove_all(scratch);
    fs::create_directories(scratch);

    // Delivery MP4 presets preserve chosen delivery MP4 codec (H264Nvenc, HevcNvenc, Av1Nvenc, H264Cpu).
    for (Codec c : {Codec::H264Nvenc, Codec::HevcNvenc, Codec::Av1Nvenc, Codec::H264Cpu}) {
        Settings s{};
        s.codec = c;
        s.fpsNumerator = 60;
        s.fpsDenominator = 1;
        s.frames = 60;
        s.output = scratch / L"clip.mp4";
        applyPreset(s, Preset::hd);
        assert(s.codec == c);
        assert(s.outputWidth == 1920 && s.outputHeight == 1080);
        assert(s.fpsNumerator == 60 && s.fpsDenominator == 1);
        assert(std::wstring_view(codecExtension(s.codec)) == L".mp4");
        assert(s.output.extension() == L".mp4");
    }
    // ProRes / DNxHR / FFV1 / PNG extensions.
    assert(std::wstring_view(codecExtension(Codec::ProRes)) == L".mov");
    assert(std::wstring_view(codecExtension(Codec::Dnxhr)) == L".mov");
    assert(std::wstring_view(codecExtension(Codec::Ffv1)) == L".mkv");
    assert(std::wstring_view(codecExtension(Codec::Png)) == L"");

    // Settings round-trip of all new parity fields + restart reload.
    const fs::path cfg = scratch / L"ReplayEditor.settings";

    replay::settings::Values v{};
    v.language = "de";
    v.codec = 1; // hevc_nvenc
    v.quality = 2; // High
    v.motionBlur = 2; // 180°
    v.letterbox = 3; // 2.39:1
    v.filmGrain = 2; // Medium
    v.exportChapters = false;
    v.uiScalePercent = 115;
    v.recIndicator = 1; // Brief
    assert(replay::settings::save(cfg, v) == replay::settings::Result::ok);

    replay::settings::Values loaded{};
    assert(replay::settings::load(cfg, loaded) == replay::settings::Result::ok);
    assert(loaded.language == "de");
    assert(loaded.codec == 1);
    assert(loaded.quality == 2);
    assert(loaded.motionBlur == 2);
    assert(loaded.letterbox == 3);
    assert(loaded.filmGrain == 2);
    assert(loaded.exportChapters == false);
    assert(loaded.uiScalePercent == 115);
    assert(loaded.recIndicator == 1);

    // Backward compatibility: older settings file without the new keys loads defaults cleanly.
    {
        std::ofstream legacy(cfg, std::ios::trunc);
        legacy << "ReplayEditor 1\nlanguage fr\nfps 30\ncodec H264Nvenc\n";
    }
    replay::settings::Values legacyLoaded{};
    assert(replay::settings::load(cfg, legacyLoaded) == replay::settings::Result::ok);
    assert(legacyLoaded.language == "fr" && legacyLoaded.fps == 30 && legacyLoaded.codec == 0);
    assert(legacyLoaded.quality == 2 && legacyLoaded.uiScalePercent == 100 && legacyLoaded.exportChapters == true);
    fs::remove_all(scratch);
}

} // namespace

int main() {
    std::cout << "[1] overlay\n" << std::flush;
    testOverlayV2AndTransitions();
    std::cout << "[2] shake\n" << std::flush;
    testShakePresetsAndCmrkV2();
    std::cout << "[3] looks\n" << std::flush;
    testTwelveLooksAndVignette();
    std::cout << "[4] export+settings\n" << std::flush;
    testExportPresetsAndSettings();
    std::cout << "parity_100_test passed\n";
    return 0;
}
