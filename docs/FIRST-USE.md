# First use

A player who has read nothing should have a video after five minutes. `include/replay_editor/first_run.hpp` holds the logic without ImGui or host types, `src/controller/first_use.cpp` the way through a clip, `EditorUi::guide` and `EditorUi::drawNowLine` the drawing.

| Step | What the player sees | How it moves on |
| --- | --- | --- |
| Start | One line at the top for ten seconds: which key records, which opens the editor | F4 / F2, View + X / View + Y |
| Record, stop | REC with the time | F4, or the button, which closes the editor so that play goes on |
| Open | The list with times instead of file names, the newest on top | The guide's button opens the newest |
| Fly | One button enters the clip, frees the camera and hides the window | M sets a camera key, Left / Right move in time |
| Play | V plays the shot along its keys and returns to flying | |
| Export | 1080p60 unless changed; with camera keys set, the export enters the clip by itself | The guide's list is complete and stays until it is closed |

Rules the code keeps:

- The line at the bottom always says the one next thing, with the keys of the device touched last.
- Messages of the log are not shown to the player when `plain_status` knows better words.
- Nothing is lost by leaving: marker, trim, title and project edits are saved when another clip or project is opened and when the editor is closed; settings when their page is left.
- A question is asked only where nothing brings it back: deleting a movie, clearing a Frozen Shot's points, removing a clip from a project, archiving, cancelling an export, restoring the defaults. Deleting a camera key is undone with Ctrl+Z.
- Closing the window with the cross or F2 leaves 3D Replay. While flying, F2 goes to the editor and back. In a Frozen Shot F2 opens its own window, with a pointer and for the pad.
- While a host hides and locks the Windows pointer, the editor draws its own from raw mouse input.
- Text is as high as 1/60 of the picture, at least 14 pixels. The window stands left of the middle and is placed again when the picture changes its size.

`first_run_test`, `editor_ux`, `hotkeys`, `input_routing`, `host_input`, `settings_test` and `v4_scene_first_use` cover this without a game.
