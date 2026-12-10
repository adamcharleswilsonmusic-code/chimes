"""Render seven Rain Tree auditions with the same performance and listening level."""
import array
import ctypes as c
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import wave


ROOT = Path(__file__).resolve().parents[1]
DESTINATION = ROOT / "previews" / "Sound Auditions"
RATE = 44100
DURATION = 9.5
NOTES = (57, 60, 64, 67, 71, 74, 77, 81)  # A natural minor, same branches as the firmware
PAN = (33, 90, 39, 93, 40, 53, 91, 53)
PHRASE = (
    (0.10, 0, 57), (1.52, 0, 100), (2.57, 1, 82), (3.02, 2, 88),
    (3.85, 3, 69), (4.40, 4, 60), (5.20, 2, 78), (5.44, 1, 50), (6.15, 0, 87),
)
OPTIONS = (
    ("Rain Resonator", "cherry", 0), ("Nylon Harp", "gs", 0),
    ("Paper Koto", "gs", 1), ("Cedar Marimba", "gs", 2),
    ("Glass Dew", "gr", 0), ("Thumb Piano", "gr", 1), ("Silk Bloom", "gr", 2),
)
FFMPEG = os.environ.get("FFMPEG") or shutil.which("ffmpeg") or "/Applications/Shutter Encoder.app/Contents/app/Library/ffmpeg"


def build_library(folder, name, *sources):
    path = folder / (name + ".so")
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2", "-ffp-contract=off",
                    "-shared", "-fPIC", *sources, "-lm", "-o", path], check=True)
    return c.CDLL(str(path))


def performance(lib, engine, preset):
    if engine == "cherry":
        lib.cherry_audio_init(736913)
        params = (c.c_uint8 * 7)(9, 3, 0, 66, 64, 40, 0)
        lib.cherry_audio_set(c.byref(params))
        assert [lib.cherry_audio_note(9, 3, b) for b in range(8)] == list(NOTES)
        block = (c.c_int32 * 512)()
    else:
        getattr(lib, engine + "_init")(preset)
        block = (c.c_float * 512)()
    samples = array.array("f")
    def advance(count):
        while count:
            n = min(256, count)
            if engine == "cherry":
                lib.cherry_audio_render(block, n, 4096)
                samples.extend(value / 8388608.0 for value in block[:2*n])
            else:
                getattr(lib, engine + "_render")(block, n)
                samples.extend(block[:2*n])
            count -= n
    for sec, branch, velocity in PHRASE:
        advance(round(sec * RATE) - len(samples) // 2)
        if engine == "cherry":
            lib.cherry_audio_pluck(branch, velocity)
        else:
            getattr(lib, engine + "_pluck")(NOTES[branch], velocity, PAN[branch])
    advance(round(DURATION * RATE) - len(samples) // 2)
    for i in range(RATE // 5 * 2):
        samples[-(RATE // 5 * 2) + i] *= 1 - i / (RATE // 5 * 2)
    return samples


def measure(samples):
    report = subprocess.run([FFMPEG, "-hide_banner", "-nostats", "-f", "f32le", "-ar", str(RATE),
        "-ac", "2", "-i", "-", "-af", "ebur128=peak=true", "-f", "null", "-"],
        input=samples.tobytes(), capture_output=True, check=True).stderr
    loudness = float(re.findall(rb"I:\s*(-?[\d.]+) LUFS", report)[-1])
    peak = float(re.findall(rb"Peak:\s*(-?[\d.]+) dBFS", report)[-1])
    if not (math.isfinite(loudness) and loudness > -65): raise ValueError("Silent audition")
    return loudness, peak


def write_wav(path, audio):
    with wave.open(str(path), "wb") as f:
        f.setparams((2, 2, RATE, 0, "NONE", "uncompressed"))
        f.writeframes(audio)


def main():
    DESTINATION.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=DESTINATION.parent) as tmp:
        folder = Path(tmp)
        libs = {
            "cherry": build_library(folder, "cherry", ROOT / "firmware/src/dsp/cherry_audio.c",
                                    ROOT / "firmware/src/dsp/cherry_fx.c"),
            "gs": build_library(folder, "strings", ROOT / "auditions/strings.c"),
            "gr": build_library(folder, "resonances", ROOT / "auditions/resonances.c"),
        }
        clips = []
        for n, (name, engine, preset) in enumerate(OPTIONS, 1):
            samples = performance(libs[engine], engine, preset)
            loud, peak = measure(samples)
            clips.append((f"{n:02d} {name}", samples, loud, peak))
        # One target across all voices. Leave at least 2 dB true-peak headroom
        # without limiting the softer or more percussive examples.
        target = min([-20.0] + [loud - 2.0 - peak for _, _, loud, peak in clips])
        reel = bytearray()
        gap = bytes((RATE // 2) * 4)
        outputs = []
        for name, samples, loud, peak in clips:
            gain = 10 ** ((target - loud) / 20.0)
            pcm = array.array("h", (round(v * gain * 32767) for v in samples)).tobytes()
            filename = name + ".wav"
            outputs.append(filename)
            write_wav(folder / filename, pcm)
            if reel: reel.extend(gap)
            reel.extend(pcm)
            print(f"{name}: {loud:.1f} → {target:.1f} LUFS, {peak+target-loud:.1f} dBTP")
        master = "Rain Tree - Seven Sounds.wav"
        write_wav(folder / master, reel)
        for filename in [*outputs, master]:
            (folder / filename).replace(DESTINATION / filename)


if __name__ == "__main__":
    main()
