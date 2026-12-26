# Replay Editor dependencies

## Overlay

The overlay supplies its own Dear ImGui 1.92.5 under `third_party/imgui`. The pinned upstream revision is `6d910d5487d11ca567b61c7824b0c78c569d62f0`. The two DirectX 12 backend files carry the local output-color-space adaptation. They also take a pipeline made ahead on another thread (`ImGui_ImplDX12_MakePipeline`). `imgui_draw.cpp` no longer copies font data that the caller keeps, because the overlay maps the typefaces of Windows. No typeface is shipped. The overlay CMake target compiles these sources directly. Keep a single copy of the core and renderer in the DLL. After integrating the overlay, run:

```powershell
powershell -NoProfile -File tools/verify-imgui.ps1
```

For an upgrade, diff both backend files against the pinned upstream tag, port the local changes to the new backend and review the embedded licenses. Update the blob inventory for the reviewed subset in the same commit. The checker reads files and accepts LF or CRLF.

## Export tool

The exporter passes raw frames to a separate FFmpeg process. From a checkout on E: in an x64 Visual Studio developer shell, run the script in its own process. The first command resolves the package plan. The second builds the listed ports, checks every requested video encoder and writes a build evidence record under a unique directory.

```powershell
powershell -NoProfile -File tools/prepare-ffmpeg.ps1 -Plan
powershell -NoProfile -File tools/prepare-ffmpeg.ps1
```

The script uses the pinned Microsoft vcpkg checkout at `build\vcpkg` (or the folder in `REPLAY_VCPKG_ROOT`) and downloads, installs and caches packages under `build\thirdparty` (or the folder in `REPLAY_THIRDPARTY_BUILD`). A mismatched checkout stops the build. The exporter needs the absolute path printed by the script. Package the release tool directory (`installed\x64-windows\tools\ffmpeg`) with its adjacent runtime DLLs inside the editor's private data directory. Keep it outside the loader's top-level mods directory. Verify the staged executable with a clean PATH to catch missing DLLs. Hardware encoders also require a compatible driver and GPU.

The manifest uses the baseline's codec headers and enables the CLI, software H.264/H.265/SVT-AV1, NVENC, AMF, QSV and zlib for PNG. FFV1, ProRes and DNxHR use built-in encoders. MinHook, ReShade and Script Hook have no role in this dependency profile. The layer supplies rendering and input callbacks through its versioned host API.

## Release notices

Include [the export profile notices](ffmpeg/THIRD_PARTY_NOTICES.md), the generated per-port license texts and the integrated project's notices beside the release. For the overlay include `third_party/imgui/LICENSE.txt` and the license notices from the three embedded imstb headers. Preserve upstream copyright lines.

Archive the manifest, pinned port recipes and patches, exact corresponding source archives for distributed components, release build configuration, installed package status and generated SBOMs. Publish corresponding source alongside the binary release. The evidence record contains the manifest, package status, available SBOMs, license texts and FFmpeg version/configuration and encoder listings. Source archives and port recipes are in the downloads directory and vcpkg checkout respectively.
