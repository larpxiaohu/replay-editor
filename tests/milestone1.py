# SPDX-License-Identifier: GPL-3.0-only
"""Run the fake host in an empty gallery and verify the completed movie."""
from fractions import Fraction
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def run(*args, cwd=None):
    return subprocess.run(args, cwd=cwd, check=True, stdout=subprocess.PIPE, timeout=40).stdout


class AudioStartError(RuntimeError):
    pass


def verify_timeline(ffprobe, movie):
    probe = json.loads(run(ffprobe, "-v", "error", "-show_frames", "-show_streams",
                           "-show_entries", "stream=index,codec_type,time_base,sample_rate:"
                           "frame=stream_index,pts,nb_samples", "-of", "json", movie))

    def frames(kind):
        stream, = (s for s in probe["streams"] if s["codec_type"] == kind)
        return stream, [f for f in probe["frames"] if f["stream_index"] == stream["index"]]

    video, pictures = frames("video")
    timestamps = [f["pts"] * Fraction(video["time_base"]) for f in pictures]
    if timestamps != [Fraction(i, 8) for i in range(3)]:
        raise RuntimeError(f"Unexpected video presentation times: {timestamps}")

    audio, packets = frames("audio")
    rate = int(audio["sample_rate"])
    tick = Fraction(audio["time_base"])
    if rate != 48000 or not packets:
        raise RuntimeError("Expected 48 kHz audio")
    if packets[0]["pts"] != 0:
        raise AudioStartError(f"Audio starts at {packets[0]['pts'] * tick} seconds")
    samples = 0
    for packet in packets:
        start = packet["pts"] * tick
        # Matroska rounds packet PTS to the nearest millisecond.
        if abs(start - Fraction(samples, rate)) > Fraction(1, 2000):
            raise RuntimeError(f"Unexpected audio time at sample {samples}: {start}")
        samples += packet["nb_samples"]
    if Fraction(samples, rate) != Fraction(3, 8):
        raise RuntimeError("Expected audio to end at 375 ms")


host, mod, ffmpeg, build = (Path(arg).resolve() for arg in sys.argv[1:5])
ffprobe = Path(sys.argv[5]) if len(sys.argv) > 5 else ffmpeg.with_name("ffprobe.exe")
# The rolling record is off until switched on, and films are 1080p60 unless told to keep the size recorded.
(mod.parent / "ReplayEditor.settings").write_text("ReplayEditor 1\nbufferSeconds 60\nexportPreset 0\nguideDone 1\n")
with tempfile.TemporaryDirectory(dir=build) as directory:
    run(host, mod, ffmpeg, cwd=directory)
    movie = Path(directory) / "rolling.mkv"
    # Forcing the input decoder also catches a change to a different video codec.
    pixels = run(ffmpeg, "-v", "error", "-c:v", "ffv1", "-i", movie, "-map", "0:v:0",
                 "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1")
    expected = b"".join(bytes(color) * (64 * 64) for color in
                        [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255)])
    if pixels != expected:
        raise RuntimeError("Decoded FFV1 frame count, order or pixels differ")
    pcm = run(ffmpeg, "-v", "error", "-i", movie, "-map", "0:a:0", "-f", "s16le", "pipe:1")
    expected = b"".join(struct.pack("<hh", value, -value) for i in range(3)
                        for value in (100 * i + j % 67 for j in range(6000)))
    if pcm != expected:
        raise RuntimeError("Decoded stereo samples differ from the captured packets")

    verify_timeline(ffprobe, movie)
    # Stream-copy the exact same samples and pixels, shifting only audio PTS.
    delayed = Path(directory) / "late-audio.mkv"
    run(ffmpeg, "-v", "error", "-i", movie, "-itsoffset", "0.125", "-i", movie,
        "-map", "0:v:0", "-map", "1:a:0", "-c", "copy", delayed)
    try:
        verify_timeline(ffprobe, delayed)
    except AudioStartError:
        pass
    else:
        raise RuntimeError("Delayed audio passed the timeline check")
