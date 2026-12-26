# Replay file formats, versions 1 and 2

All integers are unsigned and little endian unless noted. Time is relative to clip start in milliseconds (or microseconds inside track payloads where noted). The byte stream has no alignment padding. Files end with a little-endian u64 FNV-1a checksum of all preceding bytes (offset basis 14695981039346656037, prime 1099511628211). The checksum detects accidental corruption.

| File | Fields in disk order |
| --- | --- |
| Clip (.vclip) v1 | Four ASCII bytes VCLP, u16 version 1, u64 duration_ms, track list, checksum |
| Clip (.vclip) v2 | Four ASCII bytes VCLP, u16 version 2, u64 duration_ms, track list, asset manifest, checksum |
| Asset manifest (v2) | u32 asset count (<= 65536), followed by that many 28-byte asset entries |
| Asset entry | u64 stable_id (nonzero, unique), u64 model_hash, u32 kind (1=ped, 2=vehicle, 3=prop), u32 outfit_or_flags, u32 entity_flags |
| Project (.vproj) | Four ASCII bytes VPRJ, u16 version 1 or 2, display name, u16 clip count, ordered clip entries, optional v2 audio mix, checksum |
| Project clip entry | Clip leaf filename, u64 raw_duration_ms, u64 in_ms, u64 out_ms, edit track list |
| Track list | u16 count followed by that many tracks |
| Track | u32 FourCC (first character in low byte), u16 payload version, u64 byte length, payload bytes |
| Text | u16 byte length followed by 1 to 255 bytes of UTF-8, with ASCII controls excluded |

Clips without 3D scene assets or `ETRK` v2 tracks continue to save as `VCLP` version 1. Readers accept both version 1 and version 2 clips; v1 clips open with an empty asset manifest and fall back to picture playback.

## 3D Scene Track (`ETRK` v2 and v3)

Clips recorded with host ABI v4 (`XIAOHU_SCENE_ENTITY_CAPTURE`) carry a clip-level `ETRK` track, version 3 (or version 2 in earlier clips), alongside `PICT` and `WAVE`, and save as `VCLP` version 2 with the clip asset manifest populated. Readers accept both `ETRK` v2 (`ETK2`) and `ETRK` v3 (`ETK3`) clip tracks as well as legacy `ETRK` v1/v2/v3 per-frame packets inside `SNAP`.

### Per-frame `ETRK` v2 / v3 packet (inside `SNAP` v1 ring/manual stream)
Starts with FourCC `ETRK`, u16 version (2 or 3), u64 generation (session epoch), u64 tick_id, u32 scene_flags, world state (u32 weather_from, u32 weather_to, f32 weather_blend, u8 has_calendar + optional 8×i32 calendar words), u8 has_camera + optional camera pose (13×f32), u32 entity_count, followed by `entity_count` full entity records. Each full entity record stores:
- u64 stable_id, u64 model_hash, u32 kind (1=ped, 2=vehicle, 3=prop), u32 outfit_or_flags, u32 entity_flags, u64 parent_id, i32 seat_or_slot
- Root transform (9×f32 right/forward/up basis rows + 3×f32 world XYZ metres)
- In v2: u16 bone_count followed by `bone_count` uncompressed QTS bones (each 10×f32: XYZW unit quaternion, XYZ translation, XYZ signed scale).
- In v3: u64 bone_layout_id, u16 bone_count, packed 2-bit per-bone flags (trans int16 vs f32, non-unit scale present), followed by quantized bones (40-bit smallest-three quaternion, 3×i16 fixed-point translation at 0.1 mm or 3×f32 fallback, and 3×f32 scale only when not `(1, 1, 1)`).

### Seekable `ETRK` v3 clip track (keyframe blocks every ~2 s with quantized bone deltas)
1. **Header (44 bytes)**: FourCC `ETK3`, u16 version 3, u16 flags (bit 0 = optional entity appearance payloads present), u64 generation, u64 duration_us, u32 keyframe_interval_ms (default 2000), u32 asset_count, u32 layout_count, u32 block_count, u32 total_frames. (Legacy `ETK2` v2 omits `layout_count` and the bone layout table and uses uncompressed 10×f32 bones.)
2. **Asset manifest table**: `asset_count` × 28-byte asset entries sorted by `stable_id`.
3. **Bone layout table**: `layout_count` × 22-byte entries (`u64 layout_id`, `u16 bone_count`, `u16 mapped_count`, `u16 pelvis_index`, `u16 spine_index`, `u16 head_index`, `u16 hand_l_index`, `u16 hand_r_index`; `0xFFFF` for absent slots).
4. **Block seek index**: `block_count` × 16-byte entries (`u64 start_time_us`, `u32 byte_offset`, `u32 byte_size`) ordered by `start_time_us` for O(log B) random-access seek.
5. **Keyframe blocks**: each block begins with `u32 frame_count`.
   - **Frame 0 (Keyframe, `u8 kind = 1`)**: timestamp `u64 time_us`, `u64 generation`, `u64 tick_id`, `u32 scene_flags`, world/camera state, `u32 entity_count`, and full v3 entity records (quantized smallest-three 40-bit quaternions, 0.1 mm int16 or f32 translations, scale stored only when not `(1, 1, 1)`).
   - **Frames 1..K-1 (Delta ticks, `u8 kind = 0`)**: timestamp, generation, tick_id, scene_flags, world/camera state, `u32 created_count`, `u32 deleted_count`, `u32 updated_count`, followed by full v3 entity records for created entities, `u64 stable_id` list for deleted entities, and compact update records (`stable_id`, `outfit_or_flags`, `entity_flags`, `parent_id`, `seat_or_slot`, root transform, `u64 bone_layout_id`, `u16 bone_count`, `u8 bone_mode`: 0=none, 1=keyframe bones on layout/count change, 2=zero-drift quantized delta bones using packed 2-bit per-bone ops: `00` unchanged, `01` 32-bit delta smallest-three quat, `10` 32-bit delta quat + 3×i8 0.5 mm delta trans, `11` extended sub-flags supporting 40-bit abs quat, 3×i16 0.1 mm delta trans, 3×f32 abs trans, and 3×f32 non-unit scale).

Seeking to any timestamp locates the containing keyframe block via the block seek index, reconstructs the bounding frames deterministically from the block's leading keyframe, and interpolates matching entity roots (position lerp + rotation slerp) and per-bone QTS (slerp quat, lerp trans/scale), cutting without interpolation on teleports, entity spawns, seat/layout changes, generation changes, or gaps exceeding 250 ms.

The clip duration must fit u32 milliseconds. A project may refer to the same clip several times. A trim satisfies in_ms < out_ms <= raw_duration_ms. An absent edit track inherits the corresponding clip setting. A leaf filename ends in .vclip (lowercase). Loading a project does not open its clips, so the editor can present missing media for relinking.

Each list accepts up to 128 distinct nonzero tags with nonzero versions. The container preserves unknown tags, versions, order and payloads. The subsystem that owns a tag validates its payload schema before use. Payloads should encode portable values or recording-local identities. The file version covers the envelope and entry layouts. Changing those layouts requires a new file version.

Clip files are capped at 512 MiB. Project files are capped at 64 MiB, 512 entries and 30 minutes of summed trimmed time. The C++17 API in include/replay/clip_format.hpp supports memory and filesystem operations. The current implementation assembles whole files in memory. Serialize and load on a worker thread. A successful save replaces the destination with a flushed sibling temporary file.

## Camera marker edit track

Each project clip entry can carry one `CMRK` track, version 1 to 3. Its absence inherits the clip setting. A present track with count zero overrides it with an empty path. Consecutive dolly markers are the path control points, in stored order. Times are binary64 seconds from the untrimmed clip start. Ties preserve editor order. IDs must be unique and nonzero within the track. Derived path samples are rebuilt by the evaluator.

The payload starts with a u16 marker count and the default spline settings, followed by exactly that many records. Each record contains, in order:

- u64 marker ID, f64 seconds, u8 camera, u8 outgoing blend, u8 flags.
- Twelve f32 values: speed percent, FOV degrees, focus meters, blur percent, shake percent, XYZ position, XYZ rotation in degrees, preset distance in meters.
- Four u64 IDs: attached entity and bone, look-at entity and bone.
- Optional spline settings when flag bit 1 is set. Bit 0 marks a boundary. Other bits are reserved and must be zero.

Version 2 adds to every record a u8 shake preset, f32 shake frequency in hertz and u32 shake seed. Version 3 adds, after those, a u8 of film key flags: bit 0 the key has film settings, bit 1 even speed, bit 2 key times count in film time, bit 3 dolly zoom, bit 4 the replay speed slides to the next key, bit 5 keep clear. Bits 6 and 7 must be zero. If bit 0 is set, these follow: u8 handle mode (automatic, aligned, broken), u8 turning (full, heading, none), f32 slow-down (negative is automatic, otherwise 0 to 1), three f32 for the incoming and three for the outgoing handle in meters from the key, f32 ride smoothing, look-ahead and look-late in seconds, f32 look-at height in meters, and two u64 IDs for the focus subject and its bone. Blend code 6 (film) is valid in version 3 only. Writers choose the oldest version that holds the path.

Spline settings are a u8 profile (natural, continuous, per-segment) and four f32 values (curve shape, ease in, ease out, weight). Camera codes 0–7 are recorded, free, front, back, side, top, look-at, attached. Blend codes 0–5 are cut, linear, smooth, spline, ease, dolly. All floats use finite IEEE 754 values in little-endian order. Times are nonnegative and nondecreasing. Future payload versions remain opaque to container-level copying. The typed editor API rejects replacing an unsupported version.
Projects with v2 audio automation or score music use VPRJ version 2. After the clip entries and before the checksum, v2 stores a u8 duck-music flag (0 or 1), u16 gain-key count, the keys, u16 music-track count and the tracks. A key is two u32 values (project time in milliseconds, gain in percent). A music track is a u16 byte length and UTF-8 local drive path (up to 4096 bytes), then six u32 values (project start, source offset, duration, fade in, fade out, gain percent). All time fields use milliseconds. A project supports 64 strictly ordered gain keys and 16 score music cues. Gains range from 0 to 400 percent. Projects with default audio settings continue to save as v1, and projects using only v2 fields continue to save as v2.

Projects with authored audio lanes (per-lane settings, ambience beds, or one-shot effects) use VPRJ version 3. The v3 reader opens v1, v2 and v3 project files; older readers reject v3. After the v2 audio block and before the checksum, v3 stores:

- Three `AudioLane` records in fixed order: score, ambience, effects. Each record is a u8 flags byte (bit 0 = mute, bit 1 = solo; reserved bits must be zero) followed by four u32 values: lane gain percent (0–400), lane fade in (ms), lane fade out (ms), and duck-game percent (0–100).
- A u16 ambience count (up to 16) followed by ambience beds. Each bed stores a u16 byte length and UTF-8 local drive path (up to 4096 bytes), then eight u32 values: project start, duration, loop start, loop end (0 = end of decoded file), loop crossfade, fade in, fade out, and gain percent (0–400). When loop end is nonzero, `loop_start < loop_end` and `crossfade <= (loop_end - loop_start) / 2`.
- A u16 effects count (up to 64) followed by one-shot effect cues. Each cue stores a u16 byte length and UTF-8 local drive path (up to 4096 bytes), then six u32 values: project start, source offset, duration (0 = natural remaining file length), fade in, fade out, and gain percent (0–400).

### Offline shot lists

Each project segment can hold one named scene draft. Two uses of the same source clip can have different drafts. The optional `SHOT` v1 edit track stores the scene name, requested actor, requested weather, location bookmark, and optional local minute of day. Each planned setup has a name and a camera marker in source-clip seconds. Saving or opening a draft leaves the active camera path untouched.

The payload begins with four length-prefixed project strings in the order above, followed by the minute (u16, 65535 for unspecified) and shot count (u16). Each shot stores its name followed by a CMRK v1 marker record. Shot IDs must be unique and nonzero. Shots are ordered by time and cannot be boundary markers.

Call `apply_shot_list` with the segment and the camera path it inherits from the source clip. It merges shots within the trim into the current override or inherited path, preserves spline defaults, and writes the normal camera marker override. The outgoing trim point belongs to the following segment, except at the end of the source clip. Equal-time markers keep their order, with planned markers after existing markers. An existing marker ID collision rejects the whole application, including a second application of the same setups. An empty selection leaves the active path untouched. Staging descriptions are stored for reference and have no effect on the live world.
## Editor tracks

Standalone clips may carry a version 1 `TRIM` track with two little-endian u32 values, the inclusive start and exclusive end in source milliseconds. The original media stays intact. Appending the clip to a project copies this range into the new segment. A standalone clip can also carry a `CMRK` track. A segment with no marker track inherits the source markers.

Version 1 `OVLY` tracks contain up to 512 cues in either a clip or a project segment. An absent segment track inherits the clip cues. An empty segment track explicitly clears them. Each cue stores four little-endian u32 values for kind, start, end and text byte length, followed by up to 4096 bytes of UTF-8 text. Kinds in order from zero are title, fade to black, fade from black, fade to white, fade from white and dissolve into the following segment. Times are half-open source-millisecond intervals. Transitions can meet at an endpoint. Their interiors must be disjoint. Splitting a segment preserves its source-time tracks on both pieces.

The installed editor watches the `clips` and `projects` directories under `%LOCALAPPDATA%\ReplayEditor`. Loading media, indexing snapshots, modifying the gallery and saving projects run on the editing worker. Playback providers can retain `Snapshot::projectDocument` to read the complete immutable project, including unsaved segment edits and audio. A dissolve consumes the incoming clip texture supplied by the playback renderer for that frame.
