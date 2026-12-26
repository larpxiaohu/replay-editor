# Recording cost envelope

## How it works now

- The host's scene callback copies flat arrays into a reused buffer. The Present thread passes a pointer on. A worker below normal priority turns samples into finished two-second blocks and is the only one that allocates or compresses. The Present thread takes no lock the worker holds.
- A full queue loses samples, never a frame of the game. When the record would outgrow its share of memory the detail goes first: 15 samples a second, then skeletons only for the player and the eight nearest actors, then the three nearest and near props at 10 a second. Old pictures are thinned out to one a second. Only then does the window get shorter. A block keeps one level from start to end.
- The memory limit covers scene, pictures and sound. Automatic: 128 MB below 11 GB of RAM, 256 MB below 20 GB, else 400 MB. With less than 1.6 GB free it halves, below 800 MB it goes to a quarter, and it returns a step at a time after 20 s with room.
- Saving gathers pointers and writes the file as a stream at background priority. A manual take is appended to `Take-*.vtake` files beside the clips about every four seconds and flushed. After the stop it becomes clips of about two minutes or 256 MB, tied together by a project. A journal left by a game that ended is turned into clips at the next start.
- A load ends a manual take at the last sample before it. A pause does not. A load is a second without samples or without a player after which fewer than one actor in ten is still there.
- The rolling record is off until the player switches it on (`bufferSeconds`, 0 to 600). While nothing is recorded and the editor is closed the host is asked to stop gathering scenes.

## Measured

`recording_bench` on a Ryzen 7 9800X3D, made-up scenes, other work running beside it on both sides. One sample every 33 ms.

| | Before | Now |
|---|---:|---:|
| Present thread per sample, 136 actors with 6,157 joints | 630 us | 1.6 us |
| Present thread per sample, 244 actors with 16,340 joints | 1,775 us | 1.8 us |
| Script thread per sample (copy of the host's snapshot) | 223 / 615 us | 25 / 50 us |
| Present thread when the player saves | 30 to 70 ms | 1 us |
| A 60 s window holds, street / crowd | 23.6 / 9.5 s | 60 / 60 s |
| A manual take ended by itself after | 36 / 14.6 s | - |
| Worker | - | 4 to 5 % of one core |

Pictures are not in this table: the copy on the card, the read back and the hardware encoder need a run in the game.

The sections below are the original plan.

Sizing proposal for a 60 s local single-player ring at 60 Presents/s. Rates below are decimal MB/minute of retained payload. CPU figures are engineering allocations, not observed timings. The benchmark hold remains in effect.

| Track | Example population and sample rate | MB/min |
|---|---|---:|
| Character roots and outfit IDs | 24 visible, 61 B each, 30 Hz | 2.635 |
| Character bones | 4 nearby rigs, 80 verified bones each, 50 B/bone, 30 Hz | 28.800 |
| Occupied vehicles | 8 roots with lights and 4 parts each, 234 B, 30 Hz | 3.370 |
| Props | 64 transforms, 52 B each, 30 Hz | 5.990 |
| Camera, world, counts, SNAP and ETRK framing | reserve 256 B/sample, 30 Hz | 0.461 |
| Audio | 48 kHz stereo signed PCM16 | 11.520 |
| Picture, proposed hardware path | 1080p60 at 12 Mbit/s including keyframes, enforce a byte cap | 90.000 |
| **Combined planning figure** | **60 s rolling payload** | **142.776** |

Based on ETRK v1 (f25a492), canonical audio and PICT v1 (600e334). Vehicle coverage currently depends on occupied vehicles and verified part poses. Actual rig length varies. Each extra fully sampled 80-bone rig adds 7.2 MB/min above its existing root. Full detail on all 24 raises the combined figure to 286.8 MB/min. A slower game frame rate must never trigger catch-up sampling bursts.

The implemented 1080p BC1 path at 8 Hz adds 497.664 MB/min in place of 90. The combined 550.44 MB exceeds the 512 MiB (536.87 MB) container cap before a save. At 4 Hz BC1 contributes 248.832 MB/min, for about 301.61 MB total. Negotiate the rate before arming. Eight Hz at 1280x720 would use 221.184 MB/min if the host supplies that surface. A lower BC1 cadence helps storage but does not establish a CPU time bound.

Limit each track in bytes as well as duration. Charge a retained keyframe segment before the left boundary, encoder overshoot, queued packets and pinned save blocks against separate reservations. Bound save concurrency and stream manual recording and clip serialization in chunks. Current serializers can duplicate whole buffers. Account separately for GPU encoder surfaces, BC1 readback and RGBA scratch, snapshot leases, and worker staging when sizing peak memory.

## Capture policy

On a coherent local-session lease, capture a complete root roster for every supported visible character, occupied vehicle and pooled prop at 30 Hz. Rank characters by camera distance with stable handle tie-breaking. Start full poses inside 15 m and keep them until 18 m, prioritizing the camera target. Admit only verified complete rigs that fit the per-sample bone-byte quota (16,000 B in this example). Record roots for the rest and expose coverage to the editor. With no valid camera, select roots only. Distant animation cannot be reconstructed for arbitrary close-up camera cuts. At a tier change, interpolate only bones present in both bounding poses within the same generation. Never interpolate across missing samples, reused handles or a session transition.

Select indices per character before bulk pose reads. The current adapter takes one shared index list and needs per-character selection. Do visibility culling and bounded pool traversal on the lease worker. If a complete roster cannot fit, drop that sample and mark a gap instead of publishing an apparently empty world. Bounded latest-only queues discard stale pending requests. Timestamp scene, picture and audio from the same host clock. On session invalidation discard pending work and invalidate all track histories.

## CPU acceptance budget

Target incremental CPU demand per 60 Hz frame, all active tracks: 0.27 ms with 0.03 ms margin. Proposed allocations: Present eligibility, timestamp and lease handoff 0.025 ms; picture submission 0.035 ms; scene acquisition and visibility 0.065 ms; ETRK encoding and ring publication 0.055 ms; audio ingestion 0.025 ms; picture worker and packet retention 0.055 ms; scheduling/accounting 0.010 ms. At 30 Hz the two scene allocations together allow 0.24 ms per sampled frame on average. This average does not constrain spikes. The render callback has its own 0.060 ms p99 wall-time target. No waits for fences, lease completion, encoder output or clip writes on Present.

On representative hosts, require under 0.30 ms/frame aggregate incremental thread CPU over each steady 60 s window versus disarmed, plus under 0.30 ms p99 summed CPU in aligned frame intervals. Attribute delayed work and encoder helper threads, and report GPU time, frame misses, audio gaps, coverage and dropped samples separately. Test 30/60/120 Hz, dense crowds, encoder busy, rolling saves, resize and long manual captures. Worker migration alone cannot meet the aggregate target. If sustained over budget, reduce bone quota, then scene cadence and picture rate, reporting actual coverage. If even minimum all-track capture fails, surface the unmet target. Software BC1 compression in particular needs measurement before claiming compliance.

## Deferred microbenchmarks

bench/entity_encode.cpp builds against the integrated recorder-track headers and src/recorder/entity_tracks.cpp. It times the production ETRK encoder on preallocated sparse and full-detail fixtures and checks exact encoded byte counts. Build optimized without LTO, e.g. g++ -std=c++17 -O2 -I <integrated>/include bench/entity_encode.cpp <integrated>/src/recorder/entity_tracks.cpp -o <build>/entity_encode.exe. Once the hold lifts, run that executable and record p50, p99 and max elapsed time, compiler flags, CPU and sample bytes. These warm-cache results exclude acquiring the source lease, all GPU work, audio and the ring copy.

For integration measurements, bracket lease acquisition through release, Present copy recording, fence-to-packet completion, PCM callback and completed-packet ring append independently. Compare each worker enabled and disabled with identical synthetic input, then run all tracks together. Include GPU-encoder and BC1 fallback separately. Verify output timestamps and sample counts alongside timings so a skipped picture or unavailable entity channel cannot appear as a speedup.
