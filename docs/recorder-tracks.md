# Recorded entity tracks

A .vclip stores entity data in its existing SNAP version 1 track. Both manual and rolling recording use the same ClipSink. Each SNAP record has a u64 clip-relative timestamp in microseconds, a u32 byte length, and exactly that many bytes of frame data. Existing snapshots with another frame signature remain opaque to this decoder.

## ETRK frame version 1

Fields are packed, little-endian. Floating-point fields use finite IEEE-754 binary32 values. The frame header contains four literal bytes `ETRK`, u16 version 1, and a nonzero u64 generation. Change generation when the world or any contributing identity pool is replaced. Entity identity is the tuple of generation, channel, and generation-bearing u32 pool handle. Every frame stands alone.

The header is followed by zero or more subtracks through the end of the frame. Each has a four-byte tag, u16 schema version 1, u32 payload length in bytes, and the payload. Readers skip unknown tags and versions by length. Each supported tag/version may occur once. A missing channel means unavailable. A present, empty collection means the sampler found no entities within that channel's coverage. No interpolation across generation changes is implied.

| Tag | Payload in wire order |
| --- | --- |
| PEDS | u32 count. Per character, u32 handle, transform, optional u32 equipped clothing ID, u32 bone count. Per sampled bone, u16 index and four rows of three floats from the fallback pose cache. |
| VEHS | u32 count. Per occupied vehicle, u32 handle, transform, optional u8 opaque lights record, u32 part count. Per part, u32 title part hash, XYZW quaternion, XYZ translation, XYZ scale. |
| PROP | u32 count. Per pooled object, u32 handle and transform. Includes only objects in the verified CObject pool. |
| WRLD | Optional clock followed by optional weather. Clock contains eight i32 values in weekday, day, zero-based month, year, hour, minute, second, millisecond order. Weather contains five i32 values in season set, cycle, forced type, transition source, transition target order, followed by a boolean frozen flag. |
| CAMR | Camera-to-world right, up, back and position XYZ vectors, then vertical field of view in degrees. Forward points along negative back. |

Every optional starts with a u8 boolean, followed by its value only when present. Boolean values are 0 and 1. A transform is three title-order basis XYZ vectors and world XYZ translation. Wire limits are 131072 entities per collection and 65535 bones or parts per entity. Counts must fit the declared payload. Recording also enforces the recorder's scratch limit. An unavailable optional field carries no inferred or default value.

## Capture integration

On the recorder worker, acquire one coherent, confirmed-local snapshot lease from the host. Construct a SnapshotView with nonzero generation and readers bound to that lease. Supply the configured sorted bone indices, a vehicle handle resolver for the same snapshot, and the optional world and camera inputs. Pass a ReaderTrackSource borrowing that view to Recorder::tick before releasing the lease. Use make_snapshot_file_sink for either save operation. Use tracks::decode on individual timestamped SNAP bodies during playback. No title address is serialized.

The prop adapter consumes the immutable copy callback using the pinned title digest, CObject stride, occupancy mask, slot generation and sector translation documented in re/re-props commit 789a072. An unreadable pool header or occupancy table omits the prop channel. An unreadable or nonfinite transform omits that prop. If every occupied slot is unreadable, the channel is unavailable. A verified empty pool produces an empty channel. Vehicle capture enumerates occupied vehicles through the ped reader, deduplicates multiple occupants by title handle and omits the vehicle channel when coverage cannot be determined. Optional part and bone samples can be sparse.

Production integration needs re/re-clothing's equipped_clothing_id, re/re-entities-world's reader, the camera decoder, and a host-owned local snapshot lease. The host must invalidate recording on session changes and supply the identity generation. Present alone does not supply this lease. The tests exercise the existing recorder and .vclip file pipeline with synthesized snapshot data.

To build the standalone test against an integrated tree, compile tests/entity_tracks_test.cpp with src/recorder/{entity_tracks,reader_track_source,recorder,snapshot_file_sink}.cpp, src/entities/{ped_reader,vehicle_reader}.cpp, src/world/world_reader.cpp and src/clip_format.cpp, with include/ on the header path, C++17 and assertions enabled. Pass a disposable .vclip output path to the executable.

## Controller recording

Shift+F4 saves the retained interval to `%LOCALAPPDATA%/ReplayEditor/clips`. F4 starts or stops a manual take. Manual recording starts a new file part on the first sample at least 45 seconds after the part began so completed media can be copied before the 60-second rings expire. The recorder passes absolute host bounds to the writer. SNAP timestamps and picture timestamps in the file are relative to the first retained sample.

PICT v1 contains completed BC1 pictures. If all pictures would exceed the 512 MiB container limit, the writer distributes the available pictures across the cut. WAVE v1 contains a RIFF/WAVE stream of 48 kHz signed 16-bit stereo from the same host interval. The writer omits WAVE when the interval has no buffered PCM. Up to two saves can be in flight. Each worker writes a private staged file and checks the local session again before publishing it to the gallery.

A host supplying a coherent reader view sets `SnapshotView::local_session_epoch` from the same lease as the data. Its pool generation identifies entities independently of this session token. On a media-only host, SNAP frames carry timing and omit entity and camera channels. A local recording epoch is required for both paths.
