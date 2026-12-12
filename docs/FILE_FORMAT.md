# Replay file formats, version 1

All integers are unsigned and little endian. Time is relative to clip start in milliseconds. The byte stream has no alignment padding. Files end with a little-endian u64 FNV-1a checksum of all preceding bytes (offset basis 14695981039346656037, prime 1099511628211). The checksum detects accidental corruption.

| File | Fields in disk order |
| --- | --- |
| Clip (.vclip) | Four ASCII bytes VCLP, u16 version 1, u64 duration_ms, track list, checksum |
| Project (.vproj) | Four ASCII bytes VPRJ, u16 version 1, display name, u16 clip count, ordered clip entries, checksum |
| Project clip entry | Clip leaf filename, u64 raw_duration_ms, u64 in_ms, u64 out_ms, edit track list |
| Track list | u16 count followed by that many tracks |
| Track | u32 FourCC (first character in low byte), u16 payload version, u64 byte length, payload bytes |
| Text | u16 byte length followed by 1 to 255 bytes of UTF-8, with ASCII controls excluded |

The clip duration must fit u32 milliseconds. A project may refer to the same clip several times. A trim satisfies in_ms < out_ms <= raw_duration_ms. An absent edit track inherits the corresponding clip setting. A leaf filename ends in .vclip (lowercase). Loading a project does not open its clips, so the editor can present missing media for relinking.

Each list accepts up to 128 distinct nonzero tags with nonzero versions. The container preserves unknown tags, versions, order and payloads. The subsystem that owns a tag validates its payload schema before use. Payloads should encode portable values or recording-local identities. The file version covers the envelope and entry layouts. Changing those layouts requires a new file version.

Clip files are capped at 512 MiB. Project files are capped at 64 MiB, 512 entries and 30 minutes of summed trimmed time. The C++17 API in include/replay/clip_format.hpp supports memory and filesystem operations. The current implementation assembles whole files in memory. Serialize and load on a worker thread. A successful save replaces the destination with a flushed sibling temporary file.

## Camera marker edit track

Each project clip entry can carry one `CMRK` track, version 1. Its absence inherits the clip setting. A present track with count zero overrides it with an empty path. Consecutive dolly markers are the path control points, in stored order. Times are binary64 seconds from the untrimmed clip start. Ties preserve editor order. IDs must be unique and nonzero within the track. Derived path samples are rebuilt by the evaluator.

The payload starts with a u16 marker count and the default spline settings, followed by exactly that many records. Each record contains, in order:

- u64 marker ID, f64 seconds, u8 camera, u8 outgoing blend, u8 flags.
- Twelve f32 values: speed percent, FOV degrees, focus meters, blur percent, shake percent, XYZ position, XYZ rotation in degrees, preset distance in meters.
- Four u64 IDs: attached entity and bone, look-at entity and bone.
- Optional spline settings when flag bit 1 is set. Bit 0 marks a boundary. Other bits are reserved and must be zero.

Spline settings are a u8 profile (natural, continuous, per-segment) and four f32 values (curve shape, ease in, ease out, weight). Camera codes 0–7 are recorded, free, front, back, side, top, look-at, attached. Blend codes 0–5 are cut, linear, smooth, spline, ease, dolly. All floats use finite IEEE 754 values in little-endian order. Times are nonnegative and nondecreasing. Future payload versions remain opaque to container-level copying. The typed editor API rejects replacing an unsupported version.
Projects with audio automation or music use VPRJ version 2. After the clip entries and before the checksum, v2 stores a u8 duck-music flag (0 or 1), u16 gain-key count, the keys, u16 music-track count and the tracks. A key is two u32 values (project time in milliseconds, gain in percent). A music track is a u16 byte length and UTF-8 local drive path (up to 4096 bytes), then six u32 values (project start, source offset, duration, fade in, fade out, gain percent). All time fields use milliseconds. A project supports 64 strictly ordered gain keys and 16 music tracks. Gains range from 0 to 400 percent. Projects with default audio settings continue to save as v1. Older readers reject v2.

### Offline shot lists

Each project segment can hold one named scene draft. Two uses of the same source clip can have different drafts. The optional `SHOT` v1 edit track stores the scene name, requested actor, requested weather, location bookmark, and optional local minute of day. Each planned setup has a name and a camera marker in source-clip seconds. Saving or opening a draft leaves the active camera path untouched.

The payload begins with four length-prefixed project strings in the order above, followed by the minute (u16, 65535 for unspecified) and shot count (u16). Each shot stores its name followed by a CMRK v1 marker record. Shot IDs must be unique and nonzero. Shots are ordered by time and cannot be boundary markers.

Call `apply_shot_list` with the segment and the camera path it inherits from the source clip. It merges shots within the trim into the current override or inherited path, preserves spline defaults, and writes the normal camera marker override. The outgoing trim point belongs to the following segment, except at the end of the source clip. Equal-time markers keep their order, with planned markers after existing markers. An existing marker ID collision rejects the whole application, including a second application of the same setups. An empty selection leaves the active path untouched. Staging descriptions are stored for reference and have no effect on the live world.
## Editor tracks

Standalone clips may carry a version 1 `TRIM` track with two little-endian u32 values, the inclusive start and exclusive end in source milliseconds. The original media stays intact. Appending the clip to a project copies this range into the new segment. A standalone clip can also carry a `CMRK` track. A segment with no marker track inherits the source markers.

Version 1 `OVLY` tracks contain up to 512 cues in either a clip or a project segment. An absent segment track inherits the clip cues. An empty segment track explicitly clears them. Each cue stores four little-endian u32 values for kind, start, end and text byte length, followed by up to 4096 bytes of UTF-8 text. Kinds in order from zero are title, fade to black, fade from black, fade to white, fade from white and dissolve into the following segment. Times are half-open source-millisecond intervals. Transitions can meet at an endpoint. Their interiors must be disjoint. Splitting a segment preserves its source-time tracks on both pieces.

The installed editor watches the `clips` and `projects` directories under `%LOCALAPPDATA%\ReplayEditor`. Loading media, indexing snapshots, modifying the gallery and saving projects run on the editing worker. Playback providers can retain `Snapshot::projectDocument` to read the complete immutable project, including unsaved segment edits and audio. A dissolve consumes the incoming clip texture supplied by the playback renderer for that frame.
