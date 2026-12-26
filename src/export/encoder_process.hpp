// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Starting the encoder program, reading what it says, and the file side of an export.
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace replay::exporting {
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(Handle&& other) noexcept : value(other.value) { other.value = nullptr; }
    Handle& operator=(Handle&& other) noexcept { std::swap(value, other.value); return *this; }
    ~Handle() { reset(); }
    void reset() { if (value) CloseHandle(value); value = nullptr; }
    explicit operator bool() const { return value != nullptr; }
};

// Windows calls refuse paths near 260 characters without this prefix. The host
// program does not opt in to long paths, so every file of an export goes through here.
inline std::filesystem::path longPath(const std::filesystem::path& path) {
    const auto plain = path.lexically_normal().make_preferred();
    const auto& text = plain.native();
    if (text.size() < 180 || text.compare(0, 4, LR"(\\?\)") == 0 || !plain.is_absolute()) return path;
    if (text.compare(0, 2, LR"(\\)") == 0) return std::filesystem::path(LR"(\\?\UNC)" + text.substr(1));
    return std::filesystem::path(LR"(\\?\)" + text);
}

// Directory creation that also works for long paths.
inline bool makeDirectories(const std::filesystem::path& directory) {
    std::error_code ec;
    const auto path = longPath(directory);
    if (std::filesystem::is_directory(path, ec)) return true;
    const auto parent = directory.parent_path();
    if (!parent.empty() && parent != directory && !makeDirectories(parent)) return false;
    return CreateDirectoryW(path.c_str(), nullptr) || std::filesystem::is_directory(path, ec);
}

inline std::wstring quote(const std::wstring& arg) {
    // Arguments are controlled literals, numbers or Windows paths (no quotes).
    if (arg.find(L'"') != std::wstring::npos) throw std::invalid_argument("Invalid quote in argument");
    std::wstring result = L"\"" + arg;
    for (auto i = arg.rbegin(); i != arg.rend() && *i == L'\\'; ++i) result += L'\\';
    return result + L"\"";
}

// Encoders end with the game, also when it crashes. One that hangs in the driver would stay for
// ever and keep the card's encoder busy; a film cut off that way still plays.
inline HANDLE encoderJob() {
    static const HANDLE job = [] {
        const HANDLE made = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (made) SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        return made;
    }();
    return job;
}

// Start the encoder program without a window. Only the named handles are inherited, so
// exports that run side by side cannot hold each other's pipes open.
inline Handle launchEncoder(const std::filesystem::path& program, const std::vector<std::wstring>& args,
                            HANDLE input, const std::filesystem::path& log, const std::filesystem::path& directory) {
    std::wstring command;
    for (const auto& arg : args) command += quote(arg) + L" ";
    if (command.size() > 32000) throw std::runtime_error("The export has too many settings for one command");
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           &security, OPEN_EXISTING, 0, nullptr));
    if (!nul) throw std::runtime_error("Could not configure FFmpeg handles");
    Handle messages(CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    HANDLE inherited[3]{nul.value};
    DWORD count = 1;
    if (input) inherited[count++] = input;
    if (messages) inherited[count++] = messages.value;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> storage(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input ? input : nul.value;
    startup.StartupInfo.hStdOutput = nul.value;
    startup.StartupInfo.hStdError = messages ? messages.value : nul.value;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size))
        throw std::runtime_error("Could not initialize FFmpeg handle list");
    PROCESS_INFORMATION info{};
    const bool started = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherited, count * sizeof(HANDLE), nullptr, nullptr) &&
        CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(), &startup.StartupInfo, &info);
    const DWORD error = GetLastError();
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started) throw std::runtime_error("Could not launch FFmpeg (Windows error " + std::to_string(error) +
        "). An antivirus program may have blocked or removed it.");
    if (encoderJob()) AssignProcessToJobObject(encoderJob(), info.hProcess);
    CloseHandle(info.hThread);
    return Handle(info.hProcess);
}

inline std::string encoderMessages(const std::filesystem::path& log) {
    Handle file(CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr));
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.value, &size) || !size.QuadPart) return {};
    LARGE_INTEGER from{};
    from.QuadPart = (std::max<LONGLONG>)(0, size.QuadPart - 4096);
    std::string text(static_cast<size_t>(size.QuadPart - from.QuadPart), '\0');
    DWORD read = 0;
    if (!SetFilePointerEx(file.value, from, nullptr, FILE_BEGIN) ||
        !ReadFile(file.value, text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) return {};
    text.resize(read);
    return text;
}

// One plain sentence for the player, with the encoder's own first line behind it.
inline std::string explainEncoder(const std::string& messages) {
    const auto has = [&](const char* text) { return messages.find(text) != std::string::npos; };
    if (has("No space left on device") || has("not enough space")) return "The drive is full.";
    std::string line;
    for (size_t at = 0; at < messages.size() && line.empty();) {
        auto end = messages.find_first_of("\r\n", at);
        if (end == std::string::npos) end = messages.size();
        line = messages.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && line.front() == '[') {
            const auto close = line.find("] ");
            if (close == std::string::npos) break;
            line.erase(0, close + 2);
        }
        if (line.size() > 200) line.resize(200);
    }
    if (has("Permission denied")) return "Windows refused to write the film (" + line + ").";
    if (line.empty()) return "FFmpeg stopped without a message.";
    return "FFmpeg stopped: " + line;
}
}
