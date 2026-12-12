# SPDX-License-Identifier: GPL-3.0-only
"""Check the movies produced by the production WARP -> FFmpeg pipe."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

warp, ffmpeg, ffprobe, build = sys.argv[1:]
cases = [
    ("1080p60", 1920, 1080, 60),
    ("1440p60", 2560, 1440, 60),
    ("4k30", 3840, 2160, 30),
    ("4k60", 3840, 2160, 60),
    ("vertical-1080x1920-60", 1080, 1920, 60),
    ("archive", 66, 258, 60),
]
with tempfile.TemporaryDirectory(dir=build) as directory:
    root = Path(directory)
    for suffix, w, h, fps in cases:
        source = root / "Test clip.mp4"
        archive = suffix == "archive"
        output = root / ("Test clip-" + suffix + (".mkv" if archive else ".mp4"))
        original = root / "Test clip-4k30.mp4"
        if suffix == "4k30":
            original.write_bytes(b"existing movie")
            output = root / "Test clip-4k30-2.mp4"
        subprocess.run([warp, ffmpeg, source, suffix], check=True, timeout=45)
        probe = subprocess.check_output([ffprobe, "-v", "error", "-select_streams", "v:0",
            "-count_frames", "-show_entries", "stream=codec_name,width,height,r_frame_rate,nb_read_frames",
            "-of", "json", output], timeout=30)
        stream, = json.loads(probe)["streams"]
        assert stream == dict(codec_name="ffv1" if archive else "h264", width=w, height=h,
                              r_frame_rate=f"{fps}/1", nb_read_frames="2"), stream
        if suffix == "4k30":
            assert original.read_bytes() == b"existing movie"
        if archive:
            pixels = subprocess.check_output([ffmpeg, "-v", "error", "-i", output,
                "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"], timeout=30)
            assert pixels == b"".join(bytes(color) * (w * h)
                                      for color in [(255, 0, 0, 255), (0, 255, 0, 255)])
