// SPDX-License-Identifier: GPL-3.0-only
#include "replay/settings.hpp"
#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <windows.h>
namespace replay::settings {
bool valid(const Values &v) {
    if (v.codec < 0 || size_t(v.codec) >= std::size(codecs) || v.fps < 1 || v.fps > 240 ||
        v.bufferSeconds < 1 || v.bufferSeconds > 60 || v.capturePercent < 0 || v.capturePercent > 100 ||
        v.previewPercent < 0 || v.previewPercent > 100 ||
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
        else if (key == "capturePercent")
            in >> v.capturePercent;
        else if (key == "previewPercent")
            in >> v.previewPercent;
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
    if (existing != Result::ok && existing != Result::missing)
        return existing;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "ReplayEditor 1\nlanguage " << v.language << "\ncodec " << codecs[v.codec] << "\nfps "
        << v.fps << "\nbufferSeconds " << v.bufferSeconds << "\ncapturePercent " << v.capturePercent
        << "\npreviewPercent " << v.previewPercent << '\n';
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
