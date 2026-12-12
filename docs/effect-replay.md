# Effects in scene replay

The current mod host exposes the rendered back buffer and game-clock controls. Its public header has no effect observer, effect creation callback, seed accessor or simulation checkpoint. For all five categories, a captured picture can preserve the visible result at the recorded viewpoint. None currently qualifies for deterministic replay from a new camera. Report that capability separately from picture playback.

## Findings by category

| Category | Retail evidence | Feasibility for a new camera and the missing evidence |
|---|---|---|
| Particles | The image names GPU emission, collision, sorting and update. A historical shader inventory identifies a particle light-atlas sprite pass. | A visual emitter could be a candidate for seeded recreation. Establish the effect asset, owner/attachment, transform, lifetime, parameter changes, random stream and simulation tick. GPU collision and camera-dependent sorting require separate validation. A rolling clip can begin with live particles and must recover their age and state. |
| Explosions | The image names an explosion update and separate vehicle and pedestrian damage buffers. | A visual-only burst could be reconstructed if its component effects, origin, orientation and timing can be observed. An explosion update may have gameplay side effects. A generic re-trigger risks applying damage twice. Verify visual, light and sound ownership separately before replay. |
| Debris | The exact ASCII term debris had zero matches in this scan. The world reader reports no verified live prop enumeration or transform layout. | Rigid fragments could be replayed as mesh instances with recorded poses, spawn times and despawns. First identify whether a given fragment is a rigid body or a GPU particle. Re-simulating a rigid body also requires collision geometry, initial velocity and solver state. |
| Decals | The image names projected decal hit detection and trails. The shader inventory identifies trail-node vertex-buffer construction and projection-box instances. | Projected marks are candidates for state capture if material, projector transform, extent, receiver/attachment, fade and removal can be read. Seek needs marks already active at clip start and historical trail nodes. Screen-space resolve output alone loses receiver geometry under a camera change. |
| Fire | The image contains fire draw-pass labels. | Isolated flames could follow the emitter path once verified. Spreading or attached fire also requires active sites, attachments, ignition/extinction ticks and any spread state. The observed pass name does not establish a fire manager or whether this title simulates spread. |

## Reproducible static evidence

Scanned the cached retail PE at %LOCALAPPDATA%\victory\cache/images/xiaohu-image-b99f876b74d4a77f.dll without loading it. Extract printable ASCII runs of at least four bytes and compare case-insensitively. Counts were particle 7, explosion 3, debris 0, decal 21, fire 31, emitter 4 and randomseed 0. The search misses hashed identifiers, wide strings and unnamed state. To verify a locator, find the NUL-terminated literal and convert its file offset using the containing PE section's VirtualAddress + offset - PointerToRawData.

| Literal | String RVA |
|---|---|
| GpuParticleEmit | 0x677a71c |
| GpuParticleCollision | 0x677f497 |
| ExplosionUpdateST_%d | 0x6785205 |
| ExplosionVehicleDamageBuffer | 0x677e0a8 |
| vfx_proj_decal_hit_detection | 0x677ef0b |
| alphaOit_fire_draw | 0x677932a |
| EMITTER_INSTANCE_SETTINGS_LIST | 0x67867a8 |

These addresses locate text only. Effect handles, spawn entry points, seed fields and coherent sampling boundaries remain unidentified. The emitter settings label has no proven relationship to the particle simulation. Evidence also comes from notes/p-shaders.md (rows for hashes 2561af9577c47289 and 1d434307d981352a), re-entities-world.md, re-playback.md and <local>\wt-p-re-hostapi/include/xiaohu_mod_api.h. Reference particle replay tests at Redemption Editor revision 201910a describe behavior for another title.

## Acceptance for a future scene backend

Start with a single observable emitter. Establish its creation and removal tick, stable clip-local identity and an initial checkpoint. Restore that checkpoint twice and compare effect counts, ages and world-space positions at the same ticks, including after a backward seek and from a second camera. For decals compare receiver-relative placement and lifetime. For debris compare fragment poses and for fire compare active sites. For explosions check that playback leaves live damage state unchanged. Tie audio and flashes to the same event tick. These are proposed acceptance checks. This investigation used static inspection only.
