// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "export.hpp"
#include <imgui.h>
#include <cstdio>
namespace replay::exporting {
struct ProgressLabels {
    const char* capture = "Capturing frames";
    const char* encoding = "Encoding";
    const char* complete = "Export complete";
    const char* failed = "Export failed";
    const char* cancelled = "Export cancelled";
    const char* cancel = "Cancel export";
};
// Render inside an existing ImGui window. Pass a snapshot from the session
// owner and enqueue cancellation when true. Labels may come from the locale.
inline bool drawProgress(const Progress& p, const ProgressLabels& labels = {}) {
    switch (p.phase) {
    case Phase::Capturing: {
        ImGui::TextUnformatted(labels.capture);
        char counts[64];
        std::snprintf(counts,sizeof(counts),"%llu / %llu",
            static_cast<unsigned long long>(p.frames), static_cast<unsigned long long>(p.total));
        ImGui::ProgressBar(p.total ? static_cast<float>(static_cast<double>(p.frames)/p.total) : 0,
            ImVec2(-1,0),counts);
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
    return ImGui::Button(labels.cancel);
}
}
