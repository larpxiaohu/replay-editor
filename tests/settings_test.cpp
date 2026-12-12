// SPDX-License-Identifier: GPL-3.0-only
#include "replay/settings.hpp"
#include <cassert>
#include <fstream>
#include <windows.h>
using namespace replay::settings;
int main() {
    auto path =
        std::filesystem::current_path() / ("test-settings-" + std::to_string(GetCurrentProcessId()));
    Values v, out;
    assert(load(path, out) == Result::missing);
    v.language = "zh-TW";
    v.codec = 14;
    v.fps = 24;
    v.bufferSeconds = 7;
    v.capturePercent = 42;
    v.previewPercent = 0;
    v.bindings[0].vk = 0;
    assert(save(path, v) == Result::ok);
    assert(load(path, out) == Result::ok && out.language == v.language && out.codec == 14 &&
           out.fps == 24 && out.bufferSeconds == 7 && out.capturePercent == 42 &&
           out.previewPercent == 0 && out.bindings[0].vk == 0);
    v.bindings[0].vk = v.bindings[1].vk;
    assert(save(path, v) == Result::invalid && load(path, out) == Result::ok && out.bindings[0].vk == 0);
    v = Values{};
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok && out.language == "en");
    std::ofstream(path) << "ReplayEditor 2\n";
    assert(save(path, v) == Result::unsupported && load(path, out) == Result::unsupported);
    std::ofstream(path) << "ReplayEditor 1\nfps 0\n";
    assert(load(path, out) == Result::invalid && out.fps == 60);
    std::ofstream(path) << "ReplayEditor 1\nlanguage fr\n";
    assert(load(path, out) == Result::ok && out.fps == 60 && out.language == "fr");
    std::filesystem::remove(path);
}
