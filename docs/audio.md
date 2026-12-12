# Replay audio

Call `replay::audio::attach_audio(api)` on the mod initialization thread. The v1 host keeps the callback until process exit. Keep the module loaded. The callback accepts packed interleaved PCM8/16/24/32 and float32. A null sample buffer records silence. Packed stereo PCM16 at 48 kHz is the clip format. Mono duplicates to both sides. For wider layouts the first two channels are retained. Sample-rate conversion uses nearest input samples.

The ring starts disarmed. On every title/session change, call `host_capture().set_local_session(confirmed_local_single_player)`, including false on unload or unknown mode. This invalidates old ring contents. The v1 host table does not expose online status. Leave capture disarmed until the controller supplies authoritative session state. The controller must also discard pending saves on a change in session.

Select audio with `host_capture().snapshot(first_present_ns, exclusive_end_ns)`. Use the same monotonic host clock as recorder frames (multiply recorder microseconds by 1000). The host timestamp marks packet submission. Device latency, scheduler jitter and different speaker arrangements affect the match to what the player heard. Gaps become silence and duplicate/overlapping samples are trimmed. A busy snapshot drops incoming blocks without waiting on the audio thread. The default history uses 11,520,000 bytes, plus the requested snapshot. The snapshot interval may cover at most the ring duration. Drain long manual takes in consecutive windows while recording.

Write a snapshot to a binary stream with `Clip::write_wave`. Store the WAV with its clip or as a clip payload. Load the canonical WAV with `Clip::read_wave`. Use `Preview::play(shared_clip, clip_seconds, speed)` for system-default Windows output, restart on a seek or rate change, and call `stop()` on pause. The two queued buffers hold up to 40 ms of PCM. Preview uses waveOut and links winmm. Replaying the final mix preserves its recorded listener perspective.

For a straight export, close the WAV file and pass its path as `replay::exporting::Settings::audioWav`. For trims, multi-clip edits or speed changes, render each timeline interval through `Clip::render` at the requested speed into the export track. Use differences of cumulative 48 kHz sample boundaries for the output intervals, including at fractional video rates. Carry the returned fractional source position across contiguous intervals. Pitch changes with playback speed.

The synthetic test in tests/audio_test.cpp exercises callback registration, session gating, timestamp slicing, ring expiry, interpolation and WAV I/O. It requires the v1 host header and the three src/audio translation units.

## Project audio mixes

Open **Projects → Project audio** to set game volume keys and add local WAV, MP3, FLAC or Ogg files. A key sets the gain at a project timestamp. Gain interpolates linearly and holds the nearest value outside the key range. Each music track has a project start, source offset, duration, two linear fades and a gain. Ducking lowers music when the post-volume game track is loud. Overlapping tracks add together and high gains can clip. Projects store paths, so moving music requires removing the old entry and adding the new path.

The project service supplies `Snapshot::projectAudio` and applies `Action::setProjectAudio` to the identified project's `audio` field. At export, copy that field to `Settings::audio` and use the timeline-rendered game WAV for `Settings::audioWav`. An empty game path supplies silence. FFmpeg mixes at 48 kHz stereo and trims the result to video duration. PNG exports write the mix to audio.wav.
