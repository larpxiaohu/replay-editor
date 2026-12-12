#include <windows.h>
#include <cstdio>
#include <cwchar>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    HMODULE mod = LoadLibraryW(argv[1]);
    if (!mod) {
        std::fwprintf(stderr, L"LoadLibraryW(%ls) failed (Windows error %lu)\n", argv[1], GetLastError());
        return 1;
    }
    using Version = unsigned (*)();
    auto version = reinterpret_cast<Version>(GetProcAddress(mod, "ReplayEditorBuildVersion"));
    const bool valid = version && version() == 1;
    if (!valid) std::fputs("ReplayEditorBuildVersion missing or unexpected\n", stderr);
    return FreeLibrary(mod) && valid ? 0 : 1;
}
