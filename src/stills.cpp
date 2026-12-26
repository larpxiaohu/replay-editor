// SPDX-License-Identifier: GPL-3.0-only
#include "replay/stills.hpp"
#include "replay/movies.hpp"
#include "overlay/cue_composition.hpp"
#include "overlay/fonts.hpp"
#include "picture/track.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <system_error>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace replay::stills {
namespace fs = std::filesystem;

namespace {

bool fail(std::string& error, const std::string& message) {
    error = message;
    return false;
}

float srgb_decode(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float srgb_encode(float v) {
    v = std::clamp(v, 0.f, 1.f);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
}

const std::array<float, 256>& srgb_lut() {
    static const auto lut = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) t[i] = srgb_decode(static_cast<float>(i) / 255.f);
        return t;
    }();
    return lut;
}

std::uint8_t linear_to_byte(float lin) {
    const long v = std::lround(srgb_encode(lin) * 255.f);
    return static_cast<std::uint8_t>(std::clamp(v, 0l, 255l));
}

// The same typefaces as the preview and the film, drawn without a card. Letters
// are made at the size asked for, when they are asked for.
struct CpuFont {
    std::shared_ptr<const overlay::fonts::Faces> faces = overlay::fonts::current();
    ImFontAtlas atlas;
    ImFont* font{};

    CpuFont() {
        atlas.TexDesiredFormat = ImTextureFormat_Alpha8;
        atlas.RendererHasTextures = true; // letters by need, none ahead
        if (faces) font = overlay::fonts::add_to(atlas, *faces);
        if (!font) font = atlas.AddFontDefault();
    }
};

// Of one thread at a time (`font_mutex`). Made anew for other typefaces, and
// when many sizes have left a row of outgrown textures behind.
CpuFont& cpu_font() {
    static std::unique_ptr<CpuFont> instance;
    if (!instance || instance->faces != overlay::fonts::current() || instance->atlas.TexList.Size > 6)
        instance = std::make_unique<CpuFont>();
    return *instance;
}

std::uint32_t next_utf8(const char*& p, const char* end) {
    const auto c = static_cast<unsigned char>(*p++);
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && p < end) {
        const auto c1 = static_cast<unsigned char>(*p++);
        return ((c & 0x1Fu) << 6) | (c1 & 0x3Fu);
    }
    if ((c & 0xF0) == 0xE0 && p + 1 < end) {
        const auto c1 = static_cast<unsigned char>(*p++);
        const auto c2 = static_cast<unsigned char>(*p++);
        return ((c & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
    }
    if ((c & 0xF8) == 0xF0 && p + 2 < end) {
        p += 3;
        return 0xFFFD; // beyond what the atlas can name, as in the preview
    }
    return '?';
}

void blend_pixel_linear(std::uint8_t* px, float sr, float sg, float sb, float sa,
                        const std::array<float, 256>& lut) {
    if (sa <= 0.f) return;
    const float inv = 1.f - sa;
    px[0] = linear_to_byte(lut[px[0]] * inv + sr * sa);
    px[1] = linear_to_byte(lut[px[1]] * inv + sg * sa);
    px[2] = linear_to_byte(lut[px[2]] * inv + sb * sa);
    px[3] = 255;
}

void draw_text_cue(std::vector<std::uint8_t>& rgba, unsigned width, unsigned height,
                   const overlay::TextCue& cue, float cue_alpha, const std::array<float, 256>& lut,
                   const overlay::Visible& visible) {
    static std::mutex font_mutex;
    std::lock_guard lock(font_mutex);
    auto& f = cpu_font();
    if (!f.font) return;

    const float base_a = static_cast<float>((cue.rgba >> 24) & 0xff) / 255.f * cue_alpha;
    if (base_a <= 0.f) return;
    const float sr = lut[cue.rgba & 0xff];
    const float sg = lut[(cue.rgba >> 8) & 0xff];
    const float sb = lut[(cue.rgba >> 16) & 0xff];

    // Optional full-screen card behind the text.
    const float card_a = static_cast<float>((cue.card_rgba >> 24) & 0xff) / 255.f * cue_alpha;
    if (card_a > 0.f) {
        const float cr = lut[cue.card_rgba & 0xff];
        const float cg = lut[(cue.card_rgba >> 8) & 0xff];
        const float cb = lut[(cue.card_rgba >> 16) & 0xff];
        for (size_t i = 0; i < rgba.size(); i += 4)
            blend_pixel_linear(rgba.data() + i, cr, cg, cb, card_a, lut);
    }

    const float font_size = std::clamp(cue.height * static_cast<float>(height), 1.f, 512.f);
    ImFontBaked* const baked = f.font->GetFontBaked(font_size);
    if (!baked) return;
    const float scale = font_size / std::max(1.f, baked->Size);
    // All letters first: a new one may move the others in the texture.
    for (const char *p = cue.text.data(), *end = p + cue.text.size(); p < end;)
        if (const std::uint32_t cp = next_utf8(p, end); cp != '\r' && cp != '\n')
            baked->FindGlyph(static_cast<ImWchar>(cp));
    const ImTextureData* const texture = f.atlas.TexData;
    if (!texture || !texture->Pixels || texture->BytesPerPixel != 1) return;
    const unsigned char* const alpha = texture->Pixels;
    const int tex_w = texture->Width, tex_h = texture->Height;

    auto measure_width = [&]() -> float {
        float maxW = 0.f, curW = 0.f;
        const char* p = cue.text.data();
        const char* end = p + cue.text.size();
        while (p < end) {
            const std::uint32_t cp = next_utf8(p, end);
            if (cp == '\r') continue;
            if (cp == '\n') { maxW = std::max(maxW, curW); curW = 0.f; continue; }
            if (const ImFontGlyph* g = baked->FindGlyph(static_cast<ImWchar>(cp)))
                curW += g->AdvanceX * scale;
        }
        return std::max(maxW, curW);
    };

    float start_x = cue.x * static_cast<float>(width);
    const float textW = measure_width();
    if (cue.align == 1 || cue.align == 2) start_x -= (cue.align == 1 ? textW * 0.5f : textW);
    const float textH = font_size * static_cast<float>(1 + std::count(cue.text.begin(), cue.text.end(), '\n'));
    const auto place = overlay::text_place(visible, static_cast<float>(width), static_cast<float>(height),
                                           start_x, cue.y * static_cast<float>(height), textW, textH);
    start_x = place.x;

    auto render_pass = [&](float offsetX, float offsetY, float pr, float pg, float pb, float pa) {
        float pen_x = start_x + offsetX;
        float pen_y = place.y + offsetY;
        const char* p = cue.text.data();
        const char* end = p + cue.text.size();
        while (p < end) {
            const std::uint32_t cp = next_utf8(p, end);
            if (cp == '\r') continue;
            if (cp == '\n') {
                pen_x = start_x + offsetX;
                pen_y += font_size;
                continue;
            }
            const ImFontGlyph* glyph = baked->FindGlyph(static_cast<ImWchar>(cp));
            if (!glyph) continue;
            if (glyph->Visible) {
                const float x0 = pen_x + glyph->X0 * scale;
                const float y0 = pen_y + glyph->Y0 * scale;
                const float x1 = pen_x + glyph->X1 * scale;
                const float y1 = pen_y + glyph->Y1 * scale;
                const int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
                const int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
                const int ix1 = std::min(static_cast<int>(width), static_cast<int>(std::ceil(x1)));
                const int iy1 = std::min(static_cast<int>(height), static_cast<int>(std::ceil(y1)));
                const float gw = std::max(1e-4f, x1 - x0);
                const float gh = std::max(1e-4f, y1 - y0);
                for (int y = iy0; y < iy1; ++y) {
                    const float v = glyph->V0 + ((static_cast<float>(y) + 0.5f - y0) / gh) * (glyph->V1 - glyph->V0);
                    const int ty = std::clamp(static_cast<int>(v * tex_h), 0, tex_h - 1);
                    for (int x = ix0; x < ix1; ++x) {
                        const float u = glyph->U0 + ((static_cast<float>(x) + 0.5f - x0) / gw) * (glyph->U1 - glyph->U0);
                        const int tx = std::clamp(static_cast<int>(u * tex_w), 0, tex_w - 1);
                        const float ga = static_cast<float>(alpha[ty * tex_w + tx]) / 255.f;
                        if (ga <= 0.f) continue;
                        blend_pixel_linear(rgba.data() + (static_cast<size_t>(y) * width + x) * 4,
                                           pr, pg, pb, pa * ga, lut);
                    }
                }
            }
            pen_x += glyph->AdvanceX * scale;
        }
    };

    if (cue.shadow) {
        const float off = std::max(1.f, font_size * 0.05f);
        render_pass(off, off, 0.f, 0.f, 0.f, (200.f / 255.f) * cue_alpha);
    }
    render_pass(0.f, 0.f, sr, sg, sb, base_a);
}

bool load_picture_clip(const fs::path& file, format::Clip& clip_out, picture::Clip& pic_out,
                       std::string& error) {
    if (!format::load(file, clip_out, error)) return false;
    for (const auto& track : clip_out.tracks) {
        if (track.tag != picture::Clip::tag) continue;
        if (auto parsed = picture::Clip::parse(track)) {
            pic_out = std::move(*parsed);
            return true;
        }
    }
    return fail(error, "Selected clip has no readable picture track");
}

bool sample_to_canvas(const picture::Clip& pic, std::uint64_t source_us,
                      unsigned canvas_w, unsigned canvas_h, std::vector<std::uint8_t>& output,
                      std::string& error) {
    const auto ft = pic.frame_time(source_us);
    if (!ft) return fail(error, "No recorded picture at playhead");
    const auto window = pic.sample(source_us);
    const std::uint8_t* pixels = window ? window->sample(source_us) : nullptr;
    const unsigned w = pic.width(), h = pic.height();
    if (!pixels || !w || !h) return fail(error, "Failed to decode recorded picture frame");
    if (w == canvas_w && h == canvas_h) {
        output.assign(pixels, pixels + static_cast<size_t>(canvas_w) * canvas_h * 4);
        return true;
    }
    output.assign(static_cast<size_t>(canvas_w) * canvas_h * 4, 0);
    for (size_t i = 3; i < output.size(); i += 4) output[i] = 255;
    const unsigned fit_w = std::max(1u, std::min(canvas_w, static_cast<unsigned>(
        static_cast<std::uint64_t>(w) * canvas_h / h)));
    const unsigned fit_h = std::max(1u, std::min(canvas_h, static_cast<unsigned>(
        static_cast<std::uint64_t>(h) * canvas_w / w)));
    for (unsigned y = 0; y < fit_h; ++y) {
        const auto* row = pixels + static_cast<size_t>(y * h / fit_h) * w * 4;
        auto* dst = output.data() + (static_cast<size_t>(y + (canvas_h - fit_h) / 2) * canvas_w +
                                     (canvas_w - fit_w) / 2) * 4;
        for (unsigned x = 0; x < fit_w; ++x)
            std::memcpy(dst + x * 4, row + static_cast<size_t>(x * w / fit_w) * 4, 4);
    }
    return true;
}

std::wstring sanitize_stem(const std::string& utf8) {
    std::wstring raw = fs::u8path(utf8).stem().wstring();
    std::wstring clean;
    clean.reserve(raw.size());
    for (wchar_t ch : raw) {
        const bool ok = (ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'Z') ||
                        (ch >= L'a' && ch <= L'z') || ch == L'-' || ch == L'_';
        clean.push_back(ok ? ch : L'_');
    }
    if (clean.size() > 48) clean.resize(48);
    if (clean.empty()) clean = L"Frame";
    return clean;
}

fs::path find_clip_path(const fs::path& clips_dir, const replay_editor::ui::Snapshot& snapshot,
                        replay_editor::ui::Id clip_id, std::string& stem_utf8) {
    for (const auto& c : snapshot.clips) {
        if (c.id != clip_id) continue;
        const auto file = fs::u8path(c.name);
        if (file != file.filename() || _wcsicmp(file.extension().c_str(), L".vclip") != 0)
            return {};
        stem_utf8 = c.name;
        return clips_dir / file;
    }
    return {};
}

} // namespace

void compose_cues(std::vector<std::uint8_t>& rgba, unsigned width, unsigned height,
                  const std::vector<format::Cue>& cues, std::uint64_t source_us,
                  const std::vector<std::uint8_t>* incoming_rgba, const overlay::Visible& visible) {
    if (cues.empty() || !width || !height ||
        rgba.size() != static_cast<size_t>(width) * height * 4)
        return;
    const auto content = overlay::cue_composition(cues, source_us);
    if (content.transitions.empty() && content.text.empty()) return;

    const auto& lut = srgb_lut();
    if (!content.transitions.empty()) {
        const auto& tr = content.transitions.front();
        if (tr.end_us > tr.begin_us) {
            const float progress = static_cast<float>(std::clamp(
                static_cast<double>(source_us - tr.begin_us) /
                    static_cast<double>(tr.end_us - tr.begin_us),
                0.0, 1.0));
            if (tr.kind == overlay::TransitionKind::Dissolve) {
                if (incoming_rgba && incoming_rgba->size() == rgba.size() && progress > 0.f) {
                    const float inv = 1.f - progress;
                    const auto* in = incoming_rgba->data();
                    for (size_t i = 0; i < rgba.size(); i += 4) {
                        rgba[i + 0] = linear_to_byte(lut[rgba[i + 0]] * inv + lut[in[i + 0]] * progress);
                        rgba[i + 1] = linear_to_byte(lut[rgba[i + 1]] * inv + lut[in[i + 1]] * progress);
                        rgba[i + 2] = linear_to_byte(lut[rgba[i + 2]] * inv + lut[in[i + 2]] * progress);
                        rgba[i + 3] = 255;
                    }
                }
            } else if (tr.kind == overlay::TransitionKind::ToBlack || tr.kind == overlay::TransitionKind::FromBlack ||
                       tr.kind == overlay::TransitionKind::ToWhite || tr.kind == overlay::TransitionKind::FromWhite ||
                       tr.kind == overlay::TransitionKind::DipToBlack || tr.kind == overlay::TransitionKind::DipToWhite) {
                const bool white = tr.kind == overlay::TransitionKind::ToWhite ||
                                   tr.kind == overlay::TransitionKind::FromWhite ||
                                   tr.kind == overlay::TransitionKind::DipToWhite;
                float alpha = 0.f;
                if (tr.kind == overlay::TransitionKind::DipToBlack || tr.kind == overlay::TransitionKind::DipToWhite) {
                    alpha = progress <= 0.5f ? (progress * 2.f) : ((1.f - progress) * 2.f);
                } else {
                    const bool from = tr.kind == overlay::TransitionKind::FromWhite ||
                                      tr.kind == overlay::TransitionKind::FromBlack;
                    alpha = from ? (1.f - progress) : progress;
                }
                alpha = std::clamp(alpha, 0.f, 1.f);
                const float inv = 1.f - alpha;
                const float target = white ? alpha : 0.f;
                for (size_t i = 0; i < rgba.size(); i += 4) {
                    rgba[i + 0] = linear_to_byte(lut[rgba[i + 0]] * inv + target);
                    rgba[i + 1] = linear_to_byte(lut[rgba[i + 1]] * inv + target);
                    rgba[i + 2] = linear_to_byte(lut[rgba[i + 2]] * inv + target);
                    rgba[i + 3] = 255;
                }
            } else if (tr.kind == overlay::TransitionKind::WipeLeft || tr.kind == overlay::TransitionKind::WipeRight ||
                       tr.kind == overlay::TransitionKind::WipeUp || tr.kind == overlay::TransitionKind::WipeDown) {
                const bool hasIn = incoming_rgba && incoming_rgba->size() == rgba.size();
                const unsigned cutX = static_cast<unsigned>(std::lround(progress * static_cast<float>(width)));
                const unsigned cutY = static_cast<unsigned>(std::lround(progress * static_cast<float>(height)));
                for (unsigned y = 0; y < height; ++y) {
                    for (unsigned x = 0; x < width; ++x) {
                        bool revealed = false;
                        if (tr.kind == overlay::TransitionKind::WipeLeft) revealed = (x >= width - cutX);
                        else if (tr.kind == overlay::TransitionKind::WipeRight) revealed = (x < cutX);
                        else if (tr.kind == overlay::TransitionKind::WipeUp) revealed = (y >= height - cutY);
                        else revealed = (y < cutY);
                        if (hasIn) {
                            if (!revealed) continue;
                            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
                            std::memcpy(rgba.data() + idx, incoming_rgba->data() + idx, 4);
                        } else {
                            // Single-shot wipe reveals the current shot from black: mask the not-yet-revealed complement.
                            if (revealed) continue;
                            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
                            rgba[idx + 0] = rgba[idx + 1] = rgba[idx + 2] = 0;
                            rgba[idx + 3] = 255;
                        }
                    }
                }
            } else if (tr.kind == overlay::TransitionKind::IrisIn || tr.kind == overlay::TransitionKind::IrisOut) {
                const float open = tr.kind == overlay::TransitionKind::IrisIn ? progress : (1.f - progress);
                const float cx = static_cast<float>(width) * 0.5f;
                const float cy = static_cast<float>(height) * 0.5f;
                const float r = std::hypot(cx, cy) * open;
                const float r2 = r * r;
                for (unsigned y = 0; y < height; ++y) {
                    const float dy = static_cast<float>(y) + 0.5f - cy;
                    for (unsigned x = 0; x < width; ++x) {
                        const float dx = static_cast<float>(x) + 0.5f - cx;
                        if (dx * dx + dy * dy > r2) {
                            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
                            rgba[idx + 0] = rgba[idx + 1] = rgba[idx + 2] = 0;
                            rgba[idx + 3] = 255;
                        }
                    }
                }
            } else if (tr.kind == overlay::TransitionKind::LetterboxIn) {
                const unsigned barH = static_cast<unsigned>(std::lround(static_cast<float>(height) * 0.14f * progress));
                for (unsigned y = 0; y < height; ++y) {
                    if (y < barH || y >= height - barH) {
                        auto* row = rgba.data() + static_cast<size_t>(y) * width * 4;
                        for (unsigned x = 0; x < width; ++x) {
                            row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = 0;
                            row[x * 4 + 3] = 255;
                        }
                    }
                }
            }
        }
    }

    for (const auto& cue : content.text) {
        if (source_us < cue.begin_us || source_us >= cue.end_us) continue;
        const double in = cue.fade_in_us ? static_cast<double>(source_us - cue.begin_us) / cue.fade_in_us : 1.0;
        const double out = cue.fade_out_us ? static_cast<double>(cue.end_us - source_us) / cue.fade_out_us : 1.0;
        const float alpha = static_cast<float>(std::min({1.0, in, out}));
        if (alpha > 0.f) draw_text_cue(rgba, width, height, cue, alpha, lut, visible);
    }
}

void apply_grade(std::vector<std::uint8_t>& rgba, fx::Grade grade) {
    if (!fx::gradeNeedsLut(grade))
        return;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const auto graded = fx::gradeColor(
            {static_cast<float>(rgba[i + 0]) / 255.f,
             static_cast<float>(rgba[i + 1]) / 255.f,
             static_cast<float>(rgba[i + 2]) / 255.f},
            grade);
        rgba[i + 0] = static_cast<std::uint8_t>(std::clamp(std::lround(graded[0] * 255.f), 0l, 255l));
        rgba[i + 1] = static_cast<std::uint8_t>(std::clamp(std::lround(graded[1] * 255.f), 0l, 255l));
        rgba[i + 2] = static_cast<std::uint8_t>(std::clamp(std::lround(graded[2] * 255.f), 0l, 255l));
        rgba[i + 3] = 255;
    }
}

fx::Grade grade_picture(std::vector<std::uint8_t>& rgba, fx::Grade grade) {
    apply_grade(rgba, grade);
    fx::Grade rest;
    rest.vignette = grade.vignette;
    return rest;
}

bool save_rgba_still(const fs::path& stills_dir, const std::string& label_name,
                     std::vector<std::uint8_t>& rgba, unsigned width, unsigned height,
                     fx::Grade grade, Result& out, std::string& error) try {
    out = {};
    if (stills_dir.empty())
        return fail(error, "Missing still output directory");
    if (!width || !height || rgba.size() != static_cast<size_t>(width) * height * 4)
        return fail(error, "Invalid still frame buffer");

    apply_grade(rgba, grade);
    if (std::isfinite(grade.vignette) && grade.vignette > 1e-4f) {
        const float v = std::clamp(grade.vignette, 0.f, 1.f);
        const float cx = static_cast<float>(width) * 0.5f;
        const float cy = static_cast<float>(height) * 0.5f;
        const float invR2 = 1.f / std::max(1.f, cx * cx + cy * cy);
        for (unsigned y = 0; y < height; ++y) {
            const float dy = static_cast<float>(y) + 0.5f - cy;
            for (unsigned x = 0; x < width; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - cx;
                const float d2 = (dx * dx + dy * dy) * invR2;
                const float gain = std::clamp(1.f - v * 0.85f * d2, 0.1f, 1.f);
                const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
                rgba[idx + 0] = static_cast<std::uint8_t>(std::lround(rgba[idx + 0] * gain));
                rgba[idx + 1] = static_cast<std::uint8_t>(std::lround(rgba[idx + 1] * gain));
                rgba[idx + 2] = static_cast<std::uint8_t>(std::lround(rgba[idx + 2] * gain));
            }
        }
    }

    std::error_code ec;
    fs::create_directories(stills_dir, ec);
    if (ec) return fail(error, "Could not create stills directory: " + ec.message());

    static std::atomic<std::uint64_t> sequence{};
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const std::uint64_t stamp = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const std::wstring stem = sanitize_stem(label_name);
    fs::path dest;
    do {
        dest = stills_dir / (L"Still-" + stem + L"-" + std::to_wstring(stamp) + L"-" +
                             std::to_wstring(sequence.fetch_add(1)) + L".png");
    } while (fs::exists(dest, ec));

    if (!movies::write_png(dest, rgba.data(), width, height, error)) return false;
    out = {dest, width, height};
    error.clear();
    return true;
} catch (const std::exception& e) {
    return fail(error, e.what());
}

bool save_still(const fs::path& clips_dir, const fs::path& stills_dir,
                const replay_editor::ui::Snapshot& snapshot, Result& out, std::string& error) try {
    out = {};
    if (clips_dir.empty() || stills_dir.empty())
        return fail(error, "Missing clip or still output directory");

    unsigned canvas_w = 0, canvas_h = 0;
    std::vector<std::uint8_t> rgba;
    std::vector<std::uint8_t> incoming;
    std::vector<format::Cue> cues;
    std::uint64_t source_us = 0;
    std::string label_name;

    if (snapshot.activeProject && !snapshot.segments.empty()) {
        // Canvas size follows segment 0, matching recorded project export.
        std::string first_name;
        const auto first_path = find_clip_path(clips_dir, snapshot, snapshot.segments.front().clip, first_name);
        if (first_path.empty()) return fail(error, "First project clip is missing");
        format::Clip first_clip;
        picture::Clip first_pic;
        if (!load_picture_clip(first_path, first_clip, first_pic, error)) return false;
        canvas_w = first_pic.width();
        canvas_h = first_pic.height();

        size_t seg_idx = 0;
        if (snapshot.activeSegment) {
            for (size_t i = 0; i < snapshot.segments.size(); ++i) {
                if (snapshot.segments[i].id == snapshot.activeSegment) {
                    seg_idx = i;
                    break;
                }
            }
        }
        const auto& seg = snapshot.segments[seg_idx];
        const double first_s = std::max(0.0, seg.inSeconds);
        const double last_s = std::max(first_s, seg.outSeconds);
        const double target_s = (snapshot.activeSegment && seg.id == snapshot.activeSegment)
                                    ? std::clamp(std::isfinite(snapshot.playheadSeconds) ? snapshot.playheadSeconds : first_s,
                                                 first_s, last_s)
                                    : first_s;
        source_us = static_cast<std::uint64_t>(std::llround(target_s * 1e6));

        format::Clip seg_clip;
        picture::Clip seg_pic;
        if (seg_idx == 0) {
            seg_clip = std::move(first_clip);
            seg_pic = std::move(first_pic);
            label_name = first_name;
        } else {
            const auto seg_path = find_clip_path(clips_dir, snapshot, seg.clip, label_name);
            if (seg_path.empty()) return fail(error, "Active project segment clip is missing");
            if (!load_picture_clip(seg_path, seg_clip, seg_pic, error)) return false;
        }
        for (const auto& p : snapshot.projects) {
            if (p.id == snapshot.activeProject && !p.name.empty()) {
                label_name = p.name;
                break;
            }
        }

        if (!sample_to_canvas(seg_pic, source_us, canvas_w, canvas_h, rgba, error)) return false;
        if (snapshot.activeSegment && seg.id == snapshot.activeSegment) {
            cues = snapshot.cues;
        } else if (!snapshot.projectDocument || seg_idx >= snapshot.projectDocument->clips.size() ||
                   !format::read_cues(snapshot.projectDocument->clips[seg_idx].edits, cues)) {
            format::read_cues(seg_clip.tracks, cues);
        }

        // Sample the following segment's opening frame if a dissolve is active here.
        const auto active_comp = overlay::cue_composition(cues, source_us);
        if (!active_comp.transitions.empty() &&
            active_comp.transitions.front().kind == overlay::TransitionKind::Dissolve &&
            seg_idx + 1 < snapshot.segments.size()) {
            std::string next_name;
            const auto& next_seg = snapshot.segments[seg_idx + 1];
            const auto next_path = find_clip_path(clips_dir, snapshot, next_seg.clip, next_name);
            if (!next_path.empty()) {
                format::Clip next_clip;
                picture::Clip next_pic;
                std::string ignored;
                if (load_picture_clip(next_path, next_clip, next_pic, ignored)) {
                    const auto next_us = static_cast<std::uint64_t>(std::llround(std::max(0.0, next_seg.inSeconds) * 1e6));
                    if (!sample_to_canvas(next_pic, next_us, canvas_w, canvas_h, incoming, ignored))
                        incoming.clear();
                }
            }
        }
    } else if (snapshot.activeClip) {
        const auto clip_path = find_clip_path(clips_dir, snapshot, snapshot.activeClip, label_name);
        if (clip_path.empty()) return fail(error, "Active clip file is missing");
        format::Clip clip;
        picture::Clip pic;
        if (!load_picture_clip(clip_path, clip, pic, error)) return false;
        canvas_w = pic.width();
        canvas_h = pic.height();
        const double clip_end = static_cast<double>(clip.duration_ms) * 0.001;
        const double first_s = std::clamp(std::isfinite(snapshot.trimStartSeconds) ? snapshot.trimStartSeconds : 0.0,
                                          0.0, clip_end);
        const double last_s = snapshot.trimEndSeconds < 0.0
                                  ? clip_end
                                  : std::clamp(snapshot.trimEndSeconds, first_s, clip_end);
        const double target_s = std::clamp(std::isfinite(snapshot.playheadSeconds) ? snapshot.playheadSeconds : first_s,
                                           first_s, last_s);
        source_us = static_cast<std::uint64_t>(std::llround(target_s * 1e6));
        if (!sample_to_canvas(pic, source_us, canvas_w, canvas_h, rgba, error)) return false;
        cues = snapshot.cues;
    } else {
        return fail(error, "Open a clip or project before saving a still");
    }

    const auto rest = grade_picture(rgba, snapshot.exportGrade);
    grade_picture(incoming, snapshot.exportGrade);
    compose_cues(rgba, canvas_w, canvas_h, cues, source_us, incoming.empty() ? nullptr : &incoming);
    return save_rgba_still(stills_dir, label_name, rgba, canvas_w, canvas_h, rest, out, error);
} catch (const std::exception& e) {
    return fail(error, e.what());
}

} // namespace replay::stills
