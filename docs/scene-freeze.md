# Freeze the live world during scene replay

Acquire a host-owned freeze lease before constructing the isolated replay scene described in re/re-pose (1de0739). Preserve the live world in place. The editor advances its own clip time. The renderer consumes the recorded pose and camera while the title's live dispatch gate stays closed. A frame rendered at a new camera angle requires a valid scene sample; repeated Present calls alone cannot produce it.

## Host contract (proposed)

Queue begin(expected local-session epoch) to the title owner; acknowledge with an opaque lease only at a verified quiescent boundary. Distinguish pending, denied and acquired. The host owns requests from enqueue through cleanup, including cancellation racing with acquisition. A timeout cancels the request and causes any late acquisition to retire automatically. Only one owner may hold a lease. Validate the host ABI size, title build and hook signatures, offline epoch and all capabilities before admission. Recheck epoch on the owner at commit. Keep lease operations out of Present.

Publish one scheduler gate after all live simulation writers and active saves have finished, before the next simulation dispatch. Serialize admission with save start, load, world replacement and online transition. If a barrier cannot be reached within the deadline, decline admission without changing any subsystem. Leave the title's own pause depth, scale, fixed-step setting, RNG, pending tasks, velocities, contact caches and fractional step remainder intact. The freeze adds one host-owned gate. Other clock owners must serialize changes through this boundary. Never run a zero-delta live tick: scripts, RNG and triggers can advance per invocation.

Keep renderer submission, input for the editor, host commands, GPU completion and isolated scene evaluation alive. Prevent render-side animation, streaming callbacks, queued events and input accumulated during replay from mutating the live world. Rebase the live delta source at resume; exclude the whole freeze interval from deadline calculations and fixed-step debt. Keep real-time GPU and UI clocks running. Any live timer consuming raw wall time must be virtualized or ruled out before enabling the capability.

End(lease) first invalidates sample publication. Drain replay work, retire clones, undo camera/visibility overrides and fence their last GPU use. Release only the matching gate at the next safe owner boundary. Open save admission only after live state is clean. Handle close, export cancellation, device loss, unload and session transition through the same host-owned teardown even if the mod disappears. Deny saves with an explicit busy result or defer the request to a clean boundary according to title semantics. If teardown is uncertain keep save and simulation gated, report recovery required, and allow a clean title restart. Never let a stale token reopen a later world.

## Title hooks requiring verification

| Hook or boundary | Evidence required for admission |
| --- | --- |
| Session transition, load/unload and save admission/completion | Verified single-player epoch; no race between freeze admission and a serializer, checkpoint, world swap or network join. |
| End-of-tick worker join and next dispatch | Trace AI, physics substeps, script/timer/event queues, player input, time of day, and async world writers. All live counters stay fixed while render frame IDs advance. |
| Simulation time sampling and accumulator | Identify first resumed delta, paused/slow/fixed modes, scheduler catch-up and real-time deadlines. Compare one resumed tick with the same pre-freeze state stepped once. |
| Renderer entry, animation and pre-culling camera phase | Render and pose an isolated scene while the live gate is closed. Check no render callback writes live state and no live jobs are required to complete rendering. |
| Replay scene disposal and return to live view | Verify generation checks, outstanding jobs and fences, visibility/camera restoration and save serialization after delayed disposal. |
| Owner teardown and transition veto | Exercise unload during pending begin and active freeze, interrupted export and session loss before world replacement. Verify exactly one clean release per acquisition. |

The v1 table in the re-hostapi tree has set_clock(mode, value). Its validated timer call site and frame submission callback do not establish the scheduler, save or teardown boundaries above. No title RVA is asserted here. Host integration must verify the exact title image and original instructions before installing default-off hooks. On unsupported builds use the recorded picture at the requested time, or report unavailable. For export requiring a new viewpoint, report scene replay unavailable.

## Fake-host test

Compile tests/scene_freeze_fake.cpp as C++17 with assertions enabled and run the executable. It models a serialized owner with one aggregate writer barrier, counts independent renders and checks a resumed frame against a control world. It covers busy saves/writers, unavailable capability, unknown epoch, online denial, nested acquisition, stale release, retirement delay, existing pause and non-default rate. The caller supplies elapsed frame deltas. Clock rebasing, async quiescence, title persistence and actual GPU presentation require separate integration evidence.
