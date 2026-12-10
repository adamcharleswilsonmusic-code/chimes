#!/usr/bin/env python3
"""Read audio and frame counters from Chimes without changing its settings."""
import argparse
import struct
import time

from fm1_install import MidoBackend, Updater, pack7, unpack7


def read_meter(link, command, fmt):
    length = struct.calcsize(fmt)
    request = bytes([0, 0x59, command, 0, 0, 0, 255])
    link.drain()
    if not link.send(b"\xf0" + pack7(request) + b"\xf7"):
        raise SystemExit("Could not request the playback counters.")
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        packet = link.read(max(0, deadline - time.monotonic()))
        if not packet or packet[0] != 0xf0 or packet[-1] != 0xf7:
            continue
        reply = unpack7(packet[1:-1])
        if len(reply) == length + 7 and reply[:6] == bytes([0, 0x59, command, length, 0, 0]):
            body = reply[6:-1]
            if (~sum(body) & 255) == reply[-1]:
                return struct.unpack(fmt, body)
    raise SystemExit("The firmware did not return the requested audio meter.")


def counters(link):
    return read_meter(link, 0x75, "<5I")


def check_notes(link, notes):
    """Test the instrument's stereo mix and output level without editing a preset."""
    import mido

    synth_peaks = [0, 0]
    output_peaks = [0, 0]
    master = 0
    for note, velocity in zip(notes, (55, 72, 85, 94, 103, 114)):
        link.out.send(mido.Message("note_on", note=note, velocity=velocity))
        try:
            for _ in range(6):
                time.sleep(.09)
                master, left, right, out_l, out_r, age, _, _ = read_meter(link, 0x76, "<IiiIIIII")
                for channel, (before, after) in enumerate(((left, out_l), (right, out_r))):
                    synth_peaks[channel] = max(synth_peaks[channel], abs(before))
                    output_peaks[channel] = max(output_peaks[channel], after)
        finally:
            link.out.send(mido.Message("note_off", note=note))
    print(f"Master gain {master}/4096. Stereo levels in 16-bit units: "
          f"synth {synth_peaks}, instrument output {output_peaks}.")
    if min(synth_peaks) < 8:
        raise SystemExit("The pre-master stereo mix was silent during the note test.")
    if min(output_peaks) < 2:
        if master == 0:
            raise SystemExit("Stereo synthesis verified. The physical master is at zero.")
        raise SystemExit("The post-master stereo output was silent during the note test.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--identity", default="FM-1_8810412", help="expected Chimes release identity")
    parser.add_argument("--port", help="MIDI port on which to look for the instrument")
    parser.add_argument("--test-notes", action="store_true", help="also play six MIDI notes and check the hardware stereo meters")
    args = parser.parse_args()
    device = Updater(MidoBackend(), args.port).find(want=lambda identity: identity.text == args.identity)
    if device is None:
        raise SystemExit("Chimes did not answer the identity check.")
    try:
        first = counters(device.link)
        time.sleep(6)
        last = counters(device.link)
        if args.identity in ("FM-1_8810407", "FM-1_8810408", "FM-1_8810409", "FM-1_8810410", "FM-1_8810411", "FM-1_8810412"):
            notes = read_meter(device.link, 0x77, "<6B")
            names = ("C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B")
            print("Loaded tube pitches:", ", ".join(f"{names[n % 12]}{n // 12 - 1}" for n in notes))
            if args.identity in ("FM-1_8810408", "FM-1_8810409", "FM-1_8810410", "FM-1_8810411", "FM-1_8810412") and notes != (86, 90, 93, 98, 100, 102):
                stored = read_meter(device.link, 0x78, "<19B")
                print(f"Saved version {stored[0]}, mode/key/chord root {stored[1:4]}, degrees {stored[4:10]}. "
                      f"Active mode/key/chord root {stored[10:13]}, panel pitches {stored[13:19]}.")
        else:
            notes = (50, 54, 59, 62, 66, 71)
        if args.test_notes:
            check_notes(device.link, notes)
    finally:
        device.link.close()
    delta = lambda index: (last[index] - first[index]) & 0xffffffff
    seconds = delta(4) / 1000
    if not seconds or not delta(0) or not delta(3):
        raise SystemExit("Audio or display did not advance.")
    print(f"Observed {delta(0)} audio blocks and {delta(3)} frames in {seconds:.2f} seconds "
          f"({delta(3)/seconds:.1f} fps). Late audio blocks: {delta(2)}, {last[2]} since boot. "
          f"Longest block: {last[1]} microseconds.")
    if delta(2):
        raise SystemExit(1)
