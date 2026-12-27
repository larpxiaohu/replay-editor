# Frame export integration

Use one `replay::exporting::Session` per local playback export. Configure a fresh output path, rational frame rate and exact frame count. Supply a finalized project-timeline WAV for audio. Construction acquires the playback clock at frame zero. The session advances by fpsDenominator/fpsNumerator seconds only after draining the preceding frame and releases the clock after sending the final frame.

At Present, call `record` with the acknowledged **project frame index**, the open direct graphics list and the source buffer in PRESENT state. Pass its DXGI colour space as the fourth argument. The v1 overload supports RGBA8/BGRA8 SDR. Run after scene effects and before overlay drawing. The command list remains open and the buffer exits in PRESENT. Ignore repeated frame indices. A missing index or changed surface fails the export.

After the host submits this list, dispatch `drain` on a worker using the same direct queue. The worker signals and waits for a fence, strips D3D12 row padding and writes one packed frame to FFmpeg through a bounded stdin pipe. A slow encoder delays the next clock step. Keep the buffer, list submission and session alive until this completes. Serialize calls. For UI, publish a copy of `Progress` to the UI thread and call `drawProgress` inside the editor window. Forward cancellation to the owner. Poll from the owner during encoding to finalize the movie. A cancellation during pending GPU work takes effect after draining it.

The v1 host table exposes a fixed seconds-per-update mode and a Present counter. Live deterministic export needs a playback acknowledgement for the rendered simulation step and a reliable submission boundary. Leave the export action unavailable until that integration exists. The WARP test supplies those events explicitly.

| Preset | Destination |
| --- | --- |
| H.264, HEVC, AV1 (NVENC, AMF, QSV or software) | New .mp4 file, AAC when audio supplied |
| HDR10 HEVC Main 10 (libx265) or 10-bit AV1 Main (libsvtav1) | New .mp4 file, AAC when audio supplied |
| ProRes, DNxHR HQ | New .mov file, PCM when audio supplied |
| FFV1 | New .mkv file, PCM when audio supplied |
| PNG sequence | New directory containing numbered PNGs starting at 000001 and optional audio.wav |

Hardware encoding depends on the FFmpeg build, adapter and driver. Capture reuses one GPU readback buffer and one packed CPU frame. Only encoded output and the optional WAV sidecar are staged on disk. A completed movie or PNG directory is renamed into place without overwriting an existing destination; a taken name gets a number. See "When something goes wrong" for unfinished films. SDR is the default output. The readback worker preserves encoded 8-bit SDR bytes, quantizes 10-bit SDR, decodes HDR10 PQ and transforms Rec.2020 to Rec.709, or normalizes linear scRGB using 80 nits per unit. SDR diffuse white is 203 nits. Light up to 60 % of it is unchanged; above, a shoulder carries highlights up to about 1000 nits with their hue. Values outside the gamut clip at the sRGB output. YUV presets request limited-range BT.709 matrix conversion. RGB presets retain full range.

For HDR10, set Settings::codec to Codec::HevcHdr10Cpu or Codec::Av1Hdr10Cpu and pass the source colour space to Session::record. These presets accept full-range R10G10B10A2 PQ/BT.2020 or R16G16B16A16_FLOAT linear scRGB. The readback worker preserves PQ code values or converts linear Rec.709 to Rec.2020 before applying ST 2084. It streams full-range RGB48 to FFmpeg for limited-range 10-bit 4:2:0 encoding. Both presets declare a BT.2020/D65 mastering display spanning 0.005 to 1000 nits. This fixed mastering target describes the preset. It is independent of scene light levels.

The standalone test in `tests/export_warp.cpp` builds through the export_warp CMake target. Pass absolute paths for FFmpeg and a fresh destination. The optional third argument selects ffv1, h264, png, hevc-hdr or av1-hdr, and the fourth takes a WAV. The test renders two distinct 66Ã—258 frames on WARP, exercises duplicate suppression and checks the clock and export state. Run tests/export_stream.py with the WARP test executable, FFmpeg executable and build directory to verify decoded frames, HDR highlights, mastering metadata, PNG sidecar and muxed audio. Place ffprobe.exe alongside ffmpeg.exe for the HDR assertions.

## FFmpeg on E:

From the integrated checkout, run the pinned build plan and build in an x64 developer shell using the commands in [the dependency guide](../dependencies/README.md). For development set Settings::ffmpeg to the absolute executable path printed by prepare-ffmpeg.ps1. For installation copy the contents of the built FFmpeg tools directory, including its companion DLLs, to mods/ReplayEditor/ffmpeg/ and include the notices from the dependency guide. With Settings::ffmpeg empty, the session finds ffmpeg.exe there relative to the loaded ReplayEditor.dll. An explicit path takes precedence. A missing executable fails session creation before the clock is acquired.

## Export presets and options

Select **Export preset**, **Codec**, **Quality**, **Motion blur**, **Letterbox**, **Film grain**, and **Chapters** in the editor Export Options panel (or in **Replay Settings** for persistent defaults). These settings apply consistently across picture clip exports, project exports, **3D Replay** scene exports, mixed 3D + picture project exports, and **Frozen Shot** dolly exports.

The 1080p60, 1440p60, 4K30, 4K60, and Vertical 1080×1920p60 delivery presets preserve your chosen delivery MP4 codec (defaulting to H.264 NVENC, or HEVC/AV1 NVENC/AMF/QSV/CPU) and emit `.mp4`. ProRes and DNxHR emit `.mov`, Lossless archive (FFV1) emits `.mkv`, and PNG sequence writes a directory of numbered PNGs plus optional `audio.wav`.

Quality maps to rate-control parameters per encoder (NVENC VBR `-cq` + `-preset`, CPU `-crf`, ProRes profile, DNxHR profile). SDR exports chain the selected colour look LUT, vignette, motion blur (see "Shutter and time-lapse"), `drawbox` cinematic letterbox (2.39:1 / 2.00:1 / 1.85:1), `noise` film grain, and FFMETADATA1 chapter markers when enabled.

The worker adds the preset to the plan's output stem, for example `Ride-4k30.mp4` or `Ride-archive.mkv`. Repeated exports add `-2`, `-3` and so on. If another writer claims the selected name before publication, the job reports failure and preserves the existing file.

Playback plan providers receive the selected preset in the UI snapshot. Supply the base destination and timeline duration (frame count divided by frame rate). Index-dependent composition or playback callbacks must interpret indices at the selected output rate. The worker rounds the duration up to the next whole output frame.

## Controller playback source

A module that implements playback supplies a verified rendered index, requests submission callbacks and returns a
`PlaybackExport` from `Modules::playback_export`. The source owns the playback clock, edited duration in microseconds,
absolute output directory, optional synchronized game WAV and project composition. The default plan writes a new
60 fps FFV1 movie. The controller snapshots project audio, grade and preset at Ctrl+Shift+E and composes each acknowledged
output timestamp before capturing it. F7 and the progress window interrupt a stalled encoder write. A revoked local
session cancels through the same path.

The HDR10 HEVC and AV1 presets preserve source dimensions and frame rate. Their playback module must supply the actual
swapchain colour space via the negotiated Present v2 callback or `Modules::color_space`. Select the original look for HDR10. The colour LUTs operate in SDR.


The installed editor resolves a selected clip or project against the gallery and writes its movie to `Videos\GTA VI` (a redirected data root keeps an `exports` folder of its own). Stored pictures use the clip timestamps and project trims. The project mix is captured after preceding edits have been applied. SDR export supports the selected grade. Choose the original look and HDR10 HEVC or HDR10 AV1 for projects containing native HDR PICT v3 or v6 pictures throughout. Recording those pictures requires the host to identify a PQ or linear scRGB swapchain. Older SDR-only recordings can use the SDR presets.

## Encoders on every PC

The selected codec is a wish. When the first frame arrives, the worker asks the installed FFmpeg to encode eight small frames, scaled to the size of the film, with the settings of the film. If that fails it tries the same format on the other makers' cards, then the processor, and at last the H.264 encoder of Windows:

`H.264 NVIDIA → H.264 AMD → H.264 Intel → libx264 → h264_mf` (HEVC and AV1 the same way, ending in H.264)

No card writes H.264 wider than 4096 pixels, so such a film (5120 x 1440) becomes HEVC on the card. Pictures below 256 x 128 go to the processor. `Progress::encoder` names what is used and `Progress::note` says so when it is not what was asked. ProRes, DNxHR, FFV1 and PNG have no alternative and need none. An encoder that dies on the way is replaced and the film starts again if its pictures can be read again (recorded pictures).

## When something goes wrong

| Event | What the player gets |
| --- | --- |
| Encoder hangs | It is given up after 20 to 30 seconds and rests until the game is started again; the processor takes over where the pictures can be read again. `REPLAY_EDITOR_NO_CARD_ENCODER=1` films on the processor always. FFmpeg ends with the game. |
| Encoder fails | FFmpeg's own message in one sentence. Its output goes to `encoder.log` in the staging folder. |
| Drive below 512 MB at the start | The export is refused with the free space in the message. |
| Drive below 256 MB on the way | The film ends there and is kept as `..._unfinished.mp4`. Sound is cut where the picture ends. |
| Scene closed, game loaded another session, window size changed | The same, with that reason. |
| Player presses cancel | Nothing is left behind. |
| Crash or power cut | The film is written in pieces that play on their own (`hybrid_fragmented`), a key frame every two seconds, flushed to the drive every 15 seconds. The next start of the editor publishes it as `..._unfinished`. `owner.lock` tells a dead export from a running one. |
| Finished film cannot be renamed | It stays in the staging folder and is published at the next start. |

A finished `.mp4` is an ordinary one, with its index at the end. FFmpeg 7.1 or newer is required for `hybrid_fragmented`. `delay_moov` is needed with it: without it the picture starts two frames after the sound. Paths longer than 260 characters work. The PC does not go to sleep during an export.

## World speed in a Frozen Shot

At 0 % (always, unless the player chooses otherwise) the world stands while the film is made. At 4, 6, 12 or 25 % every new picture of the film gives it one step, as long as the picture lasts times that speed (`xiaohu_frozen_step_v1`, `Controller::world_stands_at`). The pictures the game shows meanwhile get none, and none of them is filmed before the step is in it, so the film is even however slow the PC is. The title knows no step under 1/3000 s: what is due and shorter waits for the next picture (3 % at 120 pictures a second: every second one). With motion blur each moment of the shutter counts like a picture.

The preview does not move the world: a step cannot be taken back, and playing the path twice would use the moment up. A second film begins where the first ended. The choice is back at 0 % with every new freeze. The film has no sound, as before. A host without the export does not show the row.

The editor holds the pad and the keys all the while. So that the player does not lower the gun at the first step, the title gets what they held when the world stopped: aim, fire, walking and sprint, or throttle, brake, steering, handbrake and fire from the car (`xiaohu_frozen_hold_v1`, `Controller::hold_player`, said anew for every view of such a film and never else). It goes by the moment of the freeze: hold it while pressing Ctrl+F2. Whoever opens the window first has already let go. The end of the film lets go; so do the end of the freeze, another window in front, a controller that goes, the F1 menu, the player's death and a change of seat. Buttons that open something or get in or out of a car are never held.

In a test script: `dolly world <0, 4, 6, 12 or 25>` and `dolly length <seconds>` before `dolly export`.

## Shutter and time-lapse

For rendered films (3D Replay, mixed projects, Frozen Shot) motion blur is a real shutter: every frame of the film is rendered as eight moments, and the first 2, 4, 6 or 8 of them (90, 180, 270, 360 degrees) are averaged in linear light. The moments the shutter is closed for are skipped, so 180 degrees costs four times the render time and 360 degrees eight times. `Settings::subSamples` counts them; `frames` and `fpsNumerator` count moments. Recorded pictures at normal speed have no moments in between, so FFmpeg blends neighbouring frames (`tmix`) as before.

A 3D film takes the picture the game shows, upscaler included: at a render scale of 0.5 a 1080p film is drawn in 960x544. For films set the render scale to 1.0 (F1); speed does not matter there. In a test script `export options settle=N` (0 to 8, 0 is normal) lets N more pictures of every moment go by before one is taken, so that the upscaler settles on it; the film takes longer, and the trees and the water, which do not wait, move faster in it.

Time-lapse (1x to 120x) multiplies the speed of the camera markers. Recorded sound follows up to double speed and is left out above; project music stays at its own speed. `controller/export_timing.hpp` is the one clock for picture, sound, titles and chapters. Sound is placed anew every 10 ms, so it cannot drift: ten minutes measured under one frame.

A 16:9 game picture inside a wider window loses its black sides, in films and stills.

## FFmpeg: what is delivered

The editor's package contains no FFmpeg. The launcher downloads the "9.1 full shared" build from its publisher (gyan.dev, 105 MB packed, about 235 MB on the drive, SHA-256 pinned) when the player switches the camera suite on. The build is under GPL version 3; its LICENSE and README, with the address of the source of FFmpeg and the list of its libraries, come with the download and must stay beside it. Because the project does not hand the binaries out, the publisher answers for their source. Whoever puts those files into a package of their own takes over that duty: the complete source of FFmpeg and of every library in it, at the same place, for as long as the package is offered.
