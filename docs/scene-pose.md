# Posing a recorded scene

## Decision and evidence

Use the recorded picture at the source timestamp today. Reserve editable 3D playback for a host-owned, isolated replay scene containing only editor-owned actors. Moving a live mission actor changes state that a saved transform cannot restore (tasks, contacts, triggers and script references). Spawning a duplicate beside the original would render both. Isolation must cover visibility, physics, AI and script events in both directions, and provide the recorded environment for the replay camera.

The prior title experiments in the layer team's notes (coop-ghost.md) establish the following limits.

| Run | Observation | Consequence |
| --- | --- | --- |
| coop-ghost-r2 | A clone request completed six frames after submission. A single ped followed recorded position and heading for 66 seconds. | A candidate for a root-motion fixture. Bones, other models, seeks and deletion remain unverified. |
| coop-ghost-proof | The duplicate was visible, but the readback contained an invalid handle and the duplicate remained idle. | Failure to resolve a handle does not establish that creation failed. Retrying can leak a second actor. |
| coop-ghost-r1 | The process crashed in GC sweep after a second spawn request. The report identifies a cached managed pointer, a call outside the mutator scope and an unsuitable model argument. | Keep allocation, completion and release in the owning script context. A second spawn is not recovery. |

The report's proposed completion-time handle capture is untested. Rooting a promise addresses relocation only. It does not guarantee a valid result, actor ownership or teardown. The v1 xiaohu_mod_api.h offers renderer, input and audio callbacks and a clock control. It exposes no owning script dispatch, animation-stage callback, isolated scene or scene-render completion. Memory access and pausing the clock confer none of these guarantees.

## Prototype contract

Begin with one ped in a mock host. Give each clip actor a recording-local ID and a recorded lifetime interval so a despawned actor and its successor cannot alias. Keep title handles, pointers and pool slots out of the clip. A proposed host session owns an isolated scene, an actor registry and outstanding creation requests. The mod submits immutable snapshots identified by session generation, sample serial and clip-relative timestamp. Only a render result with the exact outstanding identity can reach preview or export.

1. **Open.** Verify offline session, title build, recorded track coverage, rig/asset compatibility, isolation and all required host operations before allocating. Include the world and camera in coverage. A root-only fixture qualifies only for a root-only test scene. An ordinary clip requiring missing bones, appearance, vehicle articulation or world data starts in picture mode.
2. **Prepare.** On the owning script thread create each actor in the isolated scene. Keep a host-owned creation ticket until it resolves or the host confirms cancellation. The host must own the actor from creation even if completion delivery fails. Validate the result while the runtime guarantees its lifetime and issue an opaque token bound to the scene, owner and generation. If ownership or scene-wide disposal cannot be guaranteed, disable this path before spawning.
3. **Sample.** Build the target state from the recording for the requested time, independently of the last displayed frame. Treat teleports, lifetime boundaries and rig changes as cuts. In the host simulation phase apply root transforms to validated tokens only, with replay AI and collisions disabled. In a verified phase after animation evaluation and before skinning, map recorded bone IDs to the matching rig and apply transforms in its declared space. Require matching pose data for the displayed LOD. Vehicle wheels, doors and lights require their own validated channels. No writes originate in Present.
4. **Publish.** Render to a separate surface. Publish only after all required actors, world and camera report the same sample and its GPU work completes. Present consumes a ready surface without waiting. Fixed-step export waits on a worker with a bounded deadline and advances its source time only after accepting the requested frame. A paused game needs an explicit host evaluation step that can complete while paused.
5. **Seek or close.** Invalidate the generation before accepting a seek, clip change, session loss or close. Discard stale render completions. Route late actor completions to the original owner for disposal, including after the editor closes. Retire surfaces after their GPU fences. Dispose the whole isolated scene on its owning thread and confirm disposal before reusing resources. Repeated cancellation must be harmless.

## Failure and verification

On an unresolved spawn, timeout, lost lease, phase mismatch or partial render, latch picture mode for that clip session and retire the scene. Use the picture track at the same source time with the existing re-playback frame sampler. Keep source audio aligned. While seeking outside the decoded window, show loading and reject old-generation frames. When the clip has no picture at that time, show unavailable and stop export with the clip and timestamp. Never save a live back buffer as a replacement. Picture playback uses the captured viewpoint. If export requires edited 3D camera markers, stop with an explanation instead of silently exporting the original view.

Proposed offline acceptance fixtures (design only):

| Injected condition | Required observation |
| --- | --- |
| Close during spawn, then deliver success twice | No output, one disposal, zero retained actors after owner acknowledgment |
| Recycle a slot between token validation and apply | Owner validates and applies in one protected phase, replacement receives zero writes |
| Complete an old render after seeking back to the same timestamp | Generation mismatch discards it even when timestamp matches |
| Fail actor two after actor one has been posed | No partial scene reaches preview or export, fallback samples the requested time |
| Pause prevents the animation callback, or device is lost | Deadline or device notification ends the request, no Present wait |
| Missing rig track and no picture | No spawn, timeline reports unavailable, export records no substitute frame |

Dependencies: re-hostapi for lease, script/animation stages, isolated scene teardown and render acknowledgment; re-online-guard for authoritative session state; re-peds2 and re-vehicles2 for validated track semantics; re-camera2 and re-entities-world for scene coverage; re-recorder, re-clipfmt and re-playback for timestamped fallback pictures. No title runtime or ABI extension is implemented by this design.
