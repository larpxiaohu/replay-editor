# Save admission during scene replay

Scene replay is unavailable until the host can certify the boundaries below for the loaded offline title build. Picture playback can remain available without editing the live world. The property to establish is that replay cannot change title persistence, either during preview or later through a queued operation. Independent processes are outside this guarantee. Keep editor output in its own library outside every title storage root, including resolved aliases.

## Host contract

One host-owned coordinator orders save admission, title transitions and the freeze lease. Every persistence path takes a shared permit **before** taking a snapshot, opening storage or queuing work. Keep the permit through worker completion, staged-update disposal and callbacks capable of scheduling more work. Under the same lock, freeze admission checks the build, offline world generation and zero permits, then closes admission and takes the exclusive lease. A busy save or an outstanding staged handle declines this replay attempt. Never wait in Present or hold the coordinator lock across title callbacks.

While closed, reject manual save with a verified retryable result before allocating a request. Suspend periodic autosave scheduling and its clock with the live world. Preserve its pre-freeze remaining interval and dirty bits. Reject checkpoint, mission, scripted, suspend and exit triggers at their ingress. Only admit freeze on builds where each caller handles this outcome correctly. Do not retain a deferred payload, callback, deletion or unconditional request. Resume the normal title scheduler on the first clean live tick. A forced termination discards the volatile replay session.

The host retains the gate on cancel, mod unload, device loss and world transition. Drain render and replay workers, dispose scene objects, restore camera, live clocks, checkpoint/dirty state and input, invalidate replay work by generation, then verify the original live world. Only its matching lease may reopen admission. Failed restoration leaves persistence closed through shutdown, including exit saves. A fresh title process starts from previously committed storage. Keep the lease serial monotonic and non-reusable for the host lifetime.

## Functions to identify and evidence to collect

| Boundary | Evidence needed before enabling |
| --- | --- |
| Title manual-save command, checkpoint/mission dirty marker, script save dispatch, autosave timer, suspend/quit handlers | For each, trace from trigger through serialization or prove it cannot persist. Verify suppression precedes both payload capture and dirty/timer changes. Check retry handling and shutdown behavior. |
| Title serializer begin/end, queued job dispatch/completion, cancel, profile/world switch and load | Account for every producer and outstanding handle across title threads. Trace pending writes, deletes, retries and completion callbacks against the same world generation. |
| Layer XGameSave interface in crates/xiaohu-hle/src/modules/xgamesave.rs | Follow create_update, write_blob, delete_blob, submit_async, Update::submit, commit, delete_async and delete. Fence provider entry too. Provider::open can create directories, containers/migrate can change old layouts, and current can prune versions. |
| Other sinks | Inventory persistent-local-storage and direct file paths, existing writable handles/mappings, rename, deletion and background flush. Prove each is covered or unreachable for title persistence. Include profile and settings if they share save data. |
| Restore and reopen | Trace clean owner boundary, last replay worker, stale callback rejection and first live save. Verify with disposable copies, comparing paths and bytes before and after freeze, cancellation and fault. Verify the first subsequent save against an equivalent live control. |

These are verified layer symbol names and required title function roles. No title address or exhaustive trigger inventory has been established. The existing provider mutex serializes storage work, but a title serializer or staged blob can outlive an individual provider call.

## Offline contract test

Build tests/save_safety_fake.cpp with a C++17 compiler and run the executable. Each method models one serialized coordinator decision. The sink counts a maintenance write on read to expose incomplete gating. Tests exercise both admission orders, teardown failure, stale work and clean resumption. Real title dispatch, concurrent permit implementation and filesystem coverage still require host verification.
