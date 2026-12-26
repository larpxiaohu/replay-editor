# SPDX-License-Identifier: GPL-3.0-only
"""Usage: python export_stream.py WARP_TEST.exe FFMPEG.exe BUILD_DIRECTORY"""
from array import array
from fractions import Fraction
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import wave


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE, timeout=40).stdout


warp, ffmpeg, build = (Path(arg).resolve() for arg in sys.argv[1:])
with tempfile.TemporaryDirectory(dir=build) as directory:
    root = Path(directory)
    movie = root / "frames.mkv"
    run(warp, ffmpeg, movie)
    pixels = run(ffmpeg, "-v", "error", "-i", movie, "-f", "rawvideo",
                 "-pix_fmt", "rgba", "pipe:1")
    expected = b"".join(bytes(color) * (66 * 258)
                        for color in [(255, 0, 0, 255), (0, 255, 0, 255)])
    if pixels != expected:
        raise RuntimeError("Decoded FFV1 frames differ in count, order, or pixels")

    for surface in ("sdr10", "hdr10", "scrgb"):
        movie = root / (surface + ".mkv")
        run(warp, ffmpeg, movie, "ffv1", "", surface)
        decoded = run(ffmpeg, "-v", "error", "-i", movie, "-f", "rawvideo",
                      "-pix_fmt", "rgba", "pipe:1")
        expected = b"".join(bytes(color) * (66 * 258)
                            for color in [(255 if surface == "sdr10" else 238, 0, 0, 255), (128, 128, 128, 255)])
        # SDR white of an HDR picture sits on the shoulder that leaves room for lamps and sky.
        # PQ quantization of saturated primaries can shift the darkest channels.
        if len(decoded) != len(expected) or max(abs(a-b) for a,b in zip(decoded,expected)) > 3:
            raise RuntimeError(f"Incorrect decoded {surface} pixels")
    composed = root / "composed.mkv"
    run(warp, ffmpeg, composed, "composed")
    pixels = run(ffmpeg, "-v", "error", "-i", composed, "-f", "rawvideo",
                 "-pix_fmt", "rgba", "pipe:1")
    expected = b"".join(bytes(color) * (66 * 258)
                        for color in [(255, 255, 255, 255), (188, 255, 188, 255)])
    if pixels != expected:
        raise RuntimeError("Decoded FFV1 project transition differs from preview")

    for codec, profile in (("hevc", "Main 10"), ("av1", "Main")):
        for surface in ("hdr10", "scrgb"):
            movie = root / f"{codec}-{surface}.mp4"
            run(warp, ffmpeg, movie, codec + "-hdr", "", surface)
            probe = json.loads(run(ffmpeg.with_name("ffprobe.exe"), "-v", "error",
                                   "-show_streams", "-show_frames", "-of", "json", movie))
            stream, = probe["streams"]
            expected = dict(codec_name=codec, profile=profile, pix_fmt="yuv420p10le",
                            color_space="bt2020nc", color_range="tv",
                            color_transfer="smpte2084", color_primaries="bt2020")
            if any(stream.get(k) != v for k, v in expected.items()):
                raise RuntimeError(f"Incorrect {codec} HDR10 stream tags: {stream}")
            mastering = next(d for d in probe["frames"][0]["side_data_list"]
                             if d["side_data_type"] == "Mastering display metadata")
            target = dict(red_x=.708, red_y=.292, green_x=.170, green_y=.797,
                          blue_x=.131, blue_y=.046, white_point_x=.3127, white_point_y=.329,
                          min_luminance=.005, max_luminance=1000)
            if any(abs(float(Fraction(mastering[k]))-v) > .0001 for k, v in target.items()):
                raise RuntimeError(f"Incorrect mastering target: {mastering}")
            samples = array("H", run(ffmpeg, "-v", "error", "-i", movie, "-f", "rawvideo",
                                     "-pix_fmt", "yuv420p10le", "pipe:1"))
            plane = 66 * 258
            if len(samples) != plane * 3:
                raise RuntimeError("Expected two 4:2:0 frames")
            # Limited-range BT.2020 NCL from the 203-nit Rec.709 red and 1000-nit grey fixtures.
            offset = 0
            for expected_codes in ((394, 437, 607), (723, 512, 512)):
                for count, code in zip((plane, plane//4, plane//4), expected_codes):
                    if max(abs(s-code) for s in samples[offset:offset+count]) > 12:
                        raise RuntimeError(f"Incorrect {codec}/{surface} plane at {offset}")
                    offset += count

    audio = root / "source.wav"
    with wave.open(str(audio), "wb") as wav:
        wav.setparams((1, 2, 48000, 0, "NONE", ""))
        wav.writeframes(bytes(3200))
    frames = root / "png"
    run(warp, ffmpeg, frames, "png", audio)
    if sorted(p.name for p in frames.iterdir()) != ["000001.png", "000002.png", "audio.wav"]:
        raise RuntimeError("Incomplete PNG export")
    if (frames / "audio.wav").read_bytes() != audio.read_bytes():
        raise RuntimeError("Audio sidecar mismatch")
    mp4 = root / "audio.mp4"
    run(warp, ffmpeg, mp4, "h264", audio)
    run(ffmpeg, "-v", "error", "-i", mp4, "-map", "0:a:0", "-f", "null", "-")
    if list(root.glob(".replay-export-*")):
        raise RuntimeError("Export staging directory left behind")

    # Keep game in the left channel and music in the right for sample comparisons.
    import struct
    def fixture(name, frames):
        path = root / name
        with wave.open(str(path), "wb") as wav:
            wav.setparams((2, 2, 48000, 0, "NONE", ""))
            wav.writeframes(b"".join(struct.pack("<hh", *pair) for pair in frames))
        return path

    game = fixture("game.wav", [(22000, 0)] * 1600)
    music = fixture("my music.wav", [(0, -8000)] * 240 + [(0, 8000)] * 1500)
    for codec, extra in (("ffv1", []), ("png", ["duck"])):
        output = root / ("mixed.mkv" if codec == "ffv1" else "mixed png")
        run(warp, ffmpeg, output, codec, game, "sdr8", music, *extra)
        pcm = run(ffmpeg, "-v", "error", "-i", output if not extra else output / "audio.wav",
                  "-map", "0:a:0", "-f", "s16le", "pipe:1")
        samples = list(struct.iter_unpack("<hh", pcm))
        assert len(samples) == 1600
        assert samples[0] == (0, 0) and samples[240][0] == 11000
        assert samples[600][0] == 22000 and samples[1439][1] == 0
        assert samples[143][1] == 0 and 0 < samples[240][1] < 4000
        if extra:
            assert 0 < samples[1090][1] < 3000
        else:
            assert samples[1090][1] == 4000 and 0 < samples[1330][1] < 4000

    music_only = root / "music only.mkv"
    run(warp, ffmpeg, music_only, "ffv1", "", "sdr8", music)
    pcm = run(ffmpeg, "-v", "error", "-i", music_only, "-map", "0:a:0", "-f", "s16le", "pipe:1")
    samples = list(struct.iter_unpack("<hh", pcm))
    assert len(samples) == 1600 and samples[600] == (0, 4000)
