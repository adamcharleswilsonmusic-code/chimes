#!/usr/bin/env python3
"""Render a stereo performance or excerpt with the same scene and audio as the FM-1."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FPS = 25


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "previews/wind-chimes-orbit.mp4")
    parser.add_argument("--seconds", type=int, default=120)
    parser.add_argument("--start-ms", type=int, default=0)
    parser.add_argument("--voice", type=int, choices=range(10), default=9)
    parser.add_argument("--wind", type=int, choices=range(101), default=43)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 600 or not 0 <= args.start_ms <= 600000:
        parser.error("seconds must be 1–600 and start-ms must be 0–600000")
    ffmpeg = os.environ.get("FFMPEG") or shutil.which("ffmpeg")
    if not ffmpeg:
        candidate = Path("/Applications/Shutter Encoder.app/Contents/app/Library/ffmpeg")
        if not candidate.is_file():
            raise SystemExit("Set FFMPEG to an installed ffmpeg binary.")
        ffmpeg = str(candidate)
    destination = args.output.resolve()
    destination.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as folder:
        tmp = Path(folder)
        host = tmp / "render"
        audio = tmp / "performance.s16"
        silent = tmp / "orbit.mp4"
        video = tmp / destination.name
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-O2", "-ffp-contract=off", "-DOM_HOST",
            ROOT / "tools/preview_performance.c", ROOT / "firmware/src/app/cherry_scene.c",
            ROOT / "firmware/src/dsp/cherry_audio.c", ROOT / "firmware/src/dsp/cherry_fx.c",
            ROOT / "firmware/src/dsp/pearled_bank.S", "-o", host,
        ], cwd=ROOT, check=True)
        flags = [ffmpeg, "-hide_banner", "-loglevel", "error", "-y"]
        with subprocess.Popen([host, audio, str(args.seconds), str(args.voice), str(args.wind),
                               str(args.start_ms)], stdout=subprocess.PIPE) as renderer:
            try:
                subprocess.run(flags + [
                    "-f", "rawvideo", "-pixel_format", "rgb565be", "-video_size", "240x240",
                    "-framerate", str(FPS), "-i", "pipe:0", "-vf", "scale=480:480:flags=neighbor",
                    "-c:v", "libx264", "-preset", "veryfast", "-crf", "17",
                    "-pix_fmt", "yuv420p", silent,
                ], stdin=renderer.stdout, check=True)
            finally:
                renderer.stdout.close()
            if renderer.wait():
                raise SystemExit("The instrument preview renderer failed.")
        if audio.stat().st_size != args.seconds * 44100 * 2 * 2:
            raise SystemExit("The audio and video durations differ.")
        subprocess.run(flags + [
            "-i", silent, "-f", "s16le", "-ar", "44100", "-ac", "2", "-i", audio,
            "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", video,
        ], check=True)
        video.replace(destination)
    print(destination)


if __name__ == "__main__":
    main()
