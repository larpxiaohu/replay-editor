# Install Replay Editor on Windows

For a package with export support, configure with `-DREPLAY_FFMPEG_DIR=E:/path/to/prepared-encoder`. Place `ffmpeg.exe` and its matching runtime DLLs together in that directory, with distribution license texts in `licenses/*.txt`. Run `cmake --install <build-dir> --prefix <stage>` and install from `<stage>/mods`. The exporter resolves `ReplayEditor/ffmpeg/ffmpeg.exe` beside the installed mod DLL.

Close the game. From this checkout, point the installer at the directory containing the built ReplayEditor.dll and its packaged ReplayEditor/lang directory.

```powershell
.\tools\install.ps1 -PackageDir E:\path\to\stage\mods
```

The default destination is the per-user layer folder at `%LOCALAPPDATA%\victory\mods`. To install beside a specific layer executable, pass `-ModsDir E:\path\to\layer\mods` to both commands. Keep a single copy across the layer's search folders because the loader deduplicates filenames.

For a local single-player session, set `$env:XIAOHU_MOD_HOST_API = '1'` before starting the layer from that PowerShell session. The proposed launcher patch in `patches/launcher-mod-host-api.patch` sets the same flag for subsequent launches. This setting enables the API for every loaded mod. The launcher's **Load mods** master switch must also be on.

To remove the package or prepare for an upgrade, close the game and run:

```powershell
.\tools\install.ps1 -Uninstall
```

The installer records the SHA-256 of each file it copies. Uninstall verifies the receipt before removing files. If a packaged file has changed, move it aside and retry. Uninstall preserves clips, projects, and unrelated files.

## Host compatibility

Host ABI v1 is negotiated in the running layer. Editor startup should call `ReplayEditorHostApi()` from `include/replay_editor_host_check.h` outside loader lock before subscribing to callbacks. A null result means the host lacks the export, declined the requested version (including when disabled), or returned an incompatible table. Leave the editor idle in that case. Copying the package alone cannot establish compatibility with the next running executable.
