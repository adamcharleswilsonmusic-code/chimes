# Pearled Aluminum sample bank

The recordings come from the original Pearled Aluminum instrument designed for this project in Ableton Live’s Collision physical-modeling synthesizer. The original decay setting was 0.695. Live rendered twelve strikes at velocity 96 in two 48 kHz stereo WAVs. The original recording covers MIDI 39 through 93 in six-semitone steps. The second records MIDI 99 and 105 from the same instrument. Each native strike occupies four seconds.

| File | SHA-256 |
| --- | --- |
| 18 Pearled Aluminum.adv | `86eead6e852612dc33182c24d921cf8d0b4574553bff5e4d402469312bad1e26` |
| Pearled Aluminum - Ten Roots.wav | `86adefb2e3f1c71a6942b4e974126a445ae0ad0952ec1c75ab069858b5afbc3a` |
| Pearled Aluminum - High Roots.wav | `b59f38e2f890bdf1d890784eb9a57ef1d389f887c39b8db80e9e003504c13cc3` |
| pearled-aluminum.ima | `e72aef77f0933616ea35f3e5e491807dd3f712320b377c002b5d8338b95b90fa` |

## Rebuild from the recording

Use Python with NumPy, SciPy and SoundFile. The reference audio libraries were NumPy 2.5.3, SciPy 1.18.1 and libsndfile 1.2.2.

```sh
python3 tools/make_pearled_bank.py --masters firmware/assets/pearled-masters --check
```

This regenerates the bank from the twelve bundled lossless masters and compares it byte for byte. Each WAV preserves the complete four-second stereo strike in native 32-bit float at 48 kHz. The master manifest records the per-root file hashes. The original Ableton patch and continuous working renders are identified above for provenance.

## Playback data

All source strikes cross −60 dBFS at sample 16 on the 48 kHz grid. The encoder removes 15 frames of leading silence, keeps one resting sample, folds stereo to mono, filters and downsamples to 24 kHz. The first decoded sample is zero and the second sample begins the strike in every root. Playback retains three seconds from that common start. All twelve roots share a gain of 2.8054429843822226. A raised-cosine fade over the last 80 ms reaches zero. The bank stores 143 independent 256-byte mono Microsoft IMA ADPCM blocks per root. Each block begins with a little-endian signed 16-bit predictor, a one-byte step index and a zero byte. The predictor is the first sample. Each remaining byte holds two delta codes, low nibble first. A root uses the first 72,000 decoded frames. The final block is padded to its 505-frame capacity.

The complete asset occupies 439,296 bytes. Its first 366,080 bytes retain the original ten-root release SHA-256 of `5325a5b523cc2db6b475b94c5dd8982304b42b8eeaebb971342003c356522ecb`. For the two highest strikes an offline encoder searches multiple predictions per sample to reduce high-frequency error. Both use the same playback decoder.

At the twelve native pitches, decoded fundamentals measured within 1.5 cents of their intended frequencies. In the first 10–70 ms, the level of the principal 2.63× ringing mode relative to the fundamental differed from the uncompressed signal by at most 0.36 dB. Signal-to-codec-error ratios measured 20.2–43.8 dB across the twelve roots. The two added roots measure 2489.244 Hz (E♭7) and 3522.655 Hz (A7), with signal-to-codec-error ratios of 22.5 and 20.2 dB respectively. The original lossless masters retain all four seconds of each recording.
