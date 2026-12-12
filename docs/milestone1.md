# Milestone 1 fake-host test

Build `milestone1_host` and run `ctest -R "^milestone1$" --output-on-failure` from the build directory. CMake registers this test when it finds Python 3, ffmpeg and ffprobe. It needs Windows x64 with D3D12 WARP. The Python driver creates a temporary gallery inside the build directory.

The host loads a DLL through the production bootstrap, registers the controller callbacks and injects Present, submission, PCM and keyboard events. Three 64×64 frames at 8 fps have distinct colors, stereo samples, clock hours and character positions. An earlier snapshot is outside the 60-second window. Shift+F4 saves the retained clip. The test clears the synthetic source, enumerates the gallery, opens its file, decodes the three timestamped SNAP/ETRK records, samples the PICT and WAV tracks after the playback shortcut, and uses Ctrl+E to export. FFmpeg decodes the final Matroska file with its FFV1 decoder. The Python driver checks every output RGBA byte and every interleaved stereo sample in order. It verifies video presentation at 0, 125 and 250 ms and continuous audio from 0 to 375 ms. A stream-copy remux with audio delayed by 125 ms must fail the timing check.

## Boundaries supplied by the harness

| Boundary | What the test supplies |
| --- | --- |
| Installation and session authority | A test executable loads the fixture DLL by path and exports the v1 API and a constant confirmed-local epoch. The installed mod loader, identity checks, online detection, epoch transitions, callback removal and game shutdown require separate coverage. The ordinary DLL still uses its default module factory. |
| Input and delivery | Synthetic Win32 key events go directly to the registered input callback. Host OS focus, physical input devices, window message routing, and real callback scheduling are outside this fixture. |
| Game and GPU | One WARP device, direct queue, reusable SDR offscreen target and command list stand in for the swapchain. The host sends a submission notification and waits on its fence. It drains the real BC1 picture worker before saving. Hardware queues, frame generation, backpressure, resize, device loss, HDR and real-world frame timing require host validation. |
| Simulation state | A fixture entity source supplies a known character transform and world clock at each tick. ETRK encoding, the recorder ring and SNAP persistence run normally. Collection from a coherent title snapshot, live handle/pose lifetime, other entity channels and title writeback are outside the fixture. |
| Audio | Synthetic 48 kHz stereo PCM goes through the registered final-mix callback. WAV encoding, reopening, preview sampling and muxing are real. Output devices, audible monitoring, mixer jitter and clock drift require device tests. |
| Save and gallery services | A test clip sink uses a staged SNAP file, appends production PICT and a fixture-tagged WAV payload, and saves through the clip formatter. It knows the simulation's clip bounds. The adapter enumerates and opens the one saved item and supplies its selection to the editor. Production multi-track orchestration, background saves, audio track registration, UI selection and gallery lifecycle need wiring. |
| Playback and export clock | The test samples reopened picture and audio data, presents the solid picture on the WARP surface and acknowledges its index. The test clock advances one tick per export step. Game pause/step/resume, full-texture presentation, interactive timeline timing, live entity replay and hardware display are outside its scope. The controller export worker, GPU readback, FFmpeg process and muxer run normally. |

The track dependencies are `re/re-pictrack` (600e334), `re/re-recorder-tracks` (f25a492) and `re/re-entities-world` (a53d601).
