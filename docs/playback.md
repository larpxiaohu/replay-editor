# Playback from captured frames

Play recorded colour frames for clips that contain a picture track. A clip with only entity transforms needs a scene renderer. Report that capability to the timeline when opening the clip. A picture track supports scrubbing, cuts, playback speed, and colour grading. Its viewpoint, occlusion, and focus are baked in. Disable free-camera and 3D camera markers for this track. Slowing down holds frames between capture timestamps.

## Evidence for the title-driven alternative

The reference replay_playback_puppets.cpp keeps cloned actors rendering, maps recorded bones to the clone skeleton, and manages animation LOD. Reproducing that behaviour needs actor ownership, skeleton compatibility and authority over the pose at the correct animation phase.

The layer team's coop-ghost.md reports that CLONE_PED completed asynchronously and its clone followed the player's position and heading in the coop-ghost-r2 experiment. The two other reported experiments encountered invalid handles, including a crash during GC sweep after a spawn fallback. A successful position update establishes root motion only. coop-natives-move.md identifies an entity rotation setter, and coop-natives-vehicle.md identifies a vehicle creation request with script dependencies and asynchronous completion. None of these observations demonstrates replay of arbitrary skeletons, vehicle articulation, appearance or world state. Findings here are from the existing reports under <local>\post/notes, with no new title execution.

A live backend would need a host-owned script-thread queue, lifetime-safe asynchronous spawn and teardown, a verified post-animation pose stage and a way to isolate replay actors from missions and AI. A Present callback is the wrong ownership boundary. Keep live calls out of playback until these conditions can be demonstrated across seek, clip change and cancellation.

## Prototype and integration

src/playback/frame_clip.h owns an immutable copy of each appended RGBA8 picture, strips source row padding, and selects by clip-relative integer microsecond PTS. sample(t) returns the newest frame at or before t, including on a backward seek. An empty track and times before its first frame return null. The final frame holds until the caller ends the clip. Construction fixes the resolution and decoded pixel payload budget. Invalid layouts, duplicate or decreasing timestamps, and excess payload are rejected before copying. This small decoded segment is for testing and a bounded decode window. At 1920 x 1080 and 30 fps, sixty seconds of raw RGBA8 would need about 13.9 GiB before overhead.

1. re-hostapi and re-recorder need to confirm local single-player before enabling acquisition. Treat an unknown session as ineligible. Capture the game image before editor drawing and exclude replay output from the recorder. Retain owned copies only; recycle GPU resources after their fences complete. On resize or colour-space change, begin a new segment.
2. re-clipfmt and re-recorder need a timestamped compressed picture track with extent, format, colour metadata, keyframe index and duration. Historical or entity-only clips cannot supply missing pictures. Decode off the Present thread and publish completed segments. On a seek outside the cache, invalidate the old request and decode forward from the preceding keyframe.
3. re-overlay should upload the selected picture and composite it before editor controls, respecting aspect ratio, output colour space and GPU lifetimes. This prototype accepts SDR RGBA8. Preserve HDR precision in a separate format-aware track before offering HDR playback.
4. re-export samples the same source time as the preview for each output frame. re-audio maps that time to audio samples. re-ui owns trims, speed mapping, the exclusive clip end and the indication for missing pictures. Leave source timestamps unchanged.

The standalone tests/playback_frame_clip.cpp exercises padded rows, source lifetime, seeks, gaps, endpoint holds, invalid lengths and payload exhaustion. It requires only a C++17 compiler. Capture, codec, presentation, audio sync and full-title behaviour remain integration work.
