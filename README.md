# Replay Editor 0.1.0

Record a local single-player session under Xiaohu, reopen the clip at its recorded viewpoint, edit a project and export a movie. This first-playable candidate passed offline installed-DLL tests. Its first live game run is pending. [Verification record](STATUS.md) · [Known limits](KNOWN-LIMITS.md)

## Install the mod

1. Close Xiaohu. Use a host build with the replay editor API and enable **Load mods** in the launcher.
2. Copy the contents of the staged `mods\` directory into `mods\` beside the Xiaohu executable. Keep `ReplayEditor.dll` at its root and preserve companion files and subdirectories. Alternatively, install under `%LOCALAPPDATA%\victory\mods\`. Use one location so the loader finds a single copy.
3. In PowerShell, set `$env:XIAOHU_MOD_HOST_API = '1'` and start Xiaohu from that session. Open a **local single-player** save. The host must confirm the session before recording can begin. Unknown and online sessions are ineligible.
4. Press **F2** to open the editor. If it fails to open, check the host build, the loader switch and whether `XIAOHU_NO_MODS` or `VICTORY_NO_MODS` disables loading.

For receipt-based installation and removal, see the [installer guide](tools/INSTALL.md).

## Record and edit

| Shortcut | Default command |
| --- | --- |
| Shift+F4 | Save the last 60 seconds from the rolling buffer, or the available history if shorter. |
| F4 | Start or stop a manual recording. |
| F11 | Toggle the live free camera when camera control is available. |
| Ctrl+E | Request export of the active project, falling back to the active clip. |
| F2 | Toggle the editor. |
| F1 / F7 | Toggle help / stop playback. |
| K | Play or pause. |
| Comma / period | Step one frame backward / forward. |
| Left / right bracket | Decrease / increase playback speed. |
| H | Hide the interface. |

F2, F4, Shift+F4 and F11 are global bindings. The remaining commands require the editor to be open.

1. **Record.** Press **Shift+F4** after the action to save the available rolling history, up to 60 seconds. For a manual take, press **F4** before the action and **F4** again to finish.
2. **Reopen.** Press **F2**, open the gallery and choose the saved clip. Press **K** to play or pause. Scrub or step through the timeline to find the cut.
3. **Edit.** Create a project, add the clip, then trim, split or reorder its segments. Add a marker to a segment, place timed text or a fade, or add a local music file in the project mix. Save the project and reopen it to check the edits. Find your clips and projects under `%LOCALAPPDATA%\ReplayEditor\clips` and `%LOCALAPPDATA%\ReplayEditor\projects`.
4. **Export.** Choose **Export preset** on the Home screen. With the editor open, press **Ctrl+E** for the active project or clip. Follow the progress window. Find the finished output under `%LOCALAPPDATA%\ReplayEditor\exports`. For an archive copy choose lossless FFV1. The HD presets produce H.264 MP4. [Export settings and FFmpeg setup](docs/EXPORT.md)

Picture playback shows the recorded viewpoint. Camera markers store and evaluate a shot plan. Rendering a saved scene from a new angle is still in development. [Feature status](docs/PARITY.md) · [Changes in 0.1.0](CHANGELOG.md)

## Credits and license

The port derives from Redemption Editor and uses GPL-3.0. See the [project notice](NOTICE.md), [license](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md).

## Build on Windows x64

Install the Visual Studio C++ x64 toolchain, Windows SDK and Visual Studio CMake tools
(CMake 3.20+ with Ninja). From the repository root in PowerShell run:

```powershell
.\tools\build.cmd
```

The script configures a Release build, builds the DLL, runs the standalone load smoke
test, and runs CTest. Output is `build`.
The smoke test loads that DLL in its own process, calls its build-version export,
and unloads it. It can run without a game, GPU session or enabled host API. The
`mods` directory also holds the language catalogs when that module is present.
Copy the contents of that directory to the layer's mod directory.

With an x64 Developer Prompt, the equivalent CMake targets are `ReplayEditor`
and `smoke`. Use an out-of-source Ninja build and keep its binary directory,
`TEMP` and `TMP` on E:. To stage a distribution under another E: directory,
use `cmake --install build --prefix build`.

### Full offline test suite

Configure with `BUILD_TESTING=ON` and supply these CMake cache entries:

| Entry | Input | Coverage |
| --- | --- | --- |
| `REPLAY_TEST_TITLE` | Path to the offline title PE fixture | Ped and vehicle readers read the file without launching it. |
| `REPLAY_PICTURE_FFMPEG_SDK`, `REPLAY_FFMPEG_DIR` | FFmpeg development prefix and matching shared DLL directory | Registers `picture_codec_runtime`. A separate build without codec headers exercises `picture_no_encoder`. |
| `REPLAY_TEST_FFMPEG`, `REPLAY_TEST_FFPROBE` | Paths to the FFmpeg and ffprobe executables | Enables the offline export and media verification fixtures. |

Build all targets with `cmake --build <build-dir>` and run
`ctest --test-dir <build-dir> --output-on-failure`. For hardware coverage, check
`Testing/Temporary/LastTest.log` for `Hardware encode and independent decode passed`.
The codec fixture also reports success when the hardware encoder is unavailable.

### Dependencies and export tools

The core DLL uses the Windows SDK. The overlay builds its vendored Dear ImGui core
and DX12 backend. FFmpeg is a separate x64 executable chosen by the exporter.
Install FFmpeg at `mods/ReplayEditor/ffmpeg/ffmpeg.exe`, or supply an absolute executable path to the exporter. Keep any companion DLLs beside the executable.
Run `ffmpeg.exe -encoders` from that directory to inspect the codecs in that build.
Hardware encoding also requires a compatible driver and GPU.

The default build has no vcpkg restore step. If adding a vcpkg dependency, keep the
pinned vcpkg checkout under `<local>\tools\vcpkg`, with downloads, buildtrees,
packages and installed triplets on E:. The build script sets a binary cache under
the build directory. Pass `-DCMAKE_TOOLCHAIN_FILE=<local>\tools/vcpkg/scripts/buildsystems/vcpkg.cmake`
to the build script on the first configure of a fresh build tree. Record the vcpkg
baseline and selected features when adding the dependency.
