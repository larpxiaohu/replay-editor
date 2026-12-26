# Changelog

## 0.9.0, test version (26 December 2026)

Needs the camera interface of Xiaohu 3.9, which is not released yet. Source only.

- **New design.** Pages across the top, the film strip along the bottom, settings on the right, the picture free in the middle. Mouse, keyboard and controller.
- **3D Replay.** Play a recording back as a real scene: fly around it, set camera keys, follow people and cars, save stills and films.
- **Frozen Shot.** Stop the world and fly the camera through it, with stills and films.
- **Director.** Place people, cars and props, choose hour and weather, and film the scene.
- **Film.** Several clips as one film: cuts on the beat of a song, transitions, titles, sound lanes.
- **Recording.** An even 30 samples a second, takes of any length, a rolling buffer that can be switched on, and far less work on a busy processor.
- **Camera path and people belong to the same moment** in films and in the live replay, so a car no longer jumps back and forth by one step.

### Known to be unfinished

- People in a 3D Replay: loose clothes and long hair can stand off the body. Recordings made with older versions do not hold the clothes, so people wear others there.
- Car wheels do not turn in a 3D Replay, and people far away slide.
- A Frozen Shot far from the player, saves after a scene, and living people beside a paused scene are not tested enough.
- Not tested in the game as a whole in this state. It compiles, and 133 of its 141 offline tests pass. The eight others: controller navigation and texts of the new pages, one colour look, one Director start, and four full recordings with export.

## 0.1.0 — first-playable candidate

- Save rolling history or a manual take, then reopen timestamped pictures and captured game audio in the clip gallery.
- Assemble clips on a project timeline. Save trims, splits, camera markers, text, transitions and project audio settings.
- Export the selected clip or project through FFmpeg. Options include H.264 delivery presets, lossless FFV1 and native HDR output for compatible recordings.
- Preserve capture gaps in newer picture tracks. Preview, playback and export share the world-space camera marker evaluator.

The integrated Release DLL passed 62 offline tests. The synthetic-host milestone checks decoded video, stereo samples and their presentation times. Live acceptance is pending. [Known limits](KNOWN-LIMITS.md)
