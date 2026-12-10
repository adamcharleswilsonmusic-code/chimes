#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Verify the packaged bank identity and every IMA block, using stock Python."""
import hashlib
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]
ASSET = ROOT / "firmware/assets/pearled-aluminum.ima"
PREFIX_HASH = "5325a5b523cc2db6b475b94c5dd8982304b42b8eeaebb971342003c356522ecb"

HASH = "e72aef77f0933616ea35f3e5e491807dd3f712320b377c002b5d8338b95b90fa"

def check():
    data = ASSET.read_bytes()
    assert len(data) == 12 * 143 * 256
    assert hashlib.sha256(data).hexdigest() == HASH, "Unexpected sample asset"
    assert hashlib.sha256(data[:10 * 143 * 256]).hexdigest() == PREFIX_HASH, "Original roots changed"
    for root in range(12):
        start = root * 143 * 256
        for block in range(143):
            predictor, index, reserved = struct.unpack_from("<hBB", data, start + block * 256)
            assert index <= 88 and reserved == 0, (root, block)
            if block == 0:
                assert predictor == 0, (root, "onset")
            if block == 142:
                assert abs(predictor) < 40, (root, "tail")
    print("Verified all 1,716 IMA blocks of the native Pearled Aluminum bank.")

if __name__ == "__main__":
    check()
