#!/usr/bin/env python3
"""Preview the FM-1 chime renderer and its real audio-driven motion on the host."""
# SPDX-License-Identifier: GPL-3.0-only
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
VOICES = ("Rain Resonator", "Nylon Harp", "Paper Koto", "Cedar Marimba", "Hollow Reed", "Silk Bloom",
          "Aluminum Tube", "Bamboo Chime", "Brass Tube")
SIDE = 240
BYTES = SIDE * SIDE * 2


def frames(binary, folder, seconds, voice, wind):
    audio = folder / "audio.s16"
    with subprocess.Popen([binary, audio, str(seconds), str(voice), str(wind)], stdout=subprocess.PIPE) as proc:
        while raw := proc.stdout.read(BYTES):
            if len(raw) != BYTES:
                raise RuntimeError("Truncated preview frame")
            # The panel receives big-endian RGB565 words.
            rgb = bytearray(SIDE * SIDE * 3)
            for i in range(0, len(raw), 2):
                v = raw[i] * 256 + raw[i + 1]
                r, g, b = v >> 11, (v >> 5) & 63, v & 31
                j = 3 * (i // 2)
                rgb[j:j + 3] = bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
            yield Image.frombytes("RGB", (SIDE, SIDE), bytes(rgb))
        if proc.wait():
            raise RuntimeError("The preview renderer failed")


def render(output, seconds, fps, wind):
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        binary = folder / "preview"
        sources = ["tools/preview_performance.c", "firmware/src/app/cherry_scene.c",
                   "firmware/src/dsp/cherry_audio.c", "firmware/src/dsp/cherry_fx.c",
                   "firmware/src/dsp/pearled_bank.S"]
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2", "-ffp-contract=off",
                        "-DOM_HOST", *sources, "-lm", "-o", binary], cwd=ROOT, check=True)

        sheet = Image.new("RGB", (3 * 256 + 8, ((len(VOICES) + 2) // 3) * 277 + 8), "#192a30")
        painter = ImageDraw.Draw(sheet)
        font = ImageFont.load_default(size=16)
        for i, name in enumerate(VOICES):
            for opening in frames(binary, folder, 1, i, wind):
                pass  # The last frame shows the settled startup tuning.
            x, y = 12 + 256 * (i % 3), 12 + 277 * (i // 3)
            sheet.paste(opening, (x, y))
            painter.text((x, y + SIDE + 5), name, font=font, fill="#f1e3cb")
        sheet.save(output / "Wind Chimes - Nine Materials.png")

        # Match lengths in hundredths of a second even at an inexact GIF rate.
        stills = [im for k, im in enumerate(frames(binary, folder, seconds, 9, wind))
                  if k == 0 or k * fps // 25 != (k - 1) * fps // 25]
        sampled = Image.new("RGB", (120, 120 * min(len(stills), 24)))
        for i in range(sampled.height // 120):
            im = stills[(len(stills) - 1) * i // max(1, sampled.height // 120 - 1)]
            sampled.paste(im.resize((120, 120)), (0, i * 120))
        palette = sampled.quantize(colors=256)
        gif = [im.quantize(palette=palette, dither=Image.Dither.NONE) for im in stills]
        delays = [(round((i + 1) * 100 / fps) - round(i * 100 / fps)) * 10 for i in range(len(gif))]
        gif[0].save(output / "Wind Chimes - Motion.gif", save_all=True, append_images=gif[1:],
                    duration=delays, loop=0, disposal=1, optimize=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "previews")
    parser.add_argument("--seconds", type=int, default=12)
    parser.add_argument("--fps", type=int, choices=range(1, 26), default=12)
    parser.add_argument("--wind", type=int, choices=range(101), default=65)
    args = parser.parse_args()
    render(args.output, args.seconds, args.fps, args.wind)
