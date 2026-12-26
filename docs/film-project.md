# A film of several clips

Page **Projects**. A project lays clips one behind the other, with music under them, and plays or exports them as one film.

## In the editor

1. *New Project*, then *Add clip* for each clip. Clips with a 3D recording are laid in as 3D.
2. *Play the whole film*: the window goes away, the camera follows the keys of each clip, from cut to cut without leaving 3D. `V` stops, `F2` opens the editor. At its end the editor comes back.
3. On the time line: pull the end of a clip to trim it, its beginning to start later in the recording, its middle to put it elsewhere. `S` cuts at the red line, `M` sets a mark, `Del` takes the clip out, `Ctrl+Z` / `Ctrl+Y`, `Ctrl` + wheel zooms. All of it also stands below as rows, sliders and buttons (pad).
4. *Add music...*: choose a WAV, MP3, FLAC or OGG in the editor's own list. The beat is looked for by itself; it shows as golden lines, the first beat of a bar brighter. Ends of clips snap to beats and marks; hold `Alt` to go between them.
5. *All cuts onto the beat* moves every cut to its nearest beat, from the first clip to the last.
6. *To the next clip*: cut, through black or white, wipes, circle; dissolve only between two clips shown as pictures, because two 3D scenes cannot stand at once.
7. *Finished Movies* plays a film with its sound, opens its folder with the film selected, and deletes that one file only.

## How it works

- `src/controller/film.hpp`: pure arithmetic. A clip's length in the film counts slow motion. Transitions are ordinary overlay cues at the ends of the clips, so preview and both exports show them without knowing about them; they go along when an end moves.
- `src/controller/film_desk.hpp`: reads clips and music once, on one thread below normal priority, and builds the sound of the film: recorded sound bent with the slow motion, music at its own pace. The same positions as the export.
- `src/audio/beats.cpp`: rise of 24 bands every 5 ms, tempo by self-likeness, beats by dynamic programming. Within 10 ms on made-up drums from 76 to 174 beats a minute. No beat is shown when none stands out. Half / double and a shift can be set by hand; they are kept in the project.
- `src/controller/project_play.cpp`: keeps one scene lease for the whole film. In the last 8 s before a cut the people and cars of the next clip are made ahead, 40 m below their place and invisible (`V4SceneHost::prepare_next`), at most as many as the budget leaves. At the cut they take the place of the others. If fewer than 60 % stand, the film and its music wait, 8 s at most.
- Clips are read ahead on a thread of their own. Two parts of one recording share it.
- A clip without a 3D recording shows its recorded picture (8 a second), full screen, under the titles.
- Project file version 4: as version 3, then tracks of the film as a whole. `FILM` v1: marks (u32 count, u32 ms each), beat choices (u32 count; file name with u32 length, i32 shift in ms, u32 tempo 0 / 1 half / 2 double). Written only when there is something in it, so other projects stay readable by older versions.

## Limits

- The world round the next clip is loaded only at the cut: far away it may still be filling in for a moment, like in the export.
- Film and music are kept in memory: about 11 MB for each minute of sound.
