#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build and verify the FM-1 Pearled Aluminum bank from its native Live render.

Requires numpy, scipy and soundfile/libsndfile. Run --help for the input layout.
"""
import argparse
from bisect import bisect_left
from heapq import nsmallest
import hashlib
import io
import json
import math
from pathlib import Path
import struct

import numpy as np
from scipy import signal
import soundfile as sf

SOURCE_RATE = 48000
RATE = 24000
SLOT = SOURCE_RATE * 4
FRAMES = RATE * 3
NOTES = range(39, 106, 6)
ORIGINAL_ROOTS = 10
ORIGINAL_BANK_HASH = "5325a5b523cc2db6b475b94c5dd8982304b42b8eeaebb971342003c356522ecb"
SHARED_GAIN = 2.8054429843822226
BLOCK = 256
SPB = (BLOCK - 4) * 2 + 1
BLOCKS = math.ceil(FRAMES / SPB)
STEPS = (7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,
         73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,
         449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,
         2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,
         7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,
         24623,27086,29794,32767)
INDEX = (-1,-1,-1,-1,2,4,6,8)
NAMES = ('C','Db','D','Eb','E','F','Gb','G','Ab','A','Bb','B')

def note_name(n):
    return f'{NAMES[n % 12]}{n // 12 - 1}'

def db(power):
    return 10 * math.log10(max(1e-20, float(power)))

def chunk(name, contents):
    return name + struct.pack('<I', len(contents)) + contents + bytes(len(contents) % 2)

def wave(parts):
    return chunk(b'RIFF', b'WAVE' + b''.join(parts))

def master_name(note):
    return f'Pearled Aluminum - {note:03d} {note_name(note)}.wav'

def tagged_master(x, note):
    # The four-second stereo float samples remain bit-for-bit equal to Live's WAV.
    width = x.shape[1]
    fmt = struct.pack('<HHIIHH', 3, width, SOURCE_RATE, SOURCE_RATE * width * 4, width * 4, 32)
    smpl = struct.pack('<9I', 0, 0, round(1000000000.0 / SOURCE_RATE), note, 0, 0, 0, 0, 0)
    info = b'INFO' + chunk(b'INAM', f'Pearled Aluminum - {note_name(note)}'.encode() + b'\x00')
    info += chunk(b'ICMT', f'MIDI {note}, velocity 96. Original Ableton Live Collision strike.'.encode() + b'\x00')
    return wave([chunk(b'fmt ',fmt),chunk(b'fact',struct.pack('<I',len(x))),chunk(b'smpl',smpl),
                 chunk(b'LIST',info),chunk(b'data',np.asarray(x,dtype='<f4').tobytes())])

def magnitude(step, code):
    delta = step >> 3
    if code & 4:
        delta += step
    if code & 2:
        delta += step >> 1
    if code & 1:
        delta += step >> 2
    return delta


def advance(predictor, index, code):
    delta = magnitude(STEPS[index], code)
    predictor += -delta if code & 8 else delta
    return (max(-32768, min(32767, predictor)), max(0, min(88, index + INDEX[code & 7])))


# Precompute the eight quantization levels and their seven midpoints at each
# standard IMA step size. Every encoded block includes an independent state.
LEVELS = [[magnitude(step, k) for k in range(8)] for step in STEPS]
THRESHOLDS = [[(a + b) // 2 for a, b in zip(row, row[1:])] for row in LEVELS]


def encode_one(predictor, index, target):
    error = target - predictor
    level = bisect_left(THRESHOLDS[index], abs(error))
    delta = LEVELS[index][level]
    predictor += -delta if error < 0 else delta
    code = level | (8 if error < 0 else 0)
    return (code, max(-32768, min(32767, predictor)), max(0, min(88, index + INDEX[level])))


def initial_index(frames, last):
    # Test step sizes near the observed slope, plus the previous block's index.
    slopes = sorted((abs(b - a) for a, b in zip(frames[:12], frames[1:13])))
    guess = min(88, bisect_left(STEPS, slopes[len(slopes) // 2]))
    choices = {last, 0, *range(max(0, guess - 8), min(89, guess + 13), 2)}
    best = None
    for candidate in choices:
        predictor = frames[0]
        step_index = candidate
        cost = 0
        for original in frames[1:17]:
            _, predictor, step_index = encode_one(predictor, step_index, original)
            cost += (original - predictor) ** 2
        if best is None or (cost, candidate) < best:
            best = (cost, candidate)
    return best[1]


def encode(pcm):
    samples = pcm.tolist() + [int(pcm[-1])] * (BLOCKS * SPB - FRAMES)
    encoded = bytearray()
    last_index = 0
    for start in range(0, len(samples), SPB):
        frames = samples[start:start + SPB]
        predictor = frames[0]
        step_index = initial_index(frames, last_index)
        encoded.extend(struct.pack('<hBB', predictor, step_index, 0))
        for k in range(1, SPB, 2):
            low, predictor, step_index = encode_one(predictor, step_index, frames[k])
            high, predictor, step_index = encode_one(predictor, step_index, frames[k + 1])
            encoded.append(low | high << 4)
        last_index = step_index
    return bytes(encoded)


def trellis_block(frames, start_index):
    # Retain the eight best prediction paths at each sample. A small error now
    # can put the accumulated output nearer to the next high-frequency peak.
    states = [(0, frames[0], start_index)]
    history = []
    for target in frames[1:]:
        candidates = {}
        for index, (total, predictor, step_index) in enumerate(states):
            difference = target - predictor
            level = bisect_left(THRESHOLDS[step_index], abs(difference))
            sign = 8 if difference < 0 else 0
            for quantizer in range(max(0, level - 2), min(7, level + 2) + 1):
                code = sign | quantizer
                state = advance(predictor, step_index, code)
                cost = total + (target - state[0]) ** 2
                if state not in candidates or cost < candidates[state][0]:
                    candidates[state] = (cost, index, code)
        best = nsmallest(8, candidates, key=lambda state: candidates[state][0])
        states = [(candidates[state][0], *state) for state in best]
        history.append([candidates[state][1:] for state in best])

    codes = bytearray(len(history))
    winner = 0
    for index in range(len(history) - 1, -1, -1):
        winner, codes[index] = history[index][winner]
    return bytes(codes[i] | codes[i + 1] << 4 for i in range(0, len(codes), 2))


def encode_high_root(pcm):
    # A narrow beam improves upper-register fidelity while retaining the same
    # standard IMA format and independent block headers used by the FM-1.
    data = bytearray(encode(pcm))
    samples = pcm.tolist()
    for start in range(0, FRAMES - SPB + 1, SPB):
        frames = samples[start:start + SPB]
        if max(max(frames), -min(frames)) <= 10:
            continue
        offset = start // SPB * BLOCK
        codes = trellis_block(frames, data[offset + 2])
        data[offset + 4:offset + BLOCK] = codes
    return bytes(data)


def wrapped_ima(blocks):
    # Standard Microsoft WAVE_FORMAT_DVI_ADPCM, mono, with explicit valid frames.
    fmt = struct.pack('<HHIIHHHH', 17, 1, RATE, round(RATE * BLOCK / SPB), BLOCK, 4, 2, SPB)
    return wave([chunk(b'fmt ', fmt), chunk(b'fact', struct.pack('<I', FRAMES)), chunk(b'data', blocks)])


def decode(blocks):
    if len(blocks) != BLOCKS * BLOCK:
        raise ValueError('Incorrect root length')
    pcm = []
    for start in range(0, len(blocks), BLOCK):
        predictor, step_index, reserved = struct.unpack_from('<hBB', blocks, start)
        if step_index > 88 or reserved:
            raise ValueError(f'Invalid ADPCM header at {start}')
        pcm.append(predictor)
        for byte in blocks[start + 4:start + BLOCK]:
            for code in (byte & 15, byte >> 4):
                predictor, step_index = advance(predictor, step_index, code)
                pcm.append(predictor)
    return np.asarray(pcm[:FRAMES], dtype=np.int16)


def attack_offset(x):
    # One shared threshold locates Live's first real impact on the native grid.
    # Refuse to cut an audible ramp ahead of it, even if below the threshold.
    mono = x.astype(np.float64).mean(axis=1)
    crossings = np.flatnonzero(np.abs(mono[:SOURCE_RATE // 10]) >= 0.001)
    if not len(crossings):
        raise ValueError('No attack above -60 dBFS in the first 100 ms')
    onset = int(crossings[0])
    trim = max(0, onset - 1)
    if trim and np.max(np.abs(mono[:trim + 1])) > 1e-07:
        raise ValueError('An audible fade precedes the presumed capture delay')
    return (onset, trim)


def prepare(x, trim):
    # Equal-weight stereo sum and a linear-phase, delay-compensated antialias filter.
    mono = np.mean(x[trim:].astype(np.float64), axis=1)
    fir = signal.firwin(127, 0.47, window=('kaiser', 9.0))
    y = signal.resample_poly(mono, 1, 2, window=fir)[:FRAMES].copy()
    # Zero-phase filtering can leak an attack into its single retained
    # near-zero guard sample. Preserve the source's resting value at frame 0.
    if trim:
        y[0] = mono[0]
    fade = round(0.08 * RATE)
    y[-fade:] *= 0.5 * (1 + np.cos(np.linspace(0, np.pi, fade)))
    return y

def pitch(x, note):
    lo, hi = (round(0.045 * RATE), round(0.65 * RATE))
    a = x[lo:hi] * np.hanning(hi - lo)
    spec = np.abs(np.fft.rfft(a, n=131072))
    hz = np.fft.rfftfreq(131072, 1 / RATE)
    expected = 440 * 2 ** ((note - 69) / 12)
    band = np.flatnonzero((hz > expected * 0.965) & (hz < expected * 1.035))
    k = band[np.argmax(spec[band])]
    three = np.log(np.maximum(1e-16, spec[k - 1:k + 2]))
    denominator = three[0] - 2 * three[1] + three[2]
    dx = 0.5 * (three[0] - three[2]) / denominator if denominator else 0
    fundamental = (k + float(np.clip(dx, -0.5, 0.5))) * RATE / 131072
    cents = 1200 * math.log2(fundamental / expected)
    skirt = (hz > 0.75 * expected) & (hz < 0.9 * expected) | (hz > 1.1 * expected) & (hz < 1.25 * expected)
    prominence = db((spec[k] / max(1e-16, np.median(spec[skirt]))) ** 2)
    if abs(cents) > 15 or prominence < 16:
        raise ValueError(f'MIDI {note}: fundamental {cents:.2f} cents, prominence {prominence:.1f} dB')
    return (fundamental, cents, prominence)

def inspect_root(ima,source,stereo,note):
    pcm = decode(ima)
    y = pcm.astype(np.float64)
    # Cross-check the raw stream with libsndfile's independent Microsoft IMA reader.
    ref, sr = sf.read(io.BytesIO(wrapped_ima(ima)), dtype='int16')
    if sr!=RATE or len(ref)<FRAMES: raise ValueError(f'MIDI {note}: invalid IMA WAV')
    independent = ref[:FRAMES].astype(np.float64)
    snr = db(np.sum(source.astype(float) ** 2) / max(1.0, np.sum((source - y) ** 2)))
    independent_snr = db(np.sum(source.astype(float) ** 2) / max(1.0, np.sum((source - independent) ** 2)))
    r = y / 32768
    onset = np.argmax(np.max(np.abs(r[:RATE // 10]).reshape(-1, 24), axis=1) > np.max(abs(r)) * 0.008)
    crossing = np.flatnonzero(np.abs(r[:RATE // 10]) >= 0.001)
    if (not len(crossing) or crossing[0] != 1 or pcm[0] != 0
            or abs(independent[0]) > 0 or abs(independent[1]) / 32768 < .001):
        raise ValueError(f'MIDI {note}: decoded attack must follow one zero guard sample')
    freq, cents, prom = pitch(r, note)
    early = r[:RATE * 2]
    dc = db(float(early.mean()) ** 2)
    last = round(0.005 * RATE)
    end_rms = db(np.mean(r[-last:] ** 2))
    if (min(snr, independent_snr) < 20 or onset > 25 or max(abs(pcm.astype(int))) >= 32767
            or end_rms > -64 or dc > -65):
        raise ValueError(f'MIDI {note}: decoder SNR {snr:.1f}/{independent_snr:.1f}, onset {onset}ms, end {end_rms:.1f} dBFS')
    stereo_power = np.mean(stereo[:SOURCE_RATE].astype(float) ** 2)
    mono_power = np.mean(stereo[:SOURCE_RATE].astype(float).mean(axis=1) ** 2)
    return dict(midi=note,scientific_pitch=note_name(note),fundamental_hz=round(freq,3),
                pitch_error_cents=round(cents,2),fundamental_prominence_db=round(prom,1),
                mono_fold_level_db=round(db(mono_power/stereo_power),2),onset_ms=int(onset),
                decoded_onset_frame_24k=int(crossing[0]),
                peak_dbfs=round(db(np.max(abs(r))**2),2),dc_first_2s_dbfs=round(dc,1),
                final_5ms_dbfs=round(end_rms,1),last_sample=int(pcm[-1]),
                codec_snr_db=round(snr,1),independent_decoder_snr_db=round(independent_snr,1))

def digest(data):
    return hashlib.sha256(data).hexdigest()

def save(path, data):
    if path.exists() and path.read_bytes()==data: return
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_suffix(path.suffix + '.writing')
    temp.write_bytes(data)
    temp.replace(path)

def input_roots(args):
    if args.render:
        roots = []
        for path, count in ((args.render, ORIGINAL_ROOTS), (args.high_render, len(NOTES) - ORIGINAL_ROOTS)):
            sound, rate = sf.read(path, dtype='float32', always_2d=True)
            if rate != SOURCE_RATE or sound.shape != (count * SLOT, 2):
                raise ValueError(f'{path}: expected {4 * count} seconds of stereo audio at 48 kHz')
            roots.extend(np.split(sound, count))
        return roots
    roots = []
    for n in NOTES:
        x, rate = sf.read(args.masters / master_name(n), dtype='float32', always_2d=True)
        if rate!=SOURCE_RATE or x.shape!=(SLOT,2):raise ValueError(f'Unexpected master {n}')
        roots.append(x)
    return roots

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--render', type=Path, help='40s stereo 48 kHz Live WAV, 4 s per note at MIDI 39,45,...,93, velocity 96')
    parser.add_argument('--high-render', type=Path, help='8s stereo 48 kHz Live WAV, MIDI 99 then 105, velocity 96')
    parser.add_argument('--masters', type=Path, required=True, help='native lossless root master directory; output if --render supplied, otherwise input')
    parser.add_argument('--bank', type=Path, default=Path(__file__).resolve().parents[1] / 'firmware/assets/pearled-aluminum.ima')
    parser.add_argument('--check', action='store_true', help='compare generated bytes with the bank on disk; write nothing')
    args = parser.parse_args()
    if bool(args.render) != bool(args.high_render):
        parser.error('supply both the original and high-register renders, or only the lossless masters')
    roots = input_roots(args)
    if any(not np.isfinite(x).all() or np.max(abs(x))<1e-4 for x in roots):raise ValueError('Missing strike or non-finite input')
    offsets = [attack_offset(x) for x in roots]
    if len(set(offsets)) != 1:
        raise ValueError(f'Live roots do not share a single capture delay: {offsets}')
    source_onset, trim = offsets[0]
    mono = [prepare(x, trim) for x in roots]
    # Preserve the level calibration of the initial ten recorded roots.
    gain = SHARED_GAIN
    if max(np.max(abs(y)) for y in mono) * gain >= 1.0:
        raise ValueError('A source root exceeds the common gain headroom')
    bank = bytearray()
    rows = []
    masters = []
    for n, x, y in zip(NOTES, roots, mono):
        pcm = np.rint(y * gain * 32767).astype('int16')
        data = encode(pcm) if n < NOTES[ORIGINAL_ROOTS] else encode_high_root(pcm)
        row = inspect_root(data, pcm, x, n)
        lossless = tagged_master(x, n)
        row.update(master=master_name(n),master_sha256=digest(lossless),bank_offset=len(bank),ima_sha256=digest(data),
                   source_onset_frame_48k=source_onset,playback_start_offset_in_source_frames_48k=trim)
        bank.extend(data)
        rows.append(row)
        masters.append(lossless)
    stride = BLOCKS * BLOCK
    if len(bank) != len(NOTES) * stride or digest(bank[:ORIGINAL_ROOTS * stride]) != ORIGINAL_BANK_HASH:
        raise ValueError('Encoded bank size or original ten roots changed')
    manifest=dict(instrument='Pearled Aluminum',source='Custom Pearled Aluminum patch rendered with Ableton Live Collision, decay 0.695',
        onset_threshold_dbfs=-60,native_frames_per_playback_frame=2,recorded_velocity=96,native_rate=SOURCE_RATE,native_channels=2,native_seconds_per_root=4,
        bank_sample_rate=RATE,bank_frames_per_root=FRAMES,ima_block_bytes=BLOCK,ima_block_frames=SPB,
        gain_shared_across_roots=float(gain),bank_sha256=digest(bank),roots=rows)
    if args.render:
        manifest['native_render_sha256'] = digest(args.render.read_bytes())
        manifest['high_render_sha256'] = digest(args.high_render.read_bytes())
    if args.check:
        if args.bank.read_bytes()!=bank:raise ValueError('Regenerated bank differs from shipped asset')
    else:
        if args.render:
            for n,data in zip(NOTES,masters):save(args.masters/master_name(n),data)
            save(args.masters / 'manifest.json', (json.dumps(manifest, indent=2) + '\n').encode())
        save(args.bank, bank)
    print(json.dumps(manifest, indent=2))

if __name__ == '__main__':
    main()
