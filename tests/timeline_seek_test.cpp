// SPDX-License-Identifier: GPL-3.0-only
#include "replay/projects.hpp"
#include "replay_editor/editor_ui.hpp"
#include <cassert>
#include <imgui.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <new>

using namespace replay;
using namespace replay_editor::ui;
namespace { thread_local std::size_t allocations; }

void* operator new(std::size_t n) {
    if (auto p = std::malloc(n ? n : 1)) { ++allocations; return p; }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static void scrubFrames() {
    struct Backend : Services {
        mutable ImVec2 rail{};
        unsigned seeks{};
        double seconds{};
        const char* label(const char* key, const char* fallback) const override {
            if (std::strcmp(key, "ui.playhead") == 0) {
                // The preceding invisible button is the mouse timeline.
                auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                rail = {(a.x+b.x)*.5f, (a.y+b.y)*.5f};
            }
            return fallback;
        }
        void submit(const Command& command) override {
            if (command.action == Action::seek) { ++seeks; seconds = command.value; }
        }
    } backend;
    Snapshot s;
    s.activeClip = 1;
    s.clips.push_back({1,"Clip",100});
    s.markers.resize(12000);
    for (std::size_t i = 0; i < s.markers.size(); ++i) {
        s.markers[i].id = i + 1;
        s.markers[i].seconds = double(i) / s.markers.size() * 40;
    }
    ImGui::SetAllocatorFunctions(
        [](std::size_t n, void*) -> void* { ++allocations; return std::malloc(n); },
        [](void* p, void*) { std::free(p); });
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1024,768};
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    EditorUi editor;
    const auto frame = [&] {
        ImGui::NewFrame();
        editor.draw(s, backend);
        ImGui::Render();
    };
    frame(); frame();
    io.AddMousePosEvent(backend.rail.x, backend.rail.y);
    io.AddMouseButtonEvent(0, true);
    frame(); frame();
    const auto seeks = backend.seeks;
    const auto before = allocations;
    for (int i = 1; i <= 8; ++i) {
        io.AddMousePosEvent(backend.rail.x + i, backend.rail.y);
        s.playheadSeconds = backend.seconds;
        frame();
    }
    assert(backend.seeks == seeks + 8 && backend.seconds > 50);
    assert(before == allocations);
    ImGui::DestroyContext();
}

int main(int argc, char** argv) {
    format::Project project;
    projects::Position pos{};
    assert(!projects::SeekIndex(project).locate(0, pos));
    for (std::size_t i = 0; i < projects::max_clips; ++i)
        project.clips.push_back({"clip.vclip", 2000, i, i + 100, {}});
    const projects::SeekIndex index(project);
    std::vector<Marker> markers(8192);
    for (std::size_t i = 0; i < markers.size(); ++i) markers[i].id = i + 1;
    SelectionIndex selected;
    const auto last = markers.back().id;
    assert(selected.find(markers, last) == &markers.back());
    std::swap(markers.front(), markers.back());
    assert(selected.find(markers, last) == &markers.front());
    assert(!selected.find(markers, 0) && !selected.find(markers, last + 1));
    const auto before = allocations;
    for (std::size_t i = 0; i <= project.clips.size(); ++i) {
        for (auto time : {i * 100, i * 100 + 1, i * 100 + 99}) {
            projects::Position expected;
            assert(projects::locate(project, time, expected) && index.locate(time, pos));
            assert(pos.index == expected.index && pos.clip_ms == expected.clip_ms);
            assert(selected.find(markers, last) == &markers.front());
        }
    }
    assert(index.locate(UINT64_MAX, pos) && pos.clip_ms == project.clips.back().out_ms);
    assert(before == allocations);

    scrubFrames();

    // Explicit local timing only. CTest exercises correctness and allocations.
    if (argc == 2 && std::strcmp(argv[1], "--benchmark") == 0) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t checksum = 0;
        for (std::uint64_t i = 0; i < 1000000; ++i) {
            index.locate((i * 7919) % (100 * project.clips.size()), pos);
            checksum += pos.clip_ms + selected.find(markers, last)->id;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::printf("1000000 clip and marker lookups: %.3f ms, checksum %llu\n",
            std::chrono::duration<double, std::milli>(elapsed).count(),
            static_cast<unsigned long long>(checksum));
    }
}
