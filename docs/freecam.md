# Free camera integration

Keep one replay::freecam::Controller on the scene-camera thread. Queue the input router's Command::toggle_freecam on a Ctrl+F2 press. At the pre-view update, pass the live viewport to toggle(), then call update() with a fresh per-frame viewport copy, the held controls, settings and elapsed wall-clock seconds. Submit the copy only on success. Call stop() on focus loss, editor teardown, session change or camera capability loss.

WASD moves, E/Q rises or descends, arrows turn, Z/C roll, Page Up/Down zoom, Shift accelerates and Ctrl slows movement. The keyboard() helper takes held keys and relative mouse deltas normalized by the input adapter. A gamepad adapter can supply Input axes directly with analog enabled.

Flight calculations use metres and positive Z up. The Scarlett adapter uses identity world coordinates. See CAMERA.md for the title gravity vectors and the basis for metric scale. Walk and collision require ground and sweep callbacks in that same frame. Follow and target selection primitives accept snapshots provided by the playback controller.

The synthetic viewport test in tests/freecam.cpp expects the camera header from re-camera. It covers pose handoff, forward flight, release and invalid-camera shutdown. A live pre-view callback and input dispatch are required for in-game use.

Supply the recorded subject position at the playhead in World::recordedFocus on each update. Settings::focusRadius defaults to 100 metres. An empty focus allows unrestricted flight. Zero radius pins the camera in open space. Ground clearance is opt-in via clampGround and defaults to 0.35 metres. Walk uses walkHeight instead. Both use the ground probe before sweeping the proposed move. Missing ground samples leave altitude under flight control. A wall can delay re-entry after the recorded focus jumps.

Classic flight eases towards baseSpeed or fastSpeed using moveResponse. Ctrl applies slowFactor and both speeds use speedScale. Drone flight uses its own acceleration and drag.
