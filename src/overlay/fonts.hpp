// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

struct ImFont;
struct ImFontAtlas;

namespace replay::overlay {

// Windows' own typefaces for the editor's text and for titles in films, in the
// order they are asked for a letter: Segoe UI (Latin, Cyrillic, Greek), then
// the Chinese, Japanese and Korean ones, the language's own first (the same
// character is drawn differently in each), then symbols. None is shipped with
// the mod. "#1" behind a path names the second face in the file.
std::vector<std::string> text_faces(const std::string& language);

namespace fonts {
struct Face {
    const unsigned char* data{};
    size_t size{};
    int index{};
    // Height of its line in units of its em. Faces are set to one em size, or
    // a Chinese character would stand smaller than the Latin letters beside it.
    float line{};
};
using Faces = std::vector<Face>;

// The faces every overlay and every still uses from now on. Files that are
// missing or no fonts are left out. They are mapped, not read into memory, and
// what the first pages need of them is fetched on a thread of its own.
void use(const std::vector<std::string>& paths);
// Null as long as none was chosen. A new list has a new address.
std::shared_ptr<const Faces> current();

// One font of all of them. Null if the atlas took none.
ImFont* add_to(ImFontAtlas& atlas, const Faces& faces);
}
}
