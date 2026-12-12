# Recorded actors in a frozen replay scene

The actor stage consumes one decoded ETRK frame and its SNAP timestamp. The fake scene contains a character, a vehicle and a prop with the same numeric handle to exercise distinct identity namespaces. The test changes a character bone on the next sample, removes the prop, then revisits the first timestamp in a new scene. A successful sample means the actor stage finished. Camera, world, visibility, render completion and presentation require separate acknowledgments for the same sample.

## Ownership and integration

Run Player on the scene owner's serialized dispatch queue while the freeze lease is valid. Pass only recorded values copied from the snapshot lease. Key clones by scene, ETRK generation, kind and recorded handle. Resolve model and rig through a recording-local asset/lifetime manifest. ETRK v1 lacks this manifest and definitive bone space, so only a synthetic fixture with known assets qualifies today. Preflight all required channels before creating title actors. An absent channel fails the sample. An empty collection retires every previously staged clone of that kind.

On each sample stage all roots, bone matrices and available vehicle parts into hidden state. The root contains the three recorded basis rows and translation. Retain bone index and all four rows without transposition until a verified rig binding defines the conversion. Reject missing required bones, incompatible skeletons/LOD, or missing required parts. Resolve sparse optional channels afresh at every sample. The fake host copies them by value. The real host needs an asset-specific reset policy for fields omitted after a seek. Recorded lights are opaque.

The host owns clones from allocation onwards. The editor receives only a scene ID. The synchronous fixture holds every clone in the scene registry even if stage throws after allocation. Retiring the registry releases the entire set. For asynchronous title creation the real host must register a ticket before dispatch, retain the retired scene as a tombstone until all tickets and GPU fences drain, and destroy any late result once on the owning thread. Require acknowledged drain before unload or resource reuse. If that contract cannot be provided, leave scene posing disabled. A failed open must clean up internally, including exceptions before returning the scene ID.

On a seek invalidate outstanding render requests, retire the scene, and submit a complete sample to a fresh scene. On session/freeze loss notify the owner immediately, invalidate outstanding requests and close even while the timeline is idle. A failed sample latches failure for the player. Discard pending scene output and request the captured picture at the same source timestamp. Edited-camera export must report failure when 3D coverage is unavailable.

## Title functions and phases requiring offline verification

| Operation to identify | Required evidence before enabling |
| --- | --- |
| Replay scene create, attach/detach and destroy | Isolated visibility, scripts, collisions, audio and save state. Creation retains ownership through failed completion and unload. |
| Script-owner dispatch, model streaming and clone completion/cancellation for each entity class | Validate build identity and owner thread. Verify late and duplicate completions, GC relocation and drain. Pin model and rig for clone lifetime. |
| Simulation freeze, explicit evaluation and restore | Render continues while AI/physics cannot advance or overwrite staged roots. Restore after cancellation and session loss. |
| Set character, vehicle and prop world transform, invalidate spatial bounds, update attachments | Known per-class coordinate systems, hierarchy and culling at a new camera angle. Original actors remain untouched. |
| Skeleton/LOD lookup, animation job join and pre-skin palette update | Match bone indices, bind rig, row convention and local/model space. A paused evaluation reaches skinning with the requested sample. |
| Wheel/door articulation and appearance/light setters | Validate part mapping and rest-state restoration across seeks. Missing required channels cause rejection. |
| Scene render submit, completion and fenced teardown | Render only complete actor/world/camera sets. Drop stale completions after seek. Confirm zero owned tickets, actors and surfaces after close. |

The earlier single-ped root experiment in docs/scene-pose.md cannot establish these functions for other classes or prove disposal. This prototype adds no title RVAs, memory writes or host ABI entries.

## Standalone fixture

In an integrated checkout with the re-recorder-tracks headers, compile tests/scene_pose_test.cpp and src/recorder/entity_tracks.cpp together with C++17, assertions enabled and include/ on the header search path. Run the executable without arguments. It checks a wire-format round trip, three kinds of root/pose data, clone reuse and retirement, seek, generation change, lost freeze, local-only admission, duplicate identity, a missing channel, failed commit, exception after clone creation, and scope exit. The fake executes synchronously. Async completion, worker ordering and title rendering still need real-host verification.

## Asynchronous clone ownership

Use one long-lived OwnedPoseHost for the title owner and share it across players.
The backend opens a unique offline scene only after confirming owner-wide
reclamation is available. On the serialized script thread the host registers
each actor key and owner-scoped ticket before submitting it. An ambiguous
submit, invalid result or timeout fails the sample and seals the scene.
Player::sample_status returns pending while delivery is outstanding. Poll with
the same sample until ready, or close on seek. A pending sample never publishes.
The boolean sample entry point continues to report whether a sample was published.

CloneBackend must implement the producer-side guarantees in actor-handles.md
(re/re-actor-handles 773b1fd). Retain the managed root until settlement. Resolve
the full typed result while protected. Validate owner, ticket, type, existence
and allocation identity. Resolve, write and dispose must protect against pool
reuse, including generation wrap. The cached slot is an additional rejection
check. It cannot establish identity on its own.

Close seals the owner before polling any tickets. Continue calling poll_cleanup
on the same host after player destruction. A pending ticket remains registered.
Late terminal delivery can trigger one disposal attempt. Ambiguous or invalid
results require the backend's owner-wide cleanup. A false poll_cleanup while
closing means teardown is unresolved. Keep the backend alive and use picture
playback until the owner confirms the drain. Recreating the host while cleanup
is outstanding would bypass this gate.

tests/owned_pose_host_test.cpp exercises this protocol with the same include
paths as the scene pose fixture. It has no link-time codec dependency.