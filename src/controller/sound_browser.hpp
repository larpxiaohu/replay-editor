// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// A small list of folders and sound files for the editor's own window. The file window of
// Windows would take the focus from the game.
#include "replay_editor/editor_ui.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>

namespace replay::controller {
inline replay_editor::ui::FileList list_sounds(const std::string& wanted) {
    namespace fs = std::filesystem;
    replay_editor::ui::FileList list;
    list.open = true;
    const auto add = [&](const fs::path& path, std::string name, bool folder) {
        list.rows.push_back({std::move(name), path.u8string(), folder});
    };
    const auto places = [&] {
        list.folder.clear();
        list.parent.clear();
        for (const auto& id : {FOLDERID_Music, FOLDERID_Downloads, FOLDERID_Desktop, FOLDERID_Videos}) {
            PWSTR text = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &text)) && text) {
                const fs::path path = text;
                std::error_code ec;
                if (fs::is_directory(path, ec)) add(path, path.filename().u8string(), true);
            }
            CoTaskMemFree(text);
        }
        const DWORD drives = GetLogicalDrives();
        for (unsigned i = 0; i < 26; ++i) {
            if (!(drives >> i & 1)) continue;
            const wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
            const auto type = GetDriveTypeW(root);
            if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) add(root, std::string(1, char('A' + i)) + ":", true);
        }
    };
    if (wanted.empty()) { places(); return list; }
    const auto folder = fs::u8path(wanted);
    std::error_code ec;
    if (!folder.is_absolute() || !fs::is_directory(folder, ec)) { places(); return list; }
    list.folder = folder.u8string();
    // Empty: up to the list of places.
    list.parent = folder.has_relative_path() ? folder.parent_path().u8string() : std::string{};
    list.atTop = !folder.has_relative_path();
    for (auto it = fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator() && list.rows.size() < 2000; it.increment(ec)) {
        const auto& path = it->path();
        const DWORD flags = GetFileAttributesW(path.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES || (flags & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        if (flags & FILE_ATTRIBUTE_DIRECTORY) { add(path, path.filename().u8string(), true); continue; }
        auto ext = path.extension().wstring();
        for (auto& c : ext) c = wchar_t(std::towlower(c));
        if (ext == L".mp3" || ext == L".wav" || ext == L".flac" || ext == L".ogg")
            add(path, path.filename().u8string(), false);
    }
    std::sort(list.rows.begin(), list.rows.end(), [](const auto& a, const auto& b) {
        if (a.isFolder != b.isFolder) return a.isFolder;
        return CompareStringOrdinal(fs::u8path(a.name).c_str(), -1, fs::u8path(b.name).c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    return list;
}
}
