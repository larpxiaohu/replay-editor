# Replay Editor 0.9

> **Test version.** Ready to use in [Xiaohu](https://github.com/larpxiaohu/xiaohu-launcher/releases/latest) 3.9 and newer: launcher, page **Mods**, **Camera suite**. From 3.9.1 on the launcher fetches newer versions of it from here by itself. This repository holds its source. It does nothing useful with Xiaohu 3.8.1 or older.
>
> **Keep a copy of your saves** before you try a build of your own. What does not work yet stands in [Known limits](KNOWN-LIMITS.md) and in the [changelog](CHANGELOG.md).

Record local single-player sessions under Xiaohu, reopen clips in recorded-view playback or **3D Replay** (alternate-angle scene replay on v4 hosts), fly a live **Frozen Shot** bullet-time camera, assemble multi-clip projects with camera markers, filters, styled titles, transitions, and multi-lane audio, and export directly to hardware-accelerated MP4/MOV/MKV/PNG or lossless PNG stills.

See [Feature parity](docs/PARITY.md) · [Known limits](KNOWN-LIMITS.md) · [Export settings & FFmpeg](docs/EXPORT.md)

## Install the mod

A release of Xiaohu has the editor in its folder `camera-suite`:

1. Open the launcher, page **Mods**, and switch **Camera suite** on. The first time it also fetches FFmpeg (105 MB).
2. Press PLAY and open a **story mode** save.
3. Press **F2** to open the editor (or **F1** inside the editor for the full controls & gamepad reference).

The same switch is in Xiaohu's F1 menu and is `XIAOHU_CAMERA_SUITE=1` in `victory-settings.txt`. **Remove** on the launcher's page takes the editor and FFmpeg out and leaves your recordings. How that folder is made: `tools/stage-suite.ps1`. To try a build of your own from a `mods` folder, see the [installer guide](tools/INSTALL.md).

## Key features

- **Capture & Clip Gallery:** manual takes of any length (**F4**) and a rolling buffer of up to 10 minutes (**Shift+F4**, off until switched on in Replay Settings), capturing picture tracks (H.264/BC1/HDR), game audio PCM, and 3D `ETRK` v2/v3 entity/skeleton tracks. Browse clips with thumbnails, favourites, archive, sort/filter, 3D badge, and **Set Thumbnail** from any playhead frame.
- **3D Replay & Scene Actors:** Re-enter saved 3D scenes on v4 hosts, fly freely, orbit/follow/look-at any recorded actor or bone from the **Scene Actors** panel, save full-resolution **3D Replay PNG stills** (**P** or **Save 3D Still**), and export 3D clips or mixed 3D + picture projects.
- **Frozen Shot (Bullet-Time Free Camera):** Press **Ctrl+F2** in-game, or choose it on the first page of the editor, to freeze time, fly freely, place dolly waypoints, preview, capture stills, or export dolly shots using your chosen codec/container — with full keyboard and gamepad support (`Pad B` remove last waypoint, `Pad Y` save still, `Pad Back` toggle banner, D-pad Up/Down FOV). In flight mouse and pad move the camera: **F2** (View + Y) opens the window with its buttons, the export and the way back to the game.
- **Camera Markers & 14 Shake Presets:** Keyframe camera modes (Recorded, Free, Front/Back/Side/Top, Look At, Attached), blends (Cut, Linear, Smooth, Spline, Ease, Dolly), per-marker speed (5%–200%), FOV, focus/DoF, and **14 deterministic shake presets** (including damped one-shot Gunshot and Explosion) with Copy/Paste/Duplicate (`Ctrl+C`/`Ctrl+V`) and 64-step **Undo/Redo** (`Ctrl+Z`/`Ctrl+Y`).
- **12 Colour Looks & Fine Grading:** Original, Warm, Cool, Noir, Vintage, High Contrast, Sepia, Bleach Bypass, Teal & Orange, Vivid, Matte, and Western, plus Intensity, Saturation, Contrast, Brightness, and Vignette — applied identically to picture exports, 3D Replay exports, mixed exports, Frozen Shot exports, and PNG stills.
- **Styled Titles & 14 Transitions:** Timed titles/captions with position presets, X/Y, font size, alignment, text & card colours, drop shadow, and fade-in/out ms (`OVLY` v2), plus 14 transitions (Black/White fades, Dissolve, Dip to Black/White, Wipes L/R/U/D, Iris In/Out, Cinematic Bars).
- **Multi-Lane Audio:** Game PCM plus Score, looping Ambience (loop points + crossfade), and one-shot Effects tracks (local WAV/FLAC/MP3/OGG via FFmpeg) with per-lane gain, mute/solo, fades, and game-audio ducking.
- **Flexible Export Pipeline:** H.264 / HEVC / AV1 (NVENC, AMF, QSV, CPU) `.mp4` with `+faststart`, ProRes / DNxHR `.mov`, lossless FFV1 `.mkv`, PNG sequence, and HDR10 HEVC/AV1 — plus Resolution/FPS Presets, Quality (Low/Medium/High/Ultra), Motion Blur (Off / 90° / 180° / 270° / 360°), Cinematic Letterbox (2.39:1 / 2.00:1 / 1.85:1), Film Grain, and FFMETADATA1 Chapter Markers.
- **Finished Movies, Live Settings & 14 Languages:** Browse, preview, open folder, or delete exports from **Finished Movies**. Change language (14 catalogs), shortcuts, export defaults, UI scale (80%–125%), or REC indicator mode in **Replay Settings** and apply live with restart persistence. Full keyboard + **gamepad navigation** across every panel and modal, plus a context-aware **F1 Help / Controls** overlay.

## Default shortcuts

| Shortcut | Default command |
| --- | --- |
| Shift+F4 | Save what the rolling buffer holds (switch it on in Replay Settings first). |
| F4 | Start or stop a manual recording. |
| Ctrl+F2 | Stop time and fly the camera (Frozen Shot). |
| F2 | Toggle the editor window. |
| Ctrl+Shift+E | Export the active project, falling back to the active clip. |
| P | Save a lossless PNG still (clip, project, live 3D Replay, or Frozen Shot). |
| F1 | Toggle the context-aware Controls & Help overlay. |
| F7 | Stop playback or cancel an active export. |
| K | Play or pause. |
| Comma / Period | Step one frame backward / forward. |
| `[` / `]` | Decrease / increase playback speed. |
| Ctrl+Z / Ctrl+Y | Undo / redo timeline and marker edits. |
| Ctrl+C / Ctrl+V | Copy / paste selected camera marker settings. |
| H | Hide or show the editor interface. |

F2, F4, Shift+F4, and Ctrl+F2 are global bindings, chosen so that none of them is one of Xiaohu's own keys. On a controller, View + Y opens the editor and View + X records. While flying in a clip: M (A) sets a camera key, Left / Right (D-pad) move one second in time, V (X) plays the shot, Ctrl+Z (B) takes the last change back, F2 (View) returns to the editor. While flying in the Director's scene: M (A) puts the chosen actor before the camera, P (Y) takes a photo, F2 (View) returns to the editor. In the editor LB and RB change the page, and on the film and camera pages a press to the left leads from the panel to the time line. Every key can be changed under Replay Settings; the remaining commands apply while the editor (or 3D Replay / Frozen Shot) is active.

## Credits and license

Derived from Redemption Editor under GPL-3.0. See [NOTICE.md](NOTICE.md), [LICENSE](LICENSE), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Build on Windows x64

Install Visual Studio C++ x64 build tools, Windows SDK, and CMake 3.20+ with Ninja. The build goes to `build`, or to the folder in `REPLAY_BUILD_ROOT`:

```powershell
.\tools\build.cmd
```

With an x64 Developer Prompt, configure with `-DBUILD_TESTING=ON` and supply `REPLAY_PICTURE_FFMPEG_SDK`, `REPLAY_FFMPEG_DIR`, `REPLAY_TEST_FFMPEG`, and `REPLAY_TEST_FFPROBE` to run the full offline CTest suite (`cmake --build <build-dir>` then `ctest --test-dir <build-dir> --output-on-failure`). Stage a distribution with:

```powershell
cmake --install <build-dir> --prefix <build-dir>\stage
```
