# Director staging on Xbox Series retail 1.0.2.1

**Status (Wave 4, Mod API v4).** Director staging is now implemented on the editor side on top of the host Mod API v4 scene theatre (`XIAOHU_MOD_HOST_API=1`, `XIAOHU_EDITOR_SCENE=1`, plus optional `XIAOHU_EDITOR_SCENE_POSE=1`, `XIAOHU_EDITOR_SCENE_THEATRE=1`, and `XIAOHU_EDITOR_TITLE_CAMERA=1`), while keeping full offline draft authoring and `.vdir` scene save/load when v4 staging is unavailable.

## Implemented capabilities (editor side)

- **Cast catalogue & validation (`include/replay/director.hpp`, `src/director/director.cpp`)**: Player Clone (`XIAOHU_PUPPET_DESC_CLONE_PLAYER`), unique ped/vehicle models extracted from recorded `ETRK v2/v3` clips and live `on_scene_capture` snapshots, plus user-entered 64-bit model hashes validated against the host via disposable hidden probe puppets (`DirectorRuntime::start_model_validation`).
- **Placement, heading & appearance**: Free-camera placement (`camera_placement_position`, `camera_facing_heading_degrees`), direct XYZ/heading controls matching title basis convention (`heading 0 = +Y`), ped outfits (`XIAOHU_PUPPET_DESC_APPLY_OUTFIT` / `puppet_set_appearance`), vehicle paint/dirt appearance, and ped vehicle seating.
- **Poses from recorded clip frames**: `capture_pose_from_frame` extracts normalized `XiaohuBoneQts` skeleton slices (preserving `DUAL_BANK` / `ACCUM_ONLY` / `AUTO` flags) from any open clip's `ETRK` frame and injects them via `scene_apply_frame` (`XIAOHU_SCENE_POSE_OVERRIDE`).
- **Weather, time of day & world theatre**: Observed/recorded/custom weather hash selection and transition blend (`weather_from`, `weather_to`, `weather_blend`), hour/minute calendar override (`calendar[8]`), and configurable theatre isolation (`PAUSE_SCRIPTS`, `ZERO_DENSITY`, `SUPPRESS_SPAWNS`, `FREEZE_AMBIENT`, `HIDE_PLAYER`, always with `SAVE_GATE`).
- **Rehearse, Action, Cut & reversible Teardown (`include/replay/director_runtime.hpp`, `src/director/director_runtime.cpp`, `src/controller/director_controller.cpp`)**:
  - **Rehearse** acquires a save-gated v4 scene lease and live-syncs actors, poses, appearances, weather, and time on every Present tick.
  - **Action / Cut** records a manual take (`Recorder` + `picture::Track`) while the director scene stays staged, saving the take into the Clip Gallery.
  - **Teardown** (and automatic epoch-loss/unload cleanup) stops active recording, releases free camera, restores the pre-rehearsal calendar snapshot, destroys all host puppets, and calls `scene_exit` so weather, clock, ambient actors, live player, scripts, and save gate return to normal.
- **Persistence & scripted verification**: Atomic `.vdir` scene save/load/list/delete under `<root>/director/` and `director ...` verbs in `REPLAY_EDITOR_TEST_SCRIPT`.

## Historical Wave 1 baseline assessment

Below is the original Wave 1 static assessment kept for reference:

**Decision. No-go for applying a scene to the live title. Go for authoring a shot list offline.** A scene draft can store an actor description, requested local time, weather description and location bookmark. Mark them as requested settings. Opening a draft should never move the player or alter the world. Recorded pictures can illustrate the original shot from its captured viewpoint.

## What the layer can provide

The ASI loader in apps/xiaohu/src/mods.rs loads native plugins. The inspected host header (post/re-hostapi at 919a05eb3, include/xiaohu_mod_api.h) exposes frame callbacks, bounded title-image access and simulation clock control. It exposes no title script dispatcher or command completion callback. The reference uses RDR2 script services for streaming focus, collision and clock setting in src/script_clip_world.cpp (201910a). Their names describe dependencies only. The host Present callback runs at a graphics boundary and cannot establish ownership of script or simulation state.

| Choice | Evidence on this title | What would warrant enabling Apply |
| --- | --- | --- |
| Actor | The earlier coop-ghost-r2 experiment reported an asynchronous player clone that followed root movement. Other spawn attempts produced invalid handles and a garbage-collection crash. A selectable cast or working model catalogue has yet to be demonstrated. | Start with one disposable player clone. Queue on the owning script thread, await completion, validate handle generation, and demonstrate release after cancellation and despawn. Arbitrary cast selection also needs model streaming, appearance compatibility and asset release. |
| Time of day | The world reader identifies calendar fields down to milliseconds. Host pause, scale and fixed step affect simulation progression. A title calendar setter with defined date rollover and script interactions is still missing. | Demonstrate a temporary hour/minute override on the world update thread, exercise midnight and release it while normal time progression resumes. Exclude mission-controlled time and prevent staging state from entering saves. |
| Weather | The layer already manages story weather on the title weather-update thread under its lock. Capture research distinguishes the scheduler, forced holds and active blend endpoints/weight. The Game, Story and Varied startup choices select policies. | Add a scoped title-side weather request with a validated type catalogue. Respect mission ownership, detect an intervening scheduler change, and release only the editor-owned hold. Verify visible endpoints and transition completion for each supported policy. |
| Place | A saved transform can identify a desired mark. The reference separately requests scene and collision loading. The inspected host contract supplies neither a destination-readiness signal nor a placement operation. | First place only a disposable actor in the already loaded area. Require a ground/collision query and a generation-checked placement command. Remote locations also need streaming focus, interior identity, bounded waits and cancellation with focus release. |

## Session lifetime and validation

Require the host to identify a loaded local single-player world on a verified build. The proposed recording epoch is currently unresolved. A network-disconnected flag cannot establish this condition. Disable Apply in unknown and online sessions. Check authority again on the owning thread when consuming each command. Invalidate pending work before a world unload or session transition, including late asset and spawn completions.

Give each temporary change an owner and a world generation. Preflight all requested capabilities before starting a scene. If placement fails after cloning, release the owned clone and any streaming request in that same world. A replacement world must never receive cleanup for the old one. If story scripts take ownership mid-shot, relinquish control without restoring stale values over them. Require an established save boundary or an isolated staging world before allowing changes that can persist.

Offline fixtures can exercise a denied session, stale completion, partial scene failure, reused actor handle, and mission takeover. Runtime acceptance would additionally require an authorized local session showing apply, cancellation, transition and cleanup for each enabled control, including unchanged save state on reload. No title execution or new runtime validation was performed for this note.

## Evidence and owners

- Actor and place: re-playback ffb5eff, docs/playback.md, drawing on the archived coop-ghost and coop-natives-move reports. re-entities-peds and re-playback would need to establish actor lifetime and placement ownership.
- Time and weather: re-entities-world a53d601, docs/world-capture.md, and re-props 789a072, docs/prop-weather-evidence.md. Compare crates/xiaohu-hle/src/weather.rs and crates/xiaohu-game/src/weather.rs in the layer for existing weather policy and locking. re-entities-world would need to verify calendar and weather command semantics.
- Session and dispatch: re-online-guard 2f2836f, docs/local-recording-session.md, and the host header above. re-hostapi and re-online-guard would need to establish local-world authority and transition ordering. re-hostapi would also need to expose typed commands on the owning threads.
