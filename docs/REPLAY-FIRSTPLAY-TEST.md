# Replay Editor first-play acceptance

Bench-runner owns this interactive test in the reopened window. Use `<Xiaohu folder>\target\release\victory.exe` from `post/re-hostapi2` at `5fb335ada` and the integrated picture-playback package identified by their producers. Record their commits and compare both hashes with the script output. A passing result covers local single-player picture replay, editing and export. Independent scene cameras require a separate test.

## Offline rehearsal

From the repository root, run the following in PowerShell 7. Use the staged mods directory (including FFmpeg) and the installed-DLL fixture from a Release test build. The script installs into a fresh directory under <local>\tmp, runs the synthetic host, decodes the export, and prints its path. It removes the installation and retains the clip and movie.

~~~powershell
& .\tools\replay-firstplay.ps1 -PackageDir $stage -FakeHost "$build\installed_record_export.exe"
~~~

## Prepare

Use PowerShell 7. Set $stage to the integrated package's staged mods directory containing ReplayEditor.dll, its language catalogs and the packaged FFmpeg. Have a short, recognizable, locally owned music file ready. From the bench desktop run:

~~~powershell
& <local>\post\replay-firstplay.ps1 -PackageDir $stage
~~~

This only checks files and prints hashes. Missing exe, stage or encoder means BLOCKED. After bench-runner has the window, repeat with -Launch. Keep the terminal open until normal game exit. The script takes the shared bench lock, installs through re-installer into a private LOCALAPPDATA on E: for the child, enables the host API in the child, copies the parking save into a fresh run directory and prints its location. It blocks on a hold, closed window, existing game, active compiler or Cargo, waiting build, busy lock, or less than 22 GiB free on E:. A duplicate ReplayEditor.dll in a higher-priority mod folder blocks launch.

## Play through once

| Step | Operator action | Evidence required for PASS |
| --- | --- | --- |
| 1 | Enter the local parking save. Press F2. Navigate the editor and close with F2. | Capture the visible menu. Input moves menu selection while open and returns to the game on close. Capture an explicit local-single-player decision in the host log or UI before step 2. If unavailable, unknown or online, stop and mark BLOCKED. Stay in the local save throughout. |
| 2 | Walk past a recognizable landmark, turn, then stop. After roughly 15 seconds press Shift+F4 once with the editor closed. | Exactly one new gallery item with nonzero duration. Record its identifier, clip path, size and timestamp. |
| 3 | Return to gallery, open the saved clip, close its timeline, then reopen that same item. Turn the live view away if possible. Press K to play, K to pause, scrub back and play again. | Timeline advances and pauses. The landmark, turn and stop appear in recorded order both times. Capture two distinct playback frames with their timecodes. |
| 4 | Create a project with the clip. Add a marker at 2 s, set a text overlay reading FIRSTPLAY for 3–5 s, and add the local music cue starting at 5 s. Save, close the project, reopen it. | Record project path. Capture the reopened timeline showing all three edits at the chosen times. Verify overlay appears and disappears, and music starts on cue during playback. |
| 5 | Press Ctrl+E on the open project. Select a fresh output path in the evidence directory. Record the chosen container, codec, dimensions, fps and range covering all edits. Start export and wait for completion. | Progress reaches completion, a nonempty file closes, and editor input and normal game timing return. Save the actual completion or failure diagnostic. |
| 6 | Exit normally. In a separate player inspect start, overlay interval, music onset and end. Play the full file. | Same landmark sequence, overlay only in its interval, recognizable music and source game sound where present, no frozen tail or premature end. |

## Collect and decide

Keep builds.txt, exit-code.txt, raw layer logs, screenshots, clip, project and output together (copy artifacts if saved elsewhere). In the following commands set $run to the printed evidence directory and $movie to the exported file.

~~~powershell
Get-ChildItem "$run\logs" -File -Recurse | Select-String -Pattern 'mod loaded|mod failed to load|mods: none found|ReplayEditor|host.api|session|capture|clip|marker|project|export|ffmpeg|error|device.removed' | Out-File "$run\events.txt"
ffprobe -v error -count_frames -show_streams -show_format -of json "$movie" > "$run\media.json"
if ($LASTEXITCODE -ne 0) { throw "ffprobe failed with $LASTEXITCODE" }
& "$stage\ReplayEditor\ffmpeg\ffmpeg.exe" -v error -xerror -i "$movie" -map 0:v:0 -map 0:a:0 -f null - 2> "$run\decode-errors.txt"
$decodeExit = $LASTEXITCODE
Set-Content "$run\decode-exit.txt" $decodeExit
if ($decodeExit -ne 0) { throw "Media decode failed with $decodeExit" }
~~~

Use ffprobe from the bench media tools. Verify the loader's actual **mod loaded** line names ReplayEditor.dll at the installed path. Preserve any **mod failed to load** or **mods: none found** line. For API version, callback registration, local-session status, clip save/open, export start/end, encoder exit and dropped frames, quote actual diagnostics with timestamps when available. Write “not emitted” for missing diagnostics and attach direct evidence for that step. A DLL load line alone establishes only loading.

Record PASS only when every row passes, the layer exits normally, both media streams decode through EOF and the probed dimensions, frame rate and decoded frame count match the selected export settings and range (allow one frame for endpoint rounding). Record FAIL with the first failed action and its timestamp. Mark subsequent dependent steps untested. Use BLOCKED for missing prerequisites, including a closed window or unavailable media verification tools.

The runner waits for game exit and uninstalls its package under the bench lock, including after a script error. Existing mod directories are untouched. If the runner itself was forcibly terminated, its private install is invisible to ordinary launches. Once the game is closed, remove that install using the receipt if present:

~~~powershell
& .\tools\install.ps1 -Uninstall -ModsDir "$run\local\victory\mods"
~~~

Retain the run directory for diagnosis.

## Milestone 2 — frozen scene and dolly export

Use the integrated editor DLL and the host under `<local>\post\exe\re-hostapi3`. Record both build hashes. The first-play script above selects the milestone-1 executable. Check the actual process path before recording a milestone-2 result.

1. In a verified local save with the editor closed, press F11. Host commit `38b2db9b2` advertises no pre-view producer. On this build the expected result is refusal, continued game motion, and ordinary game input. Open the editor to inspect the status. Record **BLOCKED (pre-view unavailable)** for the remaining live checks.
2. On a host with a verified v3 main-view producer, save and open a short clip as the shot timeline. Pause timeline playback. Close the editor, watch a moving subject, and press F11. Verify the subject stays fixed while the renderer continues presenting. Use WASD, Q/E and the arrow keys to change position and heading. Look for newly revealed geometry and consistent culling.
3. Open the timeline, select its start, and choose **Add marker here**. Move the camera and add another marker at a later timeline time. Inspect position, rotation and FOV on both markers. Choose the Dolly blend on the first marker, then play the timeline. The camera should travel between the two positions while the subject stays still.
4. Export the selected clip with Ctrl+E. For a project, open its single shot first. Decode the movie and compare its first, middle and final frames with the marked views. Check frame count against the trimmed duration and output rate. Require parallax and stationary scene subjects.
5. Close the editor and press F11 again. Check the very next main view for the native game pose, confirm simulation resumes at its previous native rate, and verify new movement inputs reach the game. Repeat with a key held across the handoff, then repeat with focus loss.

The v3 camera callback's frame ID must identify the corresponding Present for live export. The clock API exposes pause and release. It has no query or lease for a different mod's pre-existing scale or pause. Exact restoration with competing clock writers requires host support.
