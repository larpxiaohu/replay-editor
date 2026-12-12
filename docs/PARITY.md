# Replay editor feature parity

This checklist covers the 0.1.0 first-playable candidate at integration snapshot `2c25243`. The Release DLL was built from `4be0af5`. All 62 integrated tests passed offline. The synthetic-host milestone saves a rolling clip, reopens it, exports it through FFmpeg and checks decoded pixels, stereo samples and presentation times. Live acceptance is pending for every workflow. [Integration record](../STATUS.md) · [Milestone fixture and its host boundaries](milestone1.md)

| Feature | Evidence at this snapshot | Remaining acceptance check |
|---|---|---|
| Rolling and manual recording | F4 and Shift+F4 reach the recorder. Picture formats support hardware H.264, BC1 fallback, native HDR and capture gaps. | Save both kinds of take on a confirmed local session. Check retained history and stop on loss of session authority. |
| Clip gallery | Editing service handles reopening, thumbnails, favourites and archive. | Reopen the same saved take twice and check its identity, thumbnail and duration. |
| Original-view playback | Saved picture and audio tracks support seeking. The milestone checks the reopened media timeline. | Play, pause, step and scrub in the host with recognizable action and audible sync. |
| Historical scene replay | Entity readers, pose prototypes and cleanup fixtures cover parts of scene reconstruction. | Reopen one instant from two viewpoints with the same poses, vehicles and previously hidden surfaces. Restore the live session on exit. |
| Live free camera | Camera movement and viewport lifetime have component tests. | F11 needs a verified pre-cull callback. Check visibility and restoration in the host. |
| Multi-clip timeline | Project editing supports trim, split, duplicate, reorder and playback across segments. | Save and reopen repeated uses of one clip with distinct trims. Compare the exported cuts. |
| Marker authoring | Typed marker paths persist per segment, with inherited paths and overrides. | Check independent paths after duplication and marker-property copying in the UI. |
| Camera modes and targeting | The evaluator handles recorded/free poses, presets, attachment and look-at. | Verify real subject and bone transforms at the playhead, including after backward seeking. |
| Dolly and blends | Preview, playback and export fixtures exercise the shared world-space evaluator. | Apply evaluated paths to a reconstructed scene and check cuts and easing in the rendered frames. |
| Marker speed and slow motion | Markers carry speed and the audio renderer supports variable rates. | Verify matching picture, audio and export durations across 5% and 200% segments. |
| Depth of field | Components support aperture, linear-depth blur and picking from a matching depth image. | Supply historical depth and compare preview and export at the selected focus distance. |
| Camera shake and motion blur | FX code supports seeded shake, motion vectors and shutter accumulation. | Verify repeatable results across seeks and cuts with real motion inputs. |
| Filters | SDR grades can be selected for export. Native HDR export uses the original look. | Compare the preview and encoded SDR shot at different strengths. |
| Titles and captions | The editing service stores timed cues and the compositor draws styled text. | Save and reopen a cue, then check placement and first/last visible frames. |
| Fades and transitions | Fade and dissolve composition exists. Dissolves require an incoming picture. | Compare the start, midpoint and end of a two-clip transition in preview and export. |
| Game audio and imported music | Export mixes captured PCM with a local music file using trim, gain, fades and ducking. Offline tests check audio timing. | Audition and compare cue onset and level in live playback and the movie. |
| Score, ambience and effects tracks | The recorded final mix and local music lane are available. Separate source buses and authored score, loop and one-shot lanes remain open. | Seek across cues with independent track gains and correct loop and trigger timing. |
| Export and progress | Ctrl+E resolves the active project or clip. Tests cover decoded movie contents, HDR, submission handling and cancellation. | Complete and cancel exports in the host. Check the file, timing, input and clock restoration. |
| Settings, input and languages | Settings store shortcuts, language, duration, volume and export defaults. Fourteen catalogs and gamepad navigation have offline coverage. | Restart with changed settings. Check translated controls, physical inputs and focus handoff. |
| Finished movie gallery and stills | Movies and PNG sequences can be written to disk. An in-editor finished-output browser and single-frame still workflow remain open. | Browse a finished movie and save a still from the playhead. |
| Director staging | Shot-list helpers store offline drafts. Live actor casting, actions, placement, weather and time controls remain in development. | Wire draft authoring and apply into the editor, then verify reversible staging and teardown. |

For player-facing limits see [Known limits](../KNOWN-LIMITS.md). Technical evidence includes the [project and clip formats](FILE_FORMAT.md), [scene replay design](scene-replay.md), [camera contract](SCENE_CAMERA.md), [audio](audio.md) and [export presets](EXPORT.md).
