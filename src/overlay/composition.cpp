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
            } else if (kind != TransitionKind::Dissolve) {
                const bool white = kind == TransitionKind::ToWhite || kind == TransitionKind::FromWhite;
                const bool from = kind == TransitionKind::FromWhite || kind == TransitionKind::FromBlack;
                canvas->AddRectFilled({0,0}, size, tint(white ? IM_COL32_WHITE : IM_COL32_BLACK,
                                                        from ? 1.f - progress : progress));
            }
        }
        const auto& fonts = ImGui::GetIO().Fonts->Fonts;
        for (const auto& cue : content.text) {
            const auto alpha = opacity(cue, time);
            if (!alpha) continue;
            canvas->AddRectFilled({0,0}, size, tint(cue.card_rgba, alpha));
            const auto font = cue.font >= 0 && cue.font < fonts.Size ? fonts[cue.font] : fonts[0];
            canvas->AddText(font, (std::clamp)(cue.height * size.y, 1.f, 512.f),
                            {cue.x * size.x, cue.y * size.y}, tint(cue.rgba, alpha), cue.text.c_str());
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
