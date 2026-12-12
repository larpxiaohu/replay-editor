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

Hardware encoding depends on the FFmpeg build, adapter and driver. Capture reuses one GPU readback buffer and one packed CPU frame. Only encoded output and the optional WAV sidecar are staged on disk. A completed movie or PNG directory is renamed into place without overwriting an existing destination. A process crash can leave partial output in the staging directory. SDR is the default output. The readback worker preserves encoded 8-bit SDR bytes, quantizes 10-bit SDR, decodes HDR10 PQ and transforms Rec.2020 to Rec.709, or normalizes linear scRGB using 80 nits per unit. SDR diffuse white is 203 nits. Values beyond SDR white or gamut clip at the sRGB output. YUV presets request limited-range BT.709 matrix conversion. RGB presets retain full range.

For HDR10, set Settings::codec to Codec::HevcHdr10Cpu or Codec::Av1Hdr10Cpu and pass the source colour space to Session::record. These presets accept full-range R10G10B10A2 PQ/BT.2020 or R16G16B16A16_FLOAT linear scRGB. The readback worker preserves PQ code values or converts linear Rec.709 to Rec.2020 before applying ST 2084. It streams full-range RGB48 to FFmpeg for limited-range 10-bit 4:2:0 encoding. Both presets declare a BT.2020/D65 mastering display spanning 0.005 to 1000 nits. This fixed mastering target describes the preset. It is independent of scene light levels.

The standalone test in `tests/export_warp.cpp` builds through the export_warp CMake target. Pass absolute paths for FFmpeg and a fresh destination. The optional third argument selects ffv1, h264, png, hevc-hdr or av1-hdr, and the fourth takes a WAV. The test renders two distinct 66Ã—258 frames on WARP, exercises duplicate suppression and checks the clock and export state. Run tests/export_stream.py with the WARP test executable, FFmpeg executable and build directory to verify decoded frames, HDR highlights, mastering metadata, PNG sidecar and muxed audio. Place ffprobe.exe alongside ffmpeg.exe for the HDR assertions.

## FFmpeg on E:

From the integrated checkout, run the pinned build plan and build in an x64 developer shell using the commands in [the dependency guide](../dependencies/README.md). For development set Settings::ffmpeg to the absolute executable path printed by prepare-ffmpeg.ps1. For installation copy the contents of the built FFmpeg tools directory, including its companion DLLs, to mods/ReplayEditor/ffmpeg/ and include the notices from the dependency guide. With Settings::ffmpeg empty, the session finds ffmpeg.exe there relative to the loaded ReplayEditor.dll. An explicit path takes precedence. A missing executable fails session creation before the clock is acquired.

## Export presets

Select **Export preset** on the editor Home screen. The selection applies to clip and project exports, including Ctrl+E, until the editor exits. The default uses the playback plan's encoder, destination and frame rate.

The 1080p60, 1440p60, 4K30, 4K60 and vertical 1080Ã—1920p60 presets use software H.264 in MP4. They center-crop the captured image to the chosen aspect ratio before scaling. Preset frame rates drive the fixed-step clock and the encoder together. Lossless archive writes the captured SDR pixels at the plan's original size and rate using FFV1 in Matroska. HDR input still passes through the capture path's SDR conversion.

The worker adds the preset to the plan's output stem, for example `Ride-4k30.mp4` or `Ride-archive.mkv`. Repeated exports add `-2`, `-3` and so on. If another writer claims the selected name before publication, the job reports failure and preserves the existing file.

Playback plan providers receive the selected preset in the UI snapshot. Supply the base destination and timeline duration (frame count divided by frame rate). Index-dependent composition or playback callbacks must interpret indices at the selected output rate. The worker rounds the duration up to the next whole output frame.

## Controller playback source

A module that implements playback supplies a verified rendered index, requests submission callbacks and returns a
`PlaybackExport` from `Modules::playback_export`. The source owns the playback clock, edited duration in microseconds,
absolute output directory, optional synchronized game WAV and project composition. The default plan writes a new
60 fps FFV1 movie. The controller snapshots project audio, grade and preset at Ctrl+E and composes each acknowledged
output timestamp before capturing it. F7 and the progress window interrupt a stalled encoder write. A revoked local
session cancels through the same path.

The HDR10 HEVC and AV1 presets preserve source dimensions and frame rate. Their playback module must supply the actual
swapchain colour space via the negotiated Present v2 callback or `Modules::color_space`. Select the original look for HDR10. The colour LUTs operate in SDR.


The installed editor resolves a selected clip or project against the gallery and writes its movie under `%LOCALAPPDATA%/ReplayEditor/exports`. Stored pictures use the clip timestamps and project trims. The project mix is captured after preceding edits have been applied. SDR export supports the selected grade. Choose the original look and HDR10 HEVC or HDR10 AV1 for projects containing native HDR PICT v3 or v6 pictures throughout. Recording those pictures requires the host to identify a PQ or linear scRGB swapchain. Older SDR-only recordings can use the SDR presets.
