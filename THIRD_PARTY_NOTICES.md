# Third-party notices

The initial source tree at `e30eaf9` contains the project README, notice and GPL-3.0 license. Its license file matches the Redemption Editor reference license byte for byte in Git. That revision contains no third-party source, binary or asset files.

## Dear ImGui 1.92.5 and the DirectX 12 backend

The overlay vendors the core and backend in `third_party/imgui`. Their license follows. No typeface is shipped: the editor uses those installed with Windows.


The MIT License (MIT)

Copyright (c) 2014-2025 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## Embedded stb headers

The ImGui sources include imstb_rectpack.h, imstb_textedit.h and imstb_truetype.h. The MIT option is reproduced below.

Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## Simple Camera

The free-camera port adapts the reference editor's flight logic. Its upstream credit and MIT license accompany that module in `licenses/FreeCamera.md`. Include that file in releases containing the module.

## Adapted editor files

On 11 December 2026, VIctory contributors adapted the reference translations (`editor/lang/*.lang`), language interface (ported from upstream `src/i18n.h`) and flight controls (ported from upstream `src/free_cam.cpp` and `src/free_cam.h`). The marker field-of-view constants in `include/replay/freecam/flight_types.h` were adapted for Xiaohu by VIctory contributors from upstream `src/editor_protocol.h` at revision `201910a` on the same date. Each inspected file carries a change notice. The project GPL-3.0 license covers these adaptations with the additional camera attribution above.

## Dependency inventory for packaging

Inventory the actual linked libraries, executables, fonts and assets in each release. The upstream inventory covers a different binary distribution. [Upstream third-party notices at the reference revision](https://github.com/rossignolli/redemption-editor/blob/201910a7b383a2c2209e0134620896eb586a415e/THIRD_PARTY_NOTICES.md)

| If included in the port | Notice or source to include |
| --- | --- |
| Dear ImGui and its DirectX 12 backend | The exact version's MIT license and copyright notice. Check the embedded stb headers for their notices as well. |
| FFmpeg or separately shipped codec libraries | The licenses for the actual build configuration and each dependency. Record versions, build flags and corresponding source for distributed GPL/LGPL components. For vcpkg builds, collect the installed ports' copyright files. |
| ReShade, MinHook, glad, Vulkan Memory Allocator, DirectX-Headers, Zstandard or LZMA SDK files | Preserve the component's full original notices, including nested licenses and notices in generated or amalgamated files. |
| Upstream translations, UI art or camera logic | Record the upstream paths and revisions. Check the upstream notices for additional credits, including Simple Camera for derived camera code. |
| Proprietary fonts, site artwork or SDK files | The upstream GPL grant does not cover these files. Redistribution requires a separate grant covering the asset in question. |

Keep mandatory copyright notices verbatim in distributed license texts. Credit port work collectively to VIctory contributors.
