# Changelog

## 0.9.1, test version (27 December 2026)

Comes with Xiaohu 3.9.1, and through the launcher's own update of the camera suite.

- **World speed keeps you going.** What you hold when the world stops with Ctrl+F2 (aim, fire, walk, sprint, gas, brake, steering) stays held while the video is made, so a burst of shots goes on in slow motion. Before, the player lowered the gun.
- **A train nearby no longer hangs the game** after the world stood still (mended in Xiaohu 3.9.1 itself).
- **Even pictures with frame generation** while the camera suite is on.
- **Wheels turn** on the cars of a 3D Replay, and their lights are those of the recording.
- **Frozen Shot** also begins with nothing but sky in the picture.
- Recordings with frame generation lose no pictures at low frame rates.
- Street things such as cones no longer stand there twice in a 3D Replay.

## 0.9.0, test version (27 December 2026)

Comes with Xiaohu 3.9 as the folder `camera-suite`, and works with that version alone. Off until it is switched on.

- **New design.** Pages across the top, the film strip along the bottom, settings on the right, the picture free in the middle. Mouse, keyboard and controller.
- **3D Replay.** Play a recording back as a real scene: fly around it, set camera keys, follow people and cars, save stills and films.
- **Frozen Shot.** Stop the world and fly the camera through it, with stills and films.
- **Director.** Place people, cars and props, choose hour and weather, and film the scene.
- **Film.** Several clips as one film: cuts on the beat of a song, transitions, titles, sound lanes.
- **Recording.** An even 30 samples a second, takes of any length, a rolling buffer that can be switched on, and far less work on a busy processor.
- **Camera path and people belong to the same moment** in films and in the live replay, so a car no longer jumps back and forth by one step.
- **World speed.** In a Frozen Shot the world can creep on at 4, 6, 12 or 25 % while the video is made: slow motion that stays smooth on any PC.
- **19 ready-made animations** in the Director that really are in this game.

### Known to be unfinished

- People far away slide in a 3D Replay, the wheels of moving cars do not turn, and some parked cars come back in another colour.
- Smoke, fire and broken pieces are not played back.
- Frozen Shot does not start while only sky is in the picture.
- In the Director, hands stay empty for phone, cigarette and drink.
- Recordings made with versions before 0.9 do not hold the clothes, so people wear others there.
- Tried on one PC with an NVIDIA card. AMD and Intel cards are not tried.

## 0.1.0 — first-playable candidate

- Save rolling history or a manual take, then reopen timestamped pictures and captured game audio in the clip gallery.
- Assemble clips on a project timeline. Save trims, splits, camera markers, text, transitions and project audio settings.
- Export the selected clip or project through FFmpeg. Options include H.264 delivery presets, lossless FFV1 and native HDR output for compatible recordings.
- Preserve capture gaps in newer picture tracks. Preview, playback and export share the world-space camera marker evaluator.

The integrated Release DLL passed 62 offline tests. The synthetic-host milestone checks decoded video, stereo samples and their presentation times. Live acceptance is pending. [Known limits](KNOWN-LIMITS.md)
