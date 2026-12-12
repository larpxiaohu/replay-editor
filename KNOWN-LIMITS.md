# Known limits in 0.1.0

- **Recorded viewpoint only.** A saved picture contains the surfaces visible at capture time. Moving a marker cannot reveal the far side of an actor. Alternate-angle scene replay is in development and requires reconstruction of historical actors, vehicles and world state, plus a host renderer.
- **Live first-play pending.** The installed DLL and synthetic-host fixtures cover recording, reopening, editing and export offline. In-game menu input, visible playback, audible sync, sustained capture throughput and restoration of normal timing after export still need an interactive run.
- **Local session required.** Recording needs an authoritative local single-player session from the host. Enabling the API alone cannot establish that status.
- **History can be shorter than 60 seconds.** Memory limits, busy readback slots and disarmed intervals can shorten coverage or leave gaps.
- **Host-dependent camera and timing.** F11 needs a verified view callback before the game decides which objects to draw. Coherent entity capture needs a title-safe sampling point. Deterministic scene export needs a simulation step matched to its submitted frame.
- **Export dependencies.** The chosen codec must be available in the installed FFmpeg build. Hardware encoders also depend on the adapter and driver. Native HDR requires explicit swapchain colour-space metadata and HDR pictures throughout the selection. Keep imported music accessible at its saved local path.

See the [verification record](STATUS.md) for the tested DLL and the [feature checklist](docs/PARITY.md) for outstanding work.
