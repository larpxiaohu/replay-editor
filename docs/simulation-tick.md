# In-game update observation

Use the existing layer wrapper `apps/xiaohu/src/hooks.rs::ingame_ticking` on the title update thread. Its call to `original(state)` brackets one invocation of the in-game state update. Entry is the verified observation point before this invocation polls pads, updates the simulation and builds its draws. Older frames can already be rendering. Return observes completion of the title function. Treat it as a distinct event from completion of simulation writes or submission of the associated draws.

## Offline evidence

- Layer revision 8efccc66660e500f35e41ac2cc55a91933f7e44e, `crates/xiaohu-game/src/hooks.rs` lines 1195 and 1473, identifies the state-machine call on the update thread and excludes the loading screen. The hook table selects retail BLAKE3 b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93. The installer in `apps/xiaohu/src/hooks.rs::reflex` supplies the expected entry to the detour and handles failure.
- Independently read the retail PE sections offline (SHA-256 E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993). RVA 0x812620 begins 56 48 83 EC 30, matching the table. At RVA 0x812696, E8 05 46 9A 01 calls RVA 0x21B6CA0. Archived stack and disassembly in crash-2279daa.md place the streaming update under that phase dispatcher and the live wrapper above the title call.
- The layer team's note a52-coordinator.md records update-thread sleep overlapping render phase P1 in 1,560 intervals. The layer posts its frame token on a separate render thread. Present, post-submit and tick ordinals cannot establish a consistent scene snapshot by themselves.

## Proposed host ABI

For re-hostapi, append optional registration after `on_submitted` in the sized v1 table. Proposed C member:

```c
int32_t (*on_game_update)(void (*callback)(uint64_t update_id,
                                          uint32_t phase,
                                          uint64_t timestamp_ns));
```

Phase 1 runs immediately before the existing original call, after driver begin markers. Phase 2 runs on normal return, after driver end markers. Assign a process-local increasing ID at entry and retain it in the wrapper for the matching return. Timestamp each callback dispatch using the host monotonic time base. IDs count wrapper entries, including any that advance zero simulation time. A caller must check that the table size covers the entire field and the function pointer is present. Offer registration only when the host switch is enabled and the existing tick detour succeeded. Follow the v1 process-lifetime subscription and nonblocking callback rules. Preserve the original state argument and return value. No title pointer is needed in the payload.

## Consumer limits

re-ptfx can tag independently validated observations with the update ID. re-scene-pose still needs proof of the point after the last pose writer and before the first draw-data reader. re-snapshot needs ownership or synchronization evidence for each captured structure and its lifetime. An update callback alone grants neither a read lease nor a write lease. Keep recording gated on confirmed local session state. To qualify a stronger phase, trace the relevant producer, asynchronous job joins, and first render extraction for the same data generation, including skip and pause paths. The outer function already builds draws, so a write at return could miss this frame.

Verification used file reads and existing capture notes. The host API extension is a proposal. A runtime callback, a coherent scene lease and an exact update-to-Present mapping remain open.
