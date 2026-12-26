// SPDX-License-Identifier: GPL-3.0-only
#include "composition.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>

namespace replay::overlay {
namespace {
float opacity(const TextCue& cue, uint64_t time) {
    if (time < cue.begin_us || time >= cue.end_us) return 0;
    const double in = cue.fade_in_us ? double(time - cue.begin_us) / cue.fade_in_us : 1.;
    const double out = cue.fade_out_us ? double(cue.end_us - time) / cue.fade_out_us : 1.;
    return float((std::min)({1., in, out}));
}

ImU32 tint(uint32_t rgba, float opacity) {
    const auto alpha = static_cast<uint32_t>(std::lround((rgba >> 24) * opacity));
    return (rgba & 0xffffff) | (alpha << 24);
}

struct Paint {
    Overlay& renderer;
    const Composition& content;
    uint64_t time;
    IncomingPicture incoming;
    const Transition* transition{};
    float progress{};
    HRESULT result = S_OK;

    void draw() {
        auto* canvas = ImGui::GetBackgroundDrawList();
        const auto size = ImGui::GetIO().DisplaySize;
        if (transition) {
            const auto kind = transition->kind;
            if (kind == TransitionKind::Dissolve && progress > 0) {
                const auto id = renderer.texture(incoming.resource, incoming.srv);
                if (!id) { result = E_FAIL; return; }
                canvas->AddImage(id, {0,0}, size, {0,0}, {1,1}, tint(IM_COL32_WHITE, progress));
            } else if (kind == TransitionKind::ToBlack || kind == TransitionKind::FromBlack ||
                       kind == TransitionKind::ToWhite || kind == TransitionKind::FromWhite) {
                const bool white = kind == TransitionKind::ToWhite || kind == TransitionKind::FromWhite;
                const bool from = kind == TransitionKind::FromWhite || kind == TransitionKind::FromBlack;
                canvas->AddRectFilled({0,0}, size, tint(white ? IM_COL32_WHITE : IM_COL32_BLACK,
                                                        from ? 1.f - progress : progress));
            } else if (kind == TransitionKind::DipToBlack || kind == TransitionKind::DipToWhite) {
                const float alpha = progress <= 0.5f ? (progress * 2.f) : ((1.f - progress) * 2.f);
                const ImU32 color = kind == TransitionKind::DipToWhite ? IM_COL32_WHITE : IM_COL32_BLACK;
                canvas->AddRectFilled({0,0}, size, tint(color, std::clamp(alpha, 0.f, 1.f)));
            } else if (kind == TransitionKind::WipeLeft || kind == TransitionKind::WipeRight ||
                       kind == TransitionKind::WipeUp || kind == TransitionKind::WipeDown) {
                const float p = std::clamp(progress, 0.f, 1.f);
                if (incoming.resource && incoming.srv.ptr) {
                    // Two-shot wipe: reveal incoming picture in the wipe direction from p=0 (0%) to p=1 (100%).
                    ImVec2 a{0, 0}, b = size;
                    ImVec2 uv0{0, 0}, uv1{1, 1};
                    if (kind == TransitionKind::WipeLeft) { a.x = size.x * (1.f - p); uv0.x = 1.f - p; }
                    else if (kind == TransitionKind::WipeRight) { b.x = size.x * p; uv1.x = p; }
                    else if (kind == TransitionKind::WipeUp) { a.y = size.y * (1.f - p); uv0.y = 1.f - p; }
                    else { b.y = size.y * p; uv1.y = p; }
                    if (b.x > a.x && b.y > a.y) {
                        const auto id = renderer.texture(incoming.resource, incoming.srv);
                        if (!id) { result = E_FAIL; return; }
                        canvas->AddImage(id, a, b, uv0, uv1, IM_COL32_WHITE);
                    }
                } else {
                    // Single-shot wipe: reveal the current shot from black in the wipe direction.
                    // The opaque matte covers the not-yet-revealed complement and shrinks from 100% at p=0 to 0% at p=1.
                    ImVec2 a{0, 0}, b = size;
                    if (kind == TransitionKind::WipeLeft) { b.x = size.x * (1.f - p); }
                    else if (kind == TransitionKind::WipeRight) { a.x = size.x * p; }
                    else if (kind == TransitionKind::WipeUp) { b.y = size.y * (1.f - p); }
                    else { a.y = size.y * p; }
                    if (b.x > a.x && b.y > a.y) {
                        canvas->AddRectFilled(a, b, IM_COL32_BLACK);
                    }
                }
            } else if (kind == TransitionKind::IrisIn || kind == TransitionKind::IrisOut) {
                const float open = kind == TransitionKind::IrisIn ? std::clamp(progress, 0.f, 1.f)
                                                                  : (1.f - std::clamp(progress, 0.f, 1.f));
                const float cx = size.x * 0.5f, cy = size.y * 0.5f;
                const float maxR = std::hypot(cx, cy);
                const float r = maxR * open;
                if (r < 1.f) {
                    canvas->AddRectFilled({0,0}, size, IM_COL32_BLACK);
                } else if (r < maxR) {
                    // Draw radial black matte outside circle of radius r using 48 wedges.
                    constexpr int segs = 48;
                    const float outer = maxR * 1.45f;
                    for (int i = 0; i < segs; ++i) {
                        const float a0 = float(i) * (6.2831853f / segs);
                        const float a1 = float(i + 1) * (6.2831853f / segs);
                        const ImVec2 p0{cx + std::cos(a0) * r, cy + std::sin(a0) * r};
                        const ImVec2 p1{cx + std::cos(a1) * r, cy + std::sin(a1) * r};
                        const ImVec2 q1{cx + std::cos(a1) * outer, cy + std::sin(a1) * outer};
                        const ImVec2 q0{cx + std::cos(a0) * outer, cy + std::sin(a0) * outer};
                        canvas->AddQuadFilled(p0, p1, q1, q0, IM_COL32_BLACK);
                    }
                }
            } else if (kind == TransitionKind::LetterboxIn) {
                const float barH = size.y * 0.14f * std::clamp(progress, 0.f, 1.f);
                if (barH > 0.5f) {
                    canvas->AddRectFilled({0, 0}, {size.x, barH}, IM_COL32_BLACK);
                    canvas->AddRectFilled({0, size.y - barH}, size, IM_COL32_BLACK);
                }
            }
        }
        const auto& fonts = ImGui::GetIO().Fonts->Fonts;
        for (const auto& cue : content.text) {
            const auto alpha = opacity(cue, time);
            if (!alpha) continue;
            if ((cue.card_rgba >> 24) != 0)
                canvas->AddRectFilled({0,0}, size, tint(cue.card_rgba, alpha));
            // Zero is the default: the chosen typefaces once there are any.
            auto* chosen = ImGui::GetIO().FontDefault;
            auto* font = cue.font > 0 && cue.font < fonts.Size ? fonts[cue.font] : chosen ? chosen : fonts[0];
            const float fontSize = (std::clamp)(cue.height * size.y, 1.f, 512.f);
            float tx = cue.x * size.x;
            const ImVec2 extent = font->CalcTextSizeA(fontSize, FLT_MAX, 0.f, cue.text.c_str());
            if (cue.align == 1 || cue.align == 2) tx -= (cue.align == 1 ? extent.x * 0.5f : extent.x);
            const auto place = text_place(content.visible, size.x, size.y, tx, cue.y * size.y, extent.x, extent.y);
            tx = place.x;
            const float ty = place.y;
            if (cue.shadow) {
                const float off = (std::max)(1.f, fontSize * 0.05f);
                canvas->AddText(font, fontSize, {tx + off, ty + off}, tint(IM_COL32(0, 0, 0, 200), alpha), cue.text.c_str());
            }
            canvas->AddText(font, fontSize, {tx, ty}, tint(cue.rgba, alpha), cue.text.c_str());
        }
    }
};
}

HRESULT compose(Overlay& renderer, const Frame& frame, const Composition& composition,
                uint64_t time_us, IncomingPicture incoming) {
    Paint paint{renderer, composition, time_us, incoming};
    const Transition* ending = nullptr;
    for (const auto& transition : composition.transitions) {
        if (transition.begin_us > time_us || time_us > transition.end_us) continue;
        if (transition.begin_us == transition.end_us) return E_INVALIDARG;
        if (transition.end_us == time_us) {
            if (ending) return E_INVALIDARG;
            ending = &transition;
            continue;
        }
        if (paint.transition) return E_INVALIDARG;
        paint.transition = &transition;
    }
    // The opening transition owns a shared boundary. Isolated ends retain their final pose.
    if (ending && paint.transition && paint.transition->begin_us != time_us) return E_INVALIDARG;
    if (!paint.transition) paint.transition = ending;
    if (paint.transition) {
        const auto& transition = *paint.transition;
        paint.progress = float(double(time_us - transition.begin_us) /
                               double(transition.end_us - transition.begin_us));
        if (transition.kind == TransitionKind::Dissolve && paint.progress > 0 &&
            (!incoming.resource || !incoming.srv.ptr || incoming.resource == frame.buffer))
            return E_INVALIDARG;
    }
    bool visible = paint.transition != nullptr;
    for (const auto& cue : composition.text) {
        if (!opacity(cue, time_us)) continue;
        if (!std::isfinite(cue.height) || cue.height <= 0 ||
            !std::isfinite(cue.x) || !std::isfinite(cue.y) ||
            cue.x < 0 || cue.x > 1 || cue.y < 0 || cue.y > 1) return E_INVALIDARG;
        visible = true;
    }
    Ui ui{};
    if (visible) {
        ui.user = &paint;
        ui.paint = [](void* p) { static_cast<Paint*>(p)->draw(); };
    }
    const auto result = renderer.present(frame, ui, true);
    return FAILED(paint.result) ? paint.result : result;
}
}
