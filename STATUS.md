# Replay Editor integration status

## Release build provenance

| Item | Verified value |
| --- | --- |
| Source commit | `4be0af5329e6867d4fd160597edd2aa56fc60dc5` |
| ReplayEditor.dll SHA-256 | `2e68e8f6704e691d650edaa798071a208289662cdbef536f08da67e6a7a47399` |
| Local artifact | `build` |
| Build | MSVC x64 Release, FFmpeg 9.1 shared SDK |

## Offline verification

All 62 CTests passed, including installed-DLL recording and export, native HDR project export, hardware codec decoding, optional offline title readers, audio timestamps and pose cleanup. The dolly preview, playback and rendered export fixtures cover the shared world-space camera evaluator. The milestone uses a synthetic host and rejects a remux with its audio delayed by 125 ms. The full log is at `build`.

The standalone hardware H.264 capture fixture passed its encode, seek, gap and queued-submission checks. Three picture tests also passed in a build without the FFmpeg SDK. PICT v2 retains its H.264 layout. PICT v4–v6 preserve disarmed intervals for BC1, H.264 and native HDR respectively.

## Live host requirements

Saved picture tracks reproduce the recorded viewpoint. Alternate-angle scene replay still needs scene reconstruction and a host renderer. Live recording requires an authoritative local single-player epoch. Coherent entity capture requires a title-safe sampling boundary. Free camera requires a verified pre-cull view callback. Deterministic scene export requires a simulation-step identifier matched to the submitted frame, and native HDR capture requires explicit swapchain colour-space metadata. Live game behavior and sustained capture throughput remain unverified.
