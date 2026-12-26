// SPDX-License-Identifier: GPL-3.0-only
#include "fonts.hpp"
#include "../../include/replay/fault_guard.hpp"
#include "imgui.h"

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <windows.h>

namespace replay::overlay {

std::vector<std::string> text_faces(const std::string& language) {
    wchar_t windows[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    const auto folder = (std::filesystem::path(windows) / L"Fonts").u8string() + "\\";
    constexpr struct { const char* language; const char* file; } east[] = {
        {"ja", "YuGothM.ttc#1"}, {"ko", "malgun.ttf"}, {"zh-CN", "msyh.ttc#1"}, {"zh-TW", "msjh.ttc#1"}};
    std::vector<std::string> list{folder + "segoeui.ttf"};
    for (const auto& face : east) if (language == face.language) list.push_back(folder + face.file);
    for (const auto& face : east) if (language != face.language) list.push_back(folder + face.file);
    list.push_back(folder + "seguisym.ttf");
    return list;
}

namespace fonts {
namespace {
struct File {
    const unsigned char* data{};
    size_t size{};
};

std::mutex mutex;
std::shared_ptr<const Faces> chosen;

uint32_t be(const unsigned char* p, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = value << 8 | p[i];
    return value;
}

// Mapped for good: atlases point into it.
File open(const std::string& path) {
    static auto& files = *new std::map<std::string, File>;
    if (const auto known = files.find(path); known != files.end()) return known->second;
    File file;
    const auto handle = CreateFileW(std::filesystem::u8path(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(handle, &size) && size.QuadPart > 0 && size.QuadPart <= INT_MAX) {
            if (const auto mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
                file.data = static_cast<const unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
                if (file.data) file.size = static_cast<size_t>(size.QuadPart);
                CloseHandle(mapping);
            }
        }
        CloseHandle(handle);
    }
    files.emplace(path, file);
    return file;
}

// The loader behind the atlas trusts its file, so what it starts from is
// looked at here: the face is there, with outlines, letters and a line height.
bool inspect(const File& file, Face& face) {
    const auto* data = file.data;
    if (!data || file.size < 12) return false;
    size_t at = 0;
    if (!std::memcmp(data, "ttcf", 4)) {
        const uint32_t count = be(data + 8, 4);
        if (face.index < 0 || static_cast<uint32_t>(face.index) >= count) face.index = 0;
        const size_t entry = 12 + size_t(face.index) * 4;
        if (!count || entry + 4 > file.size) return false;
        at = be(data + entry, 4);
    } else {
        face.index = 0;
    }
    if (at + 12 > file.size) return false;
    const unsigned tables = be(data + at + 4, 2);
    if (at + 12 + size_t(tables) * 16 > file.size) return false;
    const auto table = [&](const char* tag, size_t least) -> const unsigned char* {
        for (unsigned i = 0; i < tables; ++i) {
            const auto* record = data + at + 12 + size_t(i) * 16;
            if (std::memcmp(record, tag, 4)) continue;
            const size_t offset = be(record + 8, 4), length = be(record + 12, 4);
            return length >= least && offset <= file.size && length <= file.size - offset ? data + offset : nullptr;
        }
        return nullptr;
    };
    const auto* head = table("head", 54);
    const auto* hhea = table("hhea", 36);
    const bool outlines = (table("glyf", 1) && table("loca", 4)) || table("CFF ", 4);
    if (!head || !hhea || !outlines || !table("cmap", 4) || !table("hmtx", 4) || !table("maxp", 6)) return false;
    const auto em = be(head + 18, 2);
    const int line = static_cast<int16_t>(be(hhea + 4, 2)) - static_cast<int16_t>(be(hhea + 6, 2));
    if (!em || line <= 0) return false;
    face.data = data;
    face.size = file.size;
    face.line = float(line) / float(em);
    return true;
}
}

void use(const std::vector<std::string>& paths) {
    auto faces = std::make_shared<Faces>();
    {
        std::lock_guard lock(mutex);
        for (auto path : paths) {
            Face face;
            if (const auto mark = path.rfind('#'); mark != std::string::npos) {
                face.index = std::atoi(path.c_str() + mark + 1);
                path.resize(mark);
            }
            if (inspect(open(path), face)) faces->push_back(face);
        }
        if (faces->empty()) chosen.reset();
        else chosen = faces;
    }
    if (faces->empty()) return;
    // The main face and the language's own: a page of theirs that is still on
    // the disk is fetched here, and not under the pen on the game's present.
    try {
        std::thread([faces] {
            safety::guard([&] {
                unsigned sum = 0;
                for (size_t i = 0; i < faces->size() && i < 2; ++i) {
                    const volatile unsigned char* data = (*faces)[i].data;
                    for (size_t at = 0; at < (*faces)[i].size; at += 4096) sum += data[at];
                }
                (void)sum;
            });
        }).detach();
    } catch (...) {}
}

std::shared_ptr<const Faces> current() {
    std::lock_guard lock(mutex);
    return chosen;
}

ImFont* add_to(ImFontAtlas& atlas, const Faces& faces) {
    ImFont* font = nullptr;
    constexpr float nominal = 16.f; // only the faces' sizes against each other count
    for (const auto& face : faces) {
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.FontNo = static_cast<decltype(config.FontNo)>(face.index);
        config.MergeMode = font != nullptr;
        if (auto* added = atlas.AddFontFromMemoryTTF(const_cast<unsigned char*>(face.data),
                static_cast<int>(face.size), nominal * face.line / faces.front().line, &config)) font = added;
    }
    return font;
}
}
}
