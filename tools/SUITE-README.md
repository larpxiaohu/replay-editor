# Camera suite {version} (experimental)

Films what you play as a real scene: play it back, fly a free camera through it, set camera moves, direct actors and
save it as a video. For story mode only, with game version 1.0.2.1.

## Start

1. Open `Xiaohu-Launcher.cmd`, page **Mods**, and switch **Camera suite** on. The first time it also fetches FFmpeg
   from its publisher (about 105 MB, once; 245 MB on the drive). Without it you can record and play back, but not save
   a video.
2. Press PLAY and load a story mode save.
3. **F2** opens the suite. **F4** starts and stops a recording. **F1** inside the suite shows all keys.

`XIAOHU_CAMERA_SUITE=1` in `victory-settings.txt`, or **Camera suite** in the F1 menu, is the same switch. While it is
off nothing of this folder is loaded.

## Take it out

Switch it off, or click **Remove** on the same page: that deletes this folder with FFmpeg and the settings made inside
the suite. Your recordings and projects stay in `%LOCALAPPDATA%\ReplayEditor`; delete that folder yourself when you do not want them any more.

## If it does not start

The game says so on the screen and runs without it. "Belongs to another version" means that this folder and the
program are from two releases: take both from the same zip.

## Licence and source

The camera suite is free software under the GNU General Public License version 3: `LICENSE`. Where it comes from and
who wrote it: `NOTICE.md` and `THIRD_PARTY_NOTICES.md`. The complete source of this very build, with its build scripts,
is beside it in `{source}` (commit {commit}). FFmpeg is not part of this folder; its publisher offers its source at
<https://github.com/GyanD/codexffmpeg/releases/tag/9.1>.
