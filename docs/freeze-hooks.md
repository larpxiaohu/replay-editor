# Scene-freeze hook evidence for the cached title image

**Live-world freeze remains unavailable.** Offline inspection identifies the game timer and a title call chain that stages and submits save data. The available traces do not establish a boundary where AI, physics, scripts and saves are all idle while rendering can proceed.

All addresses below are RVAs in xiaohu-image-b99f876b74d4a77f.dll, SHA-256 baa00534db1a9af4383de53d038dee3986809e3a72c7e2642b565dd57502129b. Each signature is an exact byte sequence at the stated RVA, for offline identification of this file. Short call instructions can recur elsewhere. Read from the section's PointerToRawData + RVA - VirtualAddress. A match establishes instruction identity only.

| Boundary investigated | RVA | Signature | Evidence and scope |
| --- | --- | --- | --- |
| Timer update caller | 0x21b7982 | e849eb0600e8948f29fe | Calls 0x22264d0. A second path at 0x21b7a02 calls the same timer then the same following function. Neither establishes a unique per-tick dispatch. |
| Title pause predicate input | 0x2226710 | 408a3dc97b99084084ff | Reads byte 0xabbE2e0 and tests it. Additional predicates choose the branch before the game timer step. |
| Game timer | 0x2226741 | 488d0df8879908c5f828cf | RCX receives game timer 0xabbef40. At 0x2226759, e8e2f8ffff calls 0x2226040. Other timer objects use this same helper. The timer state supplies milliseconds, frame count and last delta. |
| Worker invocation | 0x43c4589 | 4c89f1e8fff2ffff | Passes R14 to 0x43c3890. Historical lighting stacks contain the return address 0x43c4591, so a gate here could stall rendering. No simulation-wide join identified. |
| Script tick | 0x3de2048 | 4989b678140000e8ec040000 | Publishes the active script thread at TLS offset 0x1478 before entering VM execution. Script dispatch can proceed independently of whether a timer reports zero delta. |
| AI task producer | 0x44c84ed | 7835488d3deabf6006 | Inside the script stand-still task native at 0x44c84e0. Prior script analysis traces task ID 0xb4 to the queue. The boundary for dequeuing and advancing all ped tasks is unresolved. |
| Physics query | 0x4a9402d | 784f488d3daa040406 | Inside the vehicle ground-placement native at 0x4a94020. Historical script analysis traces a ground probe to 0xf26720. Neither site identifies integration, contact solving or the final substep join. |

## Title save path

The GUIDs at 0x5f410a0 and 0x5f410b0 match the provider and 2026 interface ID in the layer's xgamesave.rs. In the submit wrapper, consecutive LEAs at 0x55dfc2b load both GUID addresses before calling the interface resolver at 0x55de048. The returned object's vtable supplies slot 0xe0 at 0x55dfc52 (488b80e0000000), followed by the dispatch call. The same method identifies staged update creation at 0x55dfabe (slot 0xb8), deletion of a container at 0x55df4e4 (slot 0x58) and submit-result retrieval at 0x55dfcc8 (slot 0xe8).

| Title caller RVA | Exact bytes | Direct target and operation |
| --- | --- | --- |
| 0x28d1e7c | e81f000000 | Enters 0x28d1ea0, the title routine containing both staging and submit calls. |
| 0x28d1f7d | e87e010000 | Calls 0x28d2100, which calls the create-update wrapper 0x55dfa60 at 0x28d2143. |
| 0x28d1f9f and 0x28d1fc4 | e8b8dbd002 and e893dbd002 | Two call sites targeting the write-blob wrapper 0x55dfb5c. |
| 0x28d1fe9 | e816dcd002 | Calls the submit wrapper 0x55dfc04. |
| 0x28d2180 | e8ffdad002 | Calls the submit-result wrapper 0x55dfc84. |

A caller reaching blob staging may already hold a serialized snapshot. The shared submit target alone cannot distinguish a manual save, checkpoint, autosave or shutdown save. The origin of those requests, their dirty-state transitions and the lifetime of pending callbacks remain unresolved. The delete path supplies a concrete persistence operation outside the submit chain.

## Evidence and handoff

Disassembly and relative targets were checked offline in the cached PE. Historical evidence comes from the post notes a77-gamespeed.md (timer observations), a52-inlight-title.md (render-worker stacks), coop-m0.md (script VM), coop-natives-move.md and coop-natives-vehicle.md (script calls). The identification of a particular task or query relies on those prior analyses. No title execution or benchmark was performed in this investigation.

For re-hostapi2 and re-scene-freeze, the outstanding evidence is an owner-thread join covering AI, physics and asynchronous world writers, a separate live render path, and resume-time rebasing. For re-save-safety, trace callers above 0x28d1e70 through indirect dispatch to the pre-snapshot triggers, accounting separately for deletes and callbacks. Runtime admission also requires a verified offline world generation and teardown ordering. Until then a request for a new-viewpoint replay should report that scene replay is unavailable.
