# Install Replay Editor on Windows

Players use the switch **Camera suite** in the Xiaohu launcher ([README](../README.md)). This page is for trying a build of your own from a `mods` folder.

For a package with export support, configure with `-DREPLAY_FFMPEG_DIR=E:/path/to/prepared-encoder`. Place `ffmpeg.exe` and its matching runtime DLLs together in that directory, with distribution license texts in `licenses/*.txt`. Run `cmake --install <build-dir> --prefix <stage>` and install from `<stage>/mods`. The exporter resolves `ReplayEditor/ffmpeg/ffmpeg.exe` beside the installed mod DLL.

Close the game. From this checkout, point the installer at the directory containing the built ReplayEditor.dll and its packaged ReplayEditor/lang directory.

```powershell
.\tools\install.ps1 -PackageDir E:\path\to\stage\mods
```

The default destination is the per-user layer folder at `%LOCALAPPDATA%\victory\mods`. To install beside a specific layer executable, pass `-ModsDir E:\path\to\layer\mods` to both commands. Keep a single copy across the layer's search folders because the loader deduplicates filenames.

For a local single-player session, set these before starting the layer from that PowerShell session. They enable the API for every loaded mod, and leave out the check of `suite.txt` that the camera suite's own folder gets. The launcher's **Load mods** master switch must also be on, and **Camera suite** off, or the copy in `camera-suite` is the one that loads.

```powershell
foreach ($n in 'MOD_HOST_API', 'EDITOR_SCENE', 'EDITOR_SCENE_POSE', 'EDITOR_SCENE_THEATRE', 'EDITOR_TITLE_CAMERA') { Set-Item "Env:XIAOHU_$n" 1 }
```

To remove the package or prepare for an upgrade, close the game and run:

```powershell
.\tools\install.ps1 -Uninstall
```

The installer records the SHA-256 of each file it copies. Uninstall verifies the receipt before removing files. If a packaged file has changed, move it aside and retry. Uninstall preserves clips, projects, and unrelated files.

## The folder of a release

`tools/stage-suite.ps1` makes `camera-suite` from a finished build and its commit: the DLL, the texts, the licences, the source of that commit, and `suite.txt`. The host compares `api=` there with the fingerprint of its own `include/xiaohu_mod_api_v4.h` (code only, comments do not count) before it loads the DLL, and says in plain words when the two are of different versions. So a change to that header has to be made in both repositories, and both built again.

## Host compatibility

Host ABI v1 is negotiated in the running layer. Editor startup should call `ReplayEditorHostApi()` from `include/replay_editor_host_check.h` outside loader lock before subscribing to callbacks. A null result means the host lacks the export, declined the requested version (including when disabled), or returned an incompatible table. Leave the editor idle in that case. Copying the package alone cannot establish compatibility with the next running executable.
