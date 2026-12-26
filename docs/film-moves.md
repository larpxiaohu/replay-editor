# Film moves

Consecutive markers joined by the blend **Film move** form one move: a single curve through every key. `src/playback/film.hpp` evaluates it, for the preview, the 3D export, frozen shots and the drawn path alike. It keeps no state between frames: the result depends on the markers, the recording and the time only.

## In the editor

1. **Camera moves** (open a clip): choose whom to film, press a move. That is all. The move starts at the playhead, rides with the subject and keeps them in focus.
   Moves: orbit, drone fly-by, crane up, chase, alongside, bumper, over the shoulder, whip pan, dolly zoom, push in, hand-held. Without a recorded actor they go round the place in front of the game camera.
2. Every move is made of ordinary keys. Select one to change it, or fly with the free camera and press *Capture Free Camera Pose*. A key that rides on an actor keeps riding.
3. Keys set while flying join into a film move by themselves.
4. While the free camera flies, the path is drawn over the picture with numbered keys, a stroke every half second (close together means slow) and a small camera at the playhead. It never gets into a film.

## Settings of a move

| Setting | Meaning |
| --- | --- |
| Even speed | One speed along the whole path. The keys between are passed when the camera gets there. Soft starts and stops, at most 0.6 s. |
| Camera ignores slow motion | Key times count in film time, so the camera glides on while the world slows down. |
| Hold the subject's size | Dolly zoom. The keys' own fields of view still hold at the keys. |

## Settings of a key

| Setting | Meaning |
| --- | --- |
| Automatic pace / Slow down here | Automatic flows through inner keys and rests at both ends. |
| Replay speed slides | The replay speed goes smoothly to the next key's speed instead of stepping. |
| Curve | Automatic, smooth handles (both in one line) or a corner. The camera comes to rest at a corner. |
| Turns with the subject | Every movement, direction only, or not at all. |
| Smooth ride | Averages the subject's movement over this time, before and after, so nothing lags. |
| Look ahead / Look late | The look-at point runs ahead of the subject or trails it. |
| Keep in focus | A subject of its own for the focus. |
| Keep clear | See below. |

## Why nothing jumps

Place, speed, turning, lens, focus and replay speed are continuous at every key:

- The curve has one tangent direction at each key. Distance along it is a separate monotone function of time with one speed at each key, solved against the true arc length.
- Orientation is a quaternion curve with one angular velocity at each key. The roll goes from key to key by itself, so the horizon stays level during a turn. Turns take the short way.
- Look-at, focus subject, blur and shake cross over with weights that are flat at the keys.
- Recordings hold 30 samples a second. The evaluator averages actors with a cubic B-spline over at least 1/15 s before and after, otherwise a bolted-on camera would tremble with the samples.

`tests/film_test.cpp` measures this at every key of all moves and of 400 random paths.

## Keep clear

The camera moves towards its subject before a recorded person or vehicle gets between, and out again. The evaluator looks 0.6 to 0.8 s ahead and back on a fixed grid, so it moves in early instead of jumping. People and vehicles count as boxes of the usual size. The subject, its passengers and what it sits in do not count.

The ground is taken from where the subject stands (1.0 m below a person's origin, 0.6 m below a vehicle's) and fades out between 8 and 16 m from it.

**Walls and terrain are not known.** The host offers no ray test yet. `markers::Scene::sweep` is the place for one: it answers how far a ball gets from the subject towards the camera.

## File format

Film keys need `CMRK` version 3. See [FILE_FORMAT.md](FILE_FORMAT.md). A path without film keys is still written as version 1 or 2, so older builds keep reading it.

## Test script

- `shot add <move> <from> <to> [player|picked|<actor>]`, for example `f300 shot add orbit 0.0 4.0 player`. Moves: `orbit fly_by crane_up chase side bumper shoulder whip_pan dolly_zoom push_in handheld`.
- `marker3d add ... blend=film`.
