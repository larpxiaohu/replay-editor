// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "export.hpp"
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <string>
namespace replay::exporting {
struct ProgressLabels {
    const char* capture = "Making the film";
    const char* encoding = "Finishing the file";
    const char* complete = "Export complete";
    const char* failed = "Export failed";
    const char* cancelled = "Export cancelled";
    const char* cancel = "Cancel export";
    const char* elapsed = "Elapsed";
    const char* left = "Time left";
    const char* encoder = "Encoder";
    const char* instead = nullptr; // written where the button would be
};
inline std::string progressClock(uint64_t ms) {
    const auto s = ms / 1000;
    char text[32];
    if (s >= 3600) std::snprintf(text, sizeof(text), "%llu:%02llu:%02llu", static_cast<unsigned long long>(s / 3600),
        static_cast<unsigned long long>(s / 60 % 60), static_cast<unsigned long long>(s % 60));
    else std::snprintf(text, sizeof(text), "%llu:%02llu", static_cast<unsigned long long>(s / 60), static_cast<unsigned long long>(s % 60));
    return text;
}
// Render inside an existing ImGui window. Pass a snapshot from the session
// owner and enqueue cancellation when true. Labels may come from the locale.
inline bool drawProgress(const Progress& p, const ProgressLabels& labels = {}) {
    switch (p.phase) {
    case Phase::Capturing: {
        ImGui::TextUnformatted(labels.capture);
        const auto each = std::max(1u, p.subSamples);
        const double part = p.total ? static_cast<double>(p.frames) / p.total : 0;
        char counts[96];
        std::snprintf(counts,sizeof(counts),"%.0f %%   %llu / %llu", part * 100,
            static_cast<unsigned long long>(p.frames / each), static_cast<unsigned long long>(p.total / each));
        ImGui::ProgressBar(static_cast<float>(part), ImVec2(-1,0), counts);
        if (p.remainingMs >= 0)
            ImGui::Text("%s %s    %s %s", labels.elapsed, progressClock(p.elapsedMs).c_str(),
                        labels.left, progressClock(static_cast<uint64_t>(p.remainingMs) + 999).c_str());
        else ImGui::Text("%s %s", labels.elapsed, progressClock(p.elapsedMs).c_str());
        if (!p.encoder.empty()) ImGui::TextDisabled("%s: %s", labels.encoder, p.encoder.c_str());
        if (!p.note.empty()) ImGui::TextWrapped("%s", p.note.c_str());
        break;
    }
    case Phase::Encoding: ImGui::TextUnformatted(labels.encoding); break;
    case Phase::Complete: ImGui::TextUnformatted(labels.complete); return false;
    case Phase::Failed:
        ImGui::TextUnformatted(labels.failed);
        ImGui::TextWrapped("%s",p.detail.c_str());
        return false;
    case Phase::Cancelled: ImGui::TextUnformatted(labels.cancelled); return false;
    }
    if (labels.instead) { ImGui::TextDisabled("%s", labels.instead); return false; }
    return ImGui::Button(labels.cancel);
}
}
