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
    v.sceneMaxPeds = 12;
    v.sceneMaxVehicles = 6;
    v.sceneMaxProps = 16;
    v.bindings[0].vk = 0;
    assert(save(path, v) == Result::ok);
    assert(load(path, out) == Result::ok && out.language == v.language && out.codec == 14 &&
           out.fps == 24 && out.bufferSeconds == 7 && out.capturePercent == 42 &&
           out.previewPercent == 0 && out.sceneMaxPeds == 12 && out.sceneMaxVehicles == 6 &&
           out.sceneMaxProps == 16 && out.bindings[0].vk == 0);
    v.sceneMaxPeds = 128;
    v.sceneMaxVehicles = 128;
    v.sceneMaxProps = 128;
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok &&
           out.sceneMaxPeds == 128 && out.sceneMaxVehicles == 128 && out.sceneMaxProps == 128);
    v.bufferSeconds = 0; // off
    v.bufferMegabytes = 256;
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok && !out.bufferSeconds && out.bufferMegabytes == 256);
    v.bufferSeconds = 600;
    v.bufferMegabytes = 0;
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok && out.bufferSeconds == 600 && !out.bufferMegabytes);
    v.bufferSeconds = 601;
    assert(save(path, v) == Result::invalid);
    v.bufferSeconds = 60;
    v.bufferMegabytes = 20;
    assert(save(path, v) == Result::invalid);
    v.bufferMegabytes = 0;
    v.sceneMaxPeds = 129;
    assert(save(path, v) == Result::invalid);
    v.sceneMaxPeds = 12;
    v.sceneMaxVehicles = -1;
    assert(save(path, v) == Result::invalid);
    v.sceneMaxVehicles = 6;
    v.sceneMaxProps = 129;
    assert(save(path, v) == Result::invalid);
    v.sceneMaxProps = 16;
    v.bindings[0].vk = v.bindings[1].vk;
    assert(save(path, v) == Result::invalid && load(path, out) == Result::ok && out.bindings[0].vk == 0);
    v = Values{};
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok && out.language == "en" &&
           out.sceneMaxPeds == 8 && out.sceneMaxVehicles == 8 && out.sceneMaxProps == 16);
    std::ofstream(path) << "ReplayEditor 2\n";
    assert(save(path, v) == Result::unsupported && load(path, out) == Result::unsupported);
    std::ofstream(path) << "ReplayEditor 1\nfps 0\n";
    assert(load(path, out) == Result::invalid && out.fps == 60);
    // One word it does not know must not end saving for good. The old file is kept.
    std::ofstream(path) << "ReplayEditor 1\nfps 24\nfromTheFuture 3\n";
    assert(load(path, out) == Result::invalid);
    v = Values{};
    v.exportPreset = 3;
    v.guideDone = true;
    assert(save(path, v) == Result::ok && load(path, out) == Result::ok && out.exportPreset == 3 && out.guideDone && same(v, out));
    auto kept = path;
    kept += L".old";
    assert(std::filesystem::exists(kept));
    std::filesystem::remove(kept);
    v.exportPreset = 99;
    assert(save(path, v) == Result::invalid);
    std::ofstream(path) << "ReplayEditor 1\nlanguage fr\n";
    assert(load(path, out) == Result::ok && out.fps == 60 && out.language == "fr" &&
           out.sceneMaxPeds == 8 && out.sceneMaxVehicles == 8 && out.sceneMaxProps == 16);
    std::filesystem::remove(path);
}
