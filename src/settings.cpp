// SPDX-License-Identifier: GPL-3.0-only
#include "replay/settings.hpp"
#include "replay/export_preset.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <tuple>
#include <windows.h>
namespace replay::settings {
bool valid(const Values &v) {
    if (v.codec < 0 || size_t(v.codec) >= std::size(codecs) || v.fps < 1 || v.fps > 240 ||
        v.bufferSeconds < 0 || v.bufferSeconds > 600 ||
        (v.bufferMegabytes && (v.bufferMegabytes < 64 || v.bufferMegabytes > 440)) || v.capturePercent < 0 || v.capturePercent > 100 ||
        v.previewPercent < 0 || v.previewPercent > 100 ||
        !std::isfinite(v.lookSensitivity) || v.lookSensitivity < 0.1f || v.lookSensitivity > 5.0f ||
        !std::isfinite(v.flightSpeed) || v.flightSpeed < 0.5f || v.flightSpeed > 50.0f ||
        !std::isfinite(v.flightSmoothing) || v.flightSmoothing < 0.0f || v.flightSmoothing > 2.0f ||
        v.sceneMaxPeds < 0 || v.sceneMaxPeds > 128 ||
        v.sceneMaxVehicles < 0 || v.sceneMaxVehicles > 128 ||
        v.sceneMaxProps < 0 || v.sceneMaxProps > 128 ||
        v.quality < 0 || size_t(v.quality) >= std::size(qualities) ||
        v.motionBlur < 0 || size_t(v.motionBlur) >= std::size(motionBlurs) ||
        v.letterbox < 0 || size_t(v.letterbox) >= std::size(letterboxes) ||
        v.filmGrain < 0 || size_t(v.filmGrain) >= std::size(filmGrains) ||
        v.uiScalePercent < 80 || v.uiScalePercent > 125 ||
        v.recIndicator < 0 || size_t(v.recIndicator) >= std::size(recIndicators) ||
        v.greetings < 0 || v.greetings > 3 || v.exportPreset < 0 || size_t(v.exportPreset) >= exporting::presets.size() ||
        std::find(std::begin(languages), std::end(languages), v.language) == std::end(languages))
        return false;
    std::set<unsigned> used;
    for (auto &b : v.bindings) {
        if (b.vk > 255 || b.modifiers > 15 || (!b.vk && b.modifiers))
            return false;
        if (b.vk && !used.insert(b.vk + (b.modifiers << 8)).second)
            return false;
    }
    return true;
}
bool same(const Values &a, const Values &b) {
    for (size_t i = 0; i < a.bindings.size(); ++i)
        if (a.bindings[i].vk != b.bindings[i].vk || a.bindings[i].modifiers != b.bindings[i].modifiers)
            return false;
    const auto rest = [](const Values &v) {
        return std::tie(v.fps, v.codec, v.bufferSeconds, v.bufferMegabytes, v.capturePercent, v.previewPercent, v.language,
                        v.lookSensitivity, v.invertLookY, v.flightSpeed, v.flightSmoothing, v.sceneMaxPeds,
                        v.sceneMaxVehicles, v.sceneMaxProps, v.quality, v.motionBlur, v.letterbox, v.filmGrain,
                        v.exportChapters, v.uiScalePercent, v.recIndicator, v.exportPreset, v.greetings, v.guideDone);
    };
    return rest(a) == rest(b);
}
std::string choose_language(const std::string &locale) {
    const auto fits = [](const std::string &tag) {
        return std::find(std::begin(languages), std::end(languages), tag) != std::end(languages);
    };
    const auto dash = locale.find('-');
    const auto base = locale.substr(0, dash);
    if (base == "zh") {
        const bool traditional = locale.find("Hant") != std::string::npos || locale.find("TW") != std::string::npos ||
                                 locale.find("HK") != std::string::npos || locale.find("MO") != std::string::npos;
        return traditional ? "zh-TW" : "zh-CN";
    }
    if (base == "pt") return "pt-BR";
    if (base == "es" && dash != std::string::npos && locale != "es-ES") return "es-MX";
    return fits(base) ? base : "en";
}
Result load(const std::filesystem::path &path, Values &out) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
        return ec ? Result::io : Result::missing;
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return Result::io;
    std::string data(16385, '\0');
    file.read(data.data(), data.size());
    if (file.bad())
        return Result::io;
    if (file.gcount() == 16385)
        return Result::invalid;
    data.resize(static_cast<size_t>(file.gcount()));
    std::istringstream in(data);
    in.imbue(std::locale::classic());
    std::string key;
    unsigned version;
    if (!(in >> key >> version) || key != "ReplayEditor")
        return Result::invalid;
    if (version != 1)
        return Result::unsupported;
    Values v;
    std::set<std::string> seen;
    while (in >> key) {
        if (!seen.insert(key).second)
            return Result::invalid;
        if (key == "language")
            in >> v.language;
        else if (key == "fps")
            in >> v.fps;
        else if (key == "codec") {
            std::string name;
            in >> name;
            v.codec = static_cast<int>(std::find(std::begin(codecs), std::end(codecs), name) -
                                       std::begin(codecs));
        } else if (key == "bufferSeconds")
            in >> v.bufferSeconds;
        else if (key == "bufferMegabytes")
            in >> v.bufferMegabytes;
        else if (key == "capturePercent")
            in >> v.capturePercent;
        else if (key == "previewPercent")
            in >> v.previewPercent;
        else if (key == "lookSensitivity")
            in >> v.lookSensitivity;
        else if (key == "invertLookY") {
            int flag = 0;
            in >> flag;
            if (flag != 0 && flag != 1)
                return Result::invalid;
            v.invertLookY = flag != 0;
        } else if (key == "flightSpeed")
            in >> v.flightSpeed;
        else if (key == "flightSmoothing")
            in >> v.flightSmoothing;
        else if (key == "sceneMaxPeds")
            in >> v.sceneMaxPeds;
        else if (key == "sceneMaxVehicles")
            in >> v.sceneMaxVehicles;
        else if (key == "sceneMaxProps")
            in >> v.sceneMaxProps;
        else if (key == "quality")
            in >> v.quality;
        else if (key == "motionBlur")
            in >> v.motionBlur;
        else if (key == "letterbox")
            in >> v.letterbox;
        else if (key == "filmGrain")
            in >> v.filmGrain;
        else if (key == "exportChapters") {
            int flag = 0;
            in >> flag;
            if (flag != 0 && flag != 1)
                return Result::invalid;
            v.exportChapters = flag != 0;
        } else if (key == "uiScalePercent")
            in >> v.uiScalePercent;
        else if (key == "recIndicator")
            in >> v.recIndicator;
        else if (key == "exportPreset")
            in >> v.exportPreset;
        else if (key == "greetings")
            in >> v.greetings;
        else if (key == "guideDone") {
            int flag = 0;
            in >> flag;
            if (flag != 0 && flag != 1)
                return Result::invalid;
            v.guideDone = flag != 0;
        }
        else {
            auto it = std::find(std::begin(commands), std::end(commands), key);
            if (it == std::end(commands))
                return Result::invalid;
            auto &chord = v.bindings[it - std::begin(commands)];
            in >> chord.vk >> chord.modifiers;
        }
        if (!in)
            return Result::invalid;
    }
    if (!valid(v))
        return Result::invalid;
    out = std::move(v);
    return Result::ok;
}
Result save(const std::filesystem::path &path, const Values &v) {
    if (!valid(v))
        return Result::invalid;
    Values previous;
    auto existing = load(path, previous);
    if (existing == Result::invalid) {
        // A typing error or a word from another version. Keep it beside the new
        // file; refusing here would mean that nothing is ever saved again.
        auto kept = path;
        kept += L".old";
        if (!CopyFileW(path.c_str(), kept.c_str(), FALSE)) return Result::io;
    } else if (existing != Result::ok && existing != Result::missing)
        return existing;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "ReplayEditor 1\nlanguage " << v.language << "\ncodec " << codecs[v.codec] << "\nfps "
        << v.fps << "\nbufferSeconds " << v.bufferSeconds << "\nbufferMegabytes " << v.bufferMegabytes << "\ncapturePercent " << v.capturePercent
        << "\npreviewPercent " << v.previewPercent
        << "\nlookSensitivity " << v.lookSensitivity
        << "\ninvertLookY " << (v.invertLookY ? 1 : 0)
        << "\nflightSpeed " << v.flightSpeed
        << "\nflightSmoothing " << v.flightSmoothing
        << "\nsceneMaxPeds " << v.sceneMaxPeds
        << "\nsceneMaxVehicles " << v.sceneMaxVehicles
        << "\nsceneMaxProps " << v.sceneMaxProps
        << "\nquality " << v.quality
        << "\nmotionBlur " << v.motionBlur
        << "\nletterbox " << v.letterbox
        << "\nfilmGrain " << v.filmGrain
        << "\nexportChapters " << (v.exportChapters ? 1 : 0)
        << "\nuiScalePercent " << v.uiScalePercent
        << "\nrecIndicator " << v.recIndicator
        << "\nexportPreset " << v.exportPreset
        << "\ngreetings " << v.greetings
        << "\nguideDone " << (v.guideDone ? 1 : 0) << '\n';
    for (size_t i = 0; i < v.bindings.size(); ++i)
        out << commands[i] << ' ' << v.bindings[i].vk << ' ' << v.bindings[i].modifiers << '\n';
    auto data = out.str();
    auto tmp = path;
    tmp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
           L".tmp";
    HANDLE f =
        CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return Result::io;
    DWORD written = 0;
    bool ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
              written == data.size() && FlushFileBuffers(f);
    if (!CloseHandle(f))
        ok = false;
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return Result::ok;
    DeleteFileW(tmp.c_str());
    return Result::io;
}
} // namespace replay::settings
